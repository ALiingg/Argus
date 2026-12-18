// HUAWEI FreeBuds 6 only: read-only Bluetooth Classic RFCOMM battery query.
// Protocol reference: https://mmk.pw/en/posts/freebuds-4i-proto/
// Battery query and response format verified on HUAWEI FreeBuds 6.
#include <winsock2.h>
#include <ws2bth.h>
#include <vector>
#include "drivers.h"
#include "huawei_freebuds_protocol.h"
#include "bt_session_gate.h"

namespace {
const GUID kSpp = {0x00001101,0,0x1000,{0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb}};
bool Ready(SOCKET sock, bool write, ULONGLONG deadline) {
    auto now = GetTickCount64();
    if (now >= deadline) return false;
    auto remain = deadline - now;
    timeval tv{static_cast<long>(remain / 1000), static_cast<long>((remain % 1000) * 1000)};
    fd_set fd, errors;
    FD_ZERO(&fd); FD_ZERO(&errors); FD_SET(sock, &fd); FD_SET(sock, &errors);
    return select(0, write ? nullptr : &fd, write ? &fd : nullptr, &errors, &tv) > 0 &&
           FD_ISSET(sock, &fd) && !FD_ISSET(sock, &errors);
}
bool Ask(std::uint64_t addr, huawei_freebuds::Battery& out) {
    static const bool winsock = [] { WSADATA wsa{}; return WSAStartup(MAKEWORD(2,2), &wsa) == 0; }();
    if (!winsock) return false;
    SOCKET sock = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (sock == INVALID_SOCKET) return false;
    bool ok = false;
    do {
        u_long nonblocking = 1;
        if (ioctlsocket(sock, FIONBIO, &nonblocking)) break;
        // A single deadline covers connect, send and receive (excluding Windows SDP resolution).
        const auto deadline = GetTickCount64() + 3500;
        SOCKADDR_BTH sa{};
        sa.addressFamily = AF_BTH;
        sa.btAddr = addr;
        sa.serviceClassId = kSpp;
        if (connect(sock, reinterpret_cast<sockaddr*>(&sa), sizeof(sa))) {
            if (WSAGetLastError() != WSAEWOULDBLOCK || !Ready(sock, true, deadline)) break;
            int err = 0, len = sizeof(err);
            if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) || err) break;
        }
        const auto query = huawei_freebuds::Query();
        std::size_t sent = 0;
        while (sent < query.size() && Ready(sock, true, deadline)) {
            int n = send(sock, reinterpret_cast<const char*>(query.data() + sent),
                         static_cast<int>(query.size() - sent), 0);
            if (n > 0) sent += static_cast<std::size_t>(n);
            else if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) continue;
            else break;
        }
        if (sent != query.size()) break;
        std::vector<std::uint8_t> bytes;
        while (bytes.size() < 4096 && Ready(sock, false, deadline)) {
            std::uint8_t chunk[512];
            int n = recv(sock, reinterpret_cast<char*>(chunk), sizeof(chunk), 0);
            if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) continue;
            if (n <= 0) break;
            bytes.insert(bytes.end(), chunk, chunk + n);
            if (huawei_freebuds::FindBattery(bytes.data(), bytes.size(), out)) { ok = true; break; }
        }
    } while (false);
    closesocket(sock);
    return ok;
}
void Apply(DeviceStatus& s, const huawei_freebuds::Battery& b) {
    s.kind = DeviceKind::Headset;
    s.batteries.clear();
    s.detail.clear();
    const wchar_t* names[] = {L"Left", L"Right", L"Case"};
    const wchar_t* labels[] = {L"L ", L"R ", L"case "};
    for (std::size_t i = 0; i < 3; ++i) {
        if (b.level[i] < 0) continue;
        s.batteries.push_back({names[i], b.level[i], b.charging[i],
                               b.level[i] == 100 && b.charging[i]});
        if (!s.detail.empty()) s.detail += L", ";
        s.detail += labels[i];
        s.detail += std::to_wstring(b.level[i]) + L"%";
        if (b.charging[i]) s.detail += L" \x26a1";
    }
}
} // namespace

// Called once per poll with ALL currently connected Classic FreeBuds 6 addresses.
// The gate is cleared even for an empty list; disconnect/reconnect gets a fresh session.
namespace { bt_session::Gate<huawei_freebuds::Battery> g_huaweiGate; }

bool HuaweiFreeBudsName(const std::wstring& name) {
    return huawei_freebuds::Matches(name);
}
void KeepHuaweiFreeBuds(const std::vector<std::uint64_t>& connected) {
    g_huaweiGate.Keep(connected);
}

bool ReadHuaweiFreeBuds(std::uint64_t addr, DeviceStatus& s) {
    if (!addr || !huawei_freebuds::Matches(s.name) || !s.connected) return false;
    const auto now = GetTickCount64();
    if (!g_huaweiGate.MayOpen(addr, now)) {
        if (const auto* last = g_huaweiGate.Last(addr)) {
            Apply(s, *last);
            return true;
        }
        return false;
    }
    huawei_freebuds::Battery battery;
    if (!Ask(addr, battery)) {
        g_huaweiGate.Failed(addr, now);
        return false;
    }
    g_huaweiGate.Succeeded(addr, now, battery);
    Apply(s, battery);
    return true;
}
