// OGM Wireless Nordic battery query: https://owlnest.waizowl.com/
// Darmoshark M3 and M3S over their Telink receivers. Protocol reference:
// https://github.com/Barba2k2/darmoshark-m3-configurator/blob/main/PROTOCOL.md
#include "drivers.h"

#include <algorithm>

namespace {
constexpr USHORT kVid = 0x248A;
struct Model {
    USHORT receiver;
    USHORT mouse;
    const wchar_t* name;
};

constexpr Model kModels[] = {
    {0xFF30, 0xFF12, L"Darmoshark M3"},
    {0xFF31, 0xFF18, L"Darmoshark M3S"},
};
constexpr BYTE kFeature = 0x51;
constexpr BYTE kBond = 0x03;
constexpr BYTE kIdentify = 0x06;
constexpr ULONGLONG kReceiverTimeoutMs = 1000;
constexpr ULONGLONG kFirstAttemptMs = 300;
constexpr ULONGLONG kQueryTimeoutMs = 500;

USHORT ReadId(const std::vector<BYTE>& reply, size_t offset) {
    return static_cast<USHORT>(reply[offset] | (reply[offset + 1] << 8));
}

bool Query(HidDev& device, BYTE opcode, std::vector<BYTE>& reply, ULONGLONG receiverDeadline) {
    const auto start = GetTickCount64();
    if (start >= receiverDeadline) return false;
    const auto deadline = (std::min)(receiverDeadline, start + kQueryTimeoutMs);

    device.Flush();
    if (GetTickCount64() >= deadline || !device.SetFeature({kFeature, opcode})) return false;

    std::vector<BYTE> input;
    for (auto now = GetTickCount64(); now < deadline; now = GetTickCount64()) {
        const auto waitMs = static_cast<int>((std::min)(20ULL, deadline - now));
        if (device.Read(input, waitMs) >= 3 &&
            input[0] == 0x54 && input[1] == 0xE4 && input[2] == 2) return false;
        if (GetTickCount64() >= deadline) return false;
        if (device.GetFeature(kFeature, reply) && reply.size() >= 12 &&
            reply[0] == kFeature && reply[1] == opcode) return GetTickCount64() < deadline;
    }
    return false;
}

int ReadBattery(HidDev& device, USHORT mouse, ULONGLONG deadline) {
    // The bond query replaces any previous battery reply in the receiver's
    // feature buffer before we request another one.
    std::vector<BYTE> reply;
    if (!Query(device, kBond, reply, deadline) ||
        ReadId(reply, 3) != kVid || ReadId(reply, 5) != mouse || !reply[7]) return -1;
    if (!Query(device, kIdentify, reply, deadline) || reply[2] != 1 ||
        ReadId(reply, 4) != kVid || ReadId(reply, 6) != mouse || reply[11] > 100) return -1;
    return reply[11];
}

void PollModel(PollContext& ctx, const Model& model) {
    if (ctx.IsClaimed(kVid, model.receiver)) return;
    for (const HidColl* coll : ctx.Find(kVid, model.receiver, [](const HidColl& c) {
             return c.iface == 1 && c.page() == 0x008C && c.usage() == 1 &&
                    c.inLen() == 33 && c.outLen() == 33 && c.featLen() == 1001;
         })) {
        const auto deadline = GetTickCount64() + kReceiverTimeoutMs;
        HidDev device;
        if (!device.Open(*coll)) continue;

        // Leave time to reread the bond and retry if the first battery request goes unanswered.
        const auto firstDeadline = (std::min)(deadline, GetTickCount64() + kFirstAttemptMs);
        int percent = ReadBattery(device, model.mouse, firstDeadline);
        if (percent < 0 && GetTickCount64() < deadline) percent = ReadBattery(device, model.mouse, deadline);
        if (percent < 0) continue;

        DeviceStatus status;
        status.key = ctx.StableKey(L"darmoshark:" + Hex4(model.receiver));
        status.name = model.name;
        status.kind = DeviceKind::Mouse;
        status.via = L"2.4 GHz receiver";
        status.percent = percent;
        ctx.Add(status, kVid, model.receiver);
        return;
    }
}
}  // namespace

void PollDarmoshark(PollContext& ctx) {
    for (const auto& model : kModels) {
        PollModel(ctx, model);
    }
}

