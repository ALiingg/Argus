// Motorola Moto Buds (Buds / Buds+ / Buds Bass family) over Bluetooth. Windows does not expose their three battery
// levels, but the official Moto Buds app asks opcode 0x0005 and receives [left, right, case]: 0xFF = unknown,
// bit 7 = charging, low 7 bits = percent. The buds answer on a classic Bluetooth serial (RFCOMM) service with the
// app's UUID (two generations are probed), each frame inside a "HEAD" <len LE16> <frame> <CRC-32 LE> "TAIL"
// envelope; the frame is <opcode BE16> 80 00 <payload length LE16> <seq LE16> <payload>.
//
// Protocol facts from Juanipis/motobuds, ThisWasAryan/MotoBudsDesktopUtility and StudioKeys/Quietbar (all MIT). The buds also offer a vendor GATT
// service; only the RFCOMM path is used here. Only the battery query is sent, and nothing
// ever goes to the OTA services. "Buds Pro / Sound by Bose" is a different device and is not matched. Untested here.
#include <winsock2.h>
#include <ws2bth.h>

#include "drivers.h"
#include "bt_session_gate.h"

#include <setupapi.h>
#include <initguid.h>
#include <devpkey.h>

#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <map>
#include <set>

namespace {

const DEVPROPKEY kIsConnected = { { 0x83DA6326, 0x97A6, 0x4088, { 0x94, 0x53, 0xA1, 0x92, 0x3F, 0x57, 0x3B, 0x29 } }, 15 };
const DEVPROPKEY kBtDeviceAddr = { { 0x2BD67D8B, 0x8BEB, 0x48D5, { 0x87, 0xE0, 0x6C, 0xDA, 0x34, 0x28, 0x04, 0x0A } }, 1 };
const DEVPROPKEY kBtServiceGuid = { { 0x2BD67D8B, 0x8BEB, 0x48D5, { 0x87, 0xE0, 0x6C, 0xDA, 0x34, 0x28, 0x04, 0x0A } }, 2 };

// fc9d9fe0-4899-11ee-be56-0242ac120002 and 00009fe0-4899-11ee-be56-0242ac120002
const GUID kServices[] = {
    { 0xFC9D9FE0, 0x4899, 0x11EE, { 0xBE, 0x56, 0x02, 0x42, 0xAC, 0x12, 0x00, 0x02 } },
    { 0x00009FE0, 0x4899, 0x11EE, { 0xBE, 0x56, 0x02, 0x42, 0xAC, 0x12, 0x00, 0x02 } },
};

bool IsMotoService(const GUID& g) {
    for (const GUID& s : kServices)
        if (InlineIsEqualGUID(g, s)) return true;
    return false;
}

struct Buds {
    std::wstring name, addrText;
    ULONGLONG addr = 0;
};

std::vector<Buds> FindConnectedBuds() {
    std::vector<Buds> out;
    HDEVINFO di = SetupDiGetClassDevsW(nullptr, L"BTHENUM", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (di == INVALID_HANDLE_VALUE) return out;
    std::set<ULONGLONG> withService;
    SP_DEVINFO_DATA dd{ sizeof(dd) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(di, i, &dd); i++) {
        DEVPROPTYPE t;
        GUID svc{};
        if (!SetupDiGetDevicePropertyW(di, &dd, &kBtServiceGuid, &t, (PBYTE)&svc, sizeof(svc), nullptr, 0) || t != DEVPROP_TYPE_GUID ||
            !IsMotoService(svc))
            continue;
        wchar_t addrBuf[32] = {};
        if (!SetupDiGetDevicePropertyW(di, &dd, &kBtDeviceAddr, &t, (PBYTE)addrBuf, sizeof(addrBuf) - sizeof(wchar_t), nullptr, 0) ||
            t != DEVPROP_TYPE_STRING)
            continue;
        wchar_t* end = nullptr;
        ULONGLONG addr = wcstoull(addrBuf, &end, 16);
        if (addr && end && !*end) withService.insert(addr);
    }
    dd.cbSize = sizeof(dd);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(di, i, &dd); i++) {
        wchar_t inst[512];
        if (!SetupDiGetDeviceInstanceIdW(di, &dd, inst, 512, nullptr) || _wcsnicmp(inst, L"BTHENUM\\DEV_", 12) != 0) continue;
        std::wstring hex(inst + 12, wcsnlen(inst + 12, 12));
        if (hex.size() != 12) continue;
        wchar_t* end = nullptr;
        ULONGLONG addr = wcstoull(hex.c_str(), &end, 16);
        if (!addr || *end) continue;
        DEVPROPTYPE t;
        DEVPROP_BOOLEAN conn = DEVPROP_FALSE;
        if (!SetupDiGetDevicePropertyW(di, &dd, &kIsConnected, &t, (PBYTE)&conn, sizeof(conn), nullptr, 0) || t != DEVPROP_TYPE_BOOLEAN ||
            conn == DEVPROP_FALSE)
            continue;  // never page a device that is not connected
        wchar_t name[256] = {};
        if (!SetupDiGetDevicePropertyW(di, &dd, &DEVPKEY_Device_FriendlyName, &t, (PBYTE)name, sizeof(name) - sizeof(wchar_t), nullptr, 0) ||
            t != DEVPROP_TYPE_STRING)
            continue;
        std::wstring lower = name;
        for (auto& ch : lower) ch = (wchar_t)towlower(ch);
        bool named = lower.find(L"moto buds") != std::wstring::npos && lower.find(L"bose") == std::wstring::npos;
        if (!withService.count(addr) && !named) continue;
        out.push_back({ name, hex, addr });
    }
    SetupDiDestroyDeviceInfoList(di);
    return out;
}

bool StartWinsock() {
    static bool ok = [] {
        WSADATA wsa;
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    return ok;
}

bool WaitSocket(SOCKET s, bool forWrite, int timeoutMs) {
    fd_set set, err;
    FD_ZERO(&set);
    FD_ZERO(&err);
    FD_SET(s, &set);
    FD_SET(s, &err);
    timeval tv{ timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
    int r = select(0, forWrite ? nullptr : &set, forWrite ? &set : nullptr, &err, &tv);
    return r > 0 && FD_ISSET(s, &set) && !FD_ISSET(s, &err);
}

uint32_t Crc32(const std::vector<BYTE>& v) {
    uint32_t c = 0xFFFFFFFFu;
    for (BYTE b : v) {
        c ^= b;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

std::vector<BYTE> Request(USHORT seq) {
    std::vector<BYTE> frame = { 0x00, 0x05, 0x80, 0x00, 0x00, 0x00, (BYTE)seq, (BYTE)(seq >> 8) };  // opcode 0005, no payload
    std::vector<BYTE> v = { 'H', 'E', 'A', 'D', (BYTE)frame.size(), (BYTE)(frame.size() >> 8) };
    v.insert(v.end(), frame.begin(), frame.end());
    uint32_t crc = Crc32(v);
    for (int i = 0; i < 4; i++) v.push_back((BYTE)(crc >> (8 * i)));
    v.insert(v.end(), { 'T', 'A', 'I', 'L' });
    return v;
}

struct Battery { int left = -1, right = -1, caseLevel = -1; bool leftChg = false, rightChg = false, caseChg = false; };

void Level(BYTE b, int& level, bool& charging) {
    if (b == 0xFF) return;
    level = (b & 0x7F) > 100 ? 100 : (b & 0x7F);
    charging = (b & 0x80) != 0;
}

// The battery answer (opcode 0005 or the 0009 notification) among the complete envelopes in `stream`.
bool FindBattery(const std::vector<BYTE>& stream, Battery& out) {
    size_t i = 0;
    while (i + 4 <= stream.size()) {
        if (!(stream[i] == 'H' && stream[i + 1] == 'E' && stream[i + 2] == 'A' && stream[i + 3] == 'D')) { i++; continue; }
        if (i + 6 > stream.size()) return false;
        size_t len = stream[i + 4] | (stream[i + 5] << 8);
        if (i + 14 + len > stream.size()) return false;
        const BYTE* tail = stream.data() + i + 10 + len;
        if (!(tail[0] == 'T' && tail[1] == 'A' && tail[2] == 'I' && tail[3] == 'L')) { i++; continue; }
        const BYTE* f = stream.data() + i + 6;
        if (len >= 8) {
            USHORT op = (USHORT)((f[0] << 8) | f[1]);
            size_t plen = f[4] | (f[5] << 8);
            if ((op == 5 || op == 9) && plen >= 3 && 8 + plen <= len) {
                Battery b;
                Level(f[8], b.left, b.leftChg);
                Level(f[9], b.right, b.rightChg);
                Level(f[10], b.caseLevel, b.caseChg);
                if (b.left >= 0 || b.right >= 0 || b.caseLevel >= 0) { out = b; return true; }
            }
        }
        i += 14 + len;
    }
    return false;
}

bool Ask(ULONGLONG addr, const GUID& service, Battery& out) {
    static USHORT seq = 1;
    SOCKET s = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (s == INVALID_SOCKET) return false;
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    SOCKADDR_BTH sa{};
    sa.addressFamily = AF_BTH;
    sa.btAddr = addr;
    sa.serviceClassId = service;  // Windows looks the RFCOMM channel up over SDP
    bool ok = false;
    if (connect(s, (sockaddr*)&sa, sizeof(sa)) == 0 || (WSAGetLastError() == WSAEWOULDBLOCK && WaitSocket(s, true, 2500))) {
        std::vector<BYTE> req = Request(seq++);
        if (WaitSocket(s, true, 1000) && send(s, (const char*)req.data(), (int)req.size(), 0) == (int)req.size()) {
            std::vector<BYTE> buf;
            ULONGLONG deadline = GetTickCount64() + 2000;
            while (!ok && buf.size() < 8192) {
                ULONGLONG now = GetTickCount64();
                if (now >= deadline || !WaitSocket(s, false, (int)(deadline - now))) break;
                char chunk[512];
                int n = recv(s, chunk, sizeof(chunk), 0);
                if (n <= 0) break;
                buf.insert(buf.end(), chunk, chunk + n);
                ok = FindBattery(buf, out);
            }
        }
    }
    closesocket(s);
    return ok;
}

std::wstring Pct(int v) { return v >= 0 ? std::to_wstring(v) + L"%" : L"-"; }

}  // namespace

void PollMotoBuds(PollContext& ctx) {
    std::vector<Buds> list = FindConnectedBuds();
    static bt_session::Gate<DeviceStatus> gate;  // see bt_session_gate.h
    std::vector<std::uint64_t> connected;
    for (const Buds& b : list) connected.push_back(b.addr);
    gate.Keep(connected);
    if (list.empty() || !StartWinsock()) return;
    for (const Buds& b : list) {
        const ULONGLONG now = GetTickCount64();
        if (!gate.MayOpen(b.addr, now)) {
            if (const DeviceStatus* last = gate.Last(b.addr)) ctx.out.push_back(*last);
            continue;
        }
        Battery bat;
        bool ok = false;
        for (const GUID& svc : kServices)
            if ((ok = Ask(b.addr, svc, bat))) break;
        if (!ok) {
            gate.Failed(b.addr, now);
            continue;
        }
        DeviceStatus s;
        s.key = L"moto:" + b.addrText;
        s.name = b.name;  // the same name the Bluetooth fallback uses, so it skips these earbuds
        s.via = L"Bluetooth";
        s.kind = DeviceKind::Headset;
        // The tray shows the lower of the two earbuds; the tooltip lists all three parts.
        if (bat.left >= 0 && bat.right >= 0) s.percent = bat.left < bat.right ? bat.left : bat.right;
        else s.percent = bat.left >= 0 ? bat.left : bat.right;
        s.charging = (bat.left >= 0 && bat.leftChg) || (bat.right >= 0 && bat.rightChg);
        s.detail = L"L " + Pct(bat.left) + L", R " + Pct(bat.right);
        if (bat.caseLevel >= 0) s.detail += L", case " + Pct(bat.caseLevel);
        if (bat.left >= 0) s.batteries.push_back({ L"Left", bat.left, bat.leftChg, false });
        if (bat.right >= 0) s.batteries.push_back({ L"Right", bat.right, bat.rightChg, false });
        if (bat.caseLevel >= 0) s.batteries.push_back({ L"Case", bat.caseLevel, bat.caseChg, false });
        s.graceSec = 180;
        gate.Succeeded(b.addr, now, s);
        ctx.out.push_back(s);
    }
}