// Darmoshark M3S Pro on its Nordic "1K NRF Receiver" (1915:0723), verified on hardware.
// Protocol read from a USB capture of Darmoshark's software. Vendor collection: interface 3,
// usage page FF0A, 64-byte reports without a report id. All 64 bytes of a frame sum to 0xA1 (mod 256).
//   Request  [41][00][81][01] 0 ... [csum]
//   Reply    [41][00][8C][01][..][..][percent] ...
namespace {
constexpr USHORT kNrfVid = 0x1915;
constexpr USHORT kNrfReceiver = 0x0723;
constexpr size_t kNrfFrame = 64;
constexpr BYTE kNrfSum = 0xA1;
constexpr ULONGLONG kNrfTimeoutMs = 600;

BYTE NrfChecksum(const std::vector<BYTE>& frame) {
    unsigned sum = 0;
    for (size_t i = 0; i + 1 < kNrfFrame; ++i) sum += frame[i];
    return static_cast<BYTE>((kNrfSum - sum) & 0xFF);
}

// op 0x41 asks over a receiver, 0x01 on the M3 PRO's own cable (072D), whose reply has not been seen to carry
// the trailing checksum (as read off Darmoshark's software in a USB capture). reply[5] != 0 = charging.
bool NrfReadBattery(HidDev& device, int& percent, bool& charging, BYTE op = 0x41) {
    std::vector<BYTE> request(kNrfFrame + 1, 0);  // [0] = report id 0
    request[1] = op;
    request[3] = 0x81;
    request[4] = 0x01;
    request[kNrfFrame] = NrfChecksum(std::vector<BYTE>(request.begin() + 1, request.end()));

    device.Flush();
    if (!device.Write(request)) return false;

    const auto deadline = GetTickCount64() + kNrfTimeoutMs;
    std::vector<BYTE> reply;
    for (auto now = GetTickCount64(); now < deadline; now = GetTickCount64()) {
        const auto waitMs = static_cast<int>((std::min)(100ULL, deadline - now));
        if (device.Read(reply, waitMs) < static_cast<int>(kNrfFrame)) continue;
        if (reply[0] != op || reply[2] != 0x8C || reply[3] != 0x01) continue;
        if (op == 0x41 && reply[kNrfFrame - 1] != NrfChecksum(reply)) continue;
        if (reply[6] > 100 || (op == 0x01 && reply[6] == 0)) continue;
        percent = reply[6];
        charging = reply[5] != 0;
        return true;
    }
    return false;
}

// One Launcher request: report id 0 + [command][00][81][01], checksum over the 64-byte payload.
// The frame layout and the checksum rule are Keychron's (keychron.cpp:128-133, SetChecksum at
// :112-116) and identical to the Darmoshark request above (darmoshark.cpp:114-118). A reply is
// accepted when it echoes the command at byte 0 and 01 at byte 3 (keychron.cpp:142).
bool LauncherQuery(HidDev& device, BYTE command, std::vector<BYTE>& reply) {
    std::vector<BYTE> requestPayload(kNrfFrame, 0);
    requestPayload[0] = command;
    requestPayload[2] = 0x81;
    requestPayload[3] = 0x01;
    requestPayload[kNrfFrame - 1] = NrfChecksum(requestPayload);

    std::vector<BYTE> request(1, 0x00);  // report id 0 (unnumbered)
    request.insert(request.end(), requestPayload.begin(), requestPayload.end());

    device.Flush();
    if (!device.Write(request)) return false;

    const auto deadline = GetTickCount64() + kNrfTimeoutMs;
    std::vector<BYTE> rawReply;
    for (auto now = GetTickCount64(); now < deadline; now = GetTickCount64()) {
        const auto waitMs = static_cast<int>((std::min)(100ULL, deadline - now));
        if (device.Read(rawReply, waitMs) < 13) continue;  // keychron.cpp:141
        // Read() already drops a leading report-id 0 (hid.cpp:182). A reply that still carries it
        // (65 bytes, leading 00) is normalized to the 64-byte payload here.
        const size_t offset = rawReply.size() == kNrfFrame + 1 && rawReply[0] == 0x00 ? 1 : 0;
        const size_t end = (std::min)(rawReply.size(), offset + kNrfFrame);
        reply.assign(rawReply.begin() + offset, rawReply.begin() + end);
        if (reply[0] != command || reply[3] != 0x01) continue;
        return true;
    }
    return false;
}
}  // namespace

// Launcher battery protocol on usage page FF0A, usage 0x0001, 65-byte input/output reports, shared
// by two reply layouts that are tried in this order:
//  1. Darmoshark M3S Pro on the Nordic 1K receiver (strong): 41 00 81 01 asks, the 64-byte payload
//     sums to 0xA1, the reply starts 41 00 8C 01 and carries the percent at byte 6
//     (darmoshark.cpp:113-134). This layout has no charging flag.
//  2. Keychron 4K mouse on the 4K Link receiver (medium): the 01 00 81 01 probe answers with a tag
//     at bytes 6/7; any tag other than 0x3434 and 0x362D marks the 4K layout, whose 41 00 81 01
//     reply carries the percent at byte 6 (1..100) and the charging state at byte 5
//     (keychron.cpp:128-145, 4K branch at :392-406). 0x3434 and 0x362D mark the 8K layout, which
//     this reader does not decode.
// Read-only: it only requests the battery state and changes nothing on the device.
bool LauncherReadBattery(const HidColl& collection, int& percent, bool& charging) {
    HidDev device;
    if (!device.Open(collection)) return false;

    std::vector<BYTE> reply;
    if (LauncherQuery(device, 0x41, reply) && reply.size() >= kNrfFrame &&
        reply[2] == 0x8C && reply[3] == 0x01 &&
        reply[kNrfFrame - 1] == NrfChecksum(reply) && reply[6] <= 100) {
        percent = reply[6];
        charging = false;
        return true;
    }

    if (!LauncherQuery(device, 0x01, reply)) return false;
    const USHORT tag = static_cast<USHORT>(reply[6] | (reply[7] << 8));
    if (tag == 0x3434 || tag == 0x362D) return false;
    if (!LauncherQuery(device, 0x41, reply)) return false;
    if (reply[6] < 1 || reply[6] > 100) return false;
    percent = reply[6];
    charging = reply[5] != 0;
    return true;
}

void PollDarmosharkNrf(PollContext& ctx) {
    // M3S Pro on the Nordic 1K receiver (0723, interface 3), and the M3 PRO on its receivers 0725 / 0734 and its
    // USB cable 072D, which share one entry (the cable is asked first and claims the receivers).
    struct Link { USHORT pid; BYTE op; bool m3pro; };
    for (const Link& l : { Link{ 0x072D, 0x01, true }, Link{ kNrfReceiver, 0x41, false }, Link{ 0x0725, 0x41, true }, Link{ 0x0734, 0x41, true } }) {
        if (ctx.IsClaimed(kNrfVid, l.pid)) continue;
        for (const HidColl* coll : ctx.Find(kNrfVid, l.pid, [&l](const HidColl& c) {
                 return (l.pid != kNrfReceiver || c.iface == 3) && c.page() == 0xFF0A && c.usage() == 1 &&
                        c.inLen() == 65 && c.outLen() == 65;
             })) {
            HidDev device;
            int percent = 0;
            bool charging = false;
            if (!device.Open(*coll) || !NrfReadBattery(device, percent, charging, l.op)) continue;

            DeviceStatus status;
            status.key = l.m3pro ? L"darmoshark:m3pro" : L"darmoshark:" + Hex4(kNrfVid) + L":" + Hex4(kNrfReceiver);
            status.name = l.m3pro ? L"Darmoshark M3 PRO" : L"Darmoshark M3S Pro";
            status.kind = DeviceKind::Mouse;
            status.via = l.op == 0x01 ? L"USB cable" : L"2.4 GHz receiver";
            status.percent = percent;
            status.charging = l.m3pro && charging;
            status.graceSec = l.m3pro ? 1800 : 0;
            ctx.Add(status, kNrfVid, l.pid);
            if (l.op == 0x01) {
                ctx.Claim(kNrfVid, 0x0725);
                ctx.Claim(kNrfVid, 0x0734);
            }
            break;
        }
    }
}

void PollWaizowlOgm(PollContext& ctx) {
    // Owlnest (https://owlnest.waizowl.com/) uses the same Nordic battery query as the M3S Pro.
    // Limit probing to the OGM Wireless receiver and its vendor-only collection.
    constexpr USHORT kOgm = 0x0727;
    if (ctx.IsClaimed(kNrfVid, kOgm)) return;
    for (const HidColl* coll : ctx.Find(kNrfVid, kOgm, [](const HidColl& c) {
             return c.iface == 3 && c.page() == 0xFF0A && c.usage() == 1 &&
                    c.inLen() == 65 && c.outLen() == 65;
         })) {
        HidDev device;
        int percent = 0;
        bool charging = false;
        if (!device.Open(*coll) || !NrfReadBattery(device, percent, charging)) continue;

        DeviceStatus status;
        status.key = L"waizowl:" + Hex4(kNrfVid) + L":" + Hex4(kOgm);
        status.name = L"WAIZOWL OGM Wireless";
        status.kind = DeviceKind::Mouse;
        status.via = L"2.4 GHz receiver";
        status.percent = percent;
        ctx.Add(status, kNrfVid, kOgm);
        return;
    }
}
