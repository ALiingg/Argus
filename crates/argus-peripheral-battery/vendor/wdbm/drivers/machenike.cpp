// Machenike L7 Arctic / L7 Mix. Read-state protocol from the official L7 Mix
// app 1.0.0.8 (DeviceDriver.exe), verified on an L7 Arctic over receiver and cable.
// See docs/machenike.md for attribution, captured replies and field semantics.
// Feature report 51, command 06, 21 bytes: [10] mode/link, [11] %, [12] charging.
#include "drivers.h"
#include "family_readers.h"

namespace {
constexpr USHORT kVendor = 0x248A, kReceiver = 0xFF4C, kCable = 0xFF4E;
constexpr USHORT kStatusLength = 21;

bool IsStatusCollection(const HidColl& c, bool cable) {
    return c.iface == (cable ? 2 : 1) && c.page() == 0x008C && c.usage() == 1 &&
           c.inLen() == 33 && c.outLen() == 33 && c.featLen() == 1001;
}

bool DecodeStatus(const std::vector<BYTE>& r, bool cable, DeviceStatus& s) {
    if (r.size() != kStatusLength || r[0] != 0x51 || r[1] != 0x06 ||
        r[4] != 0x8A || r[5] != 0x24 || r[6] != 0x4E || r[7] != 0xFF ||
        (r[10] & 7) != (cable ? 0 : 1)) return false;
    // The wireless link bit is clear on the cable too; the USB connection itself is authoritative there.
    bool connected = cable || (r[10] & 8) != 0;
    if (connected && (r[11] > 100 || r[12] > 1)) return false;
    s.connected = connected;
    s.percent = connected ? r[11] : -1;  // 0% is valid, not an offline sentinel
    s.charging = connected && r[12] == 1;
    return true;
}

bool QueryStatus(HidDev& d, bool cable, DeviceStatus& s) {
    std::vector<BYTE> request(kStatusLength, 0);
    request[0] = 0x51;
    request[1] = 0x06;
    ULONGLONG deadline = GetTickCount64() + 200;
    if (!d.SetFeature(request)) return false;
    // Allow the reply to replace the receiver's previous feature response. An open vendor app
    // can leave unrelated replies here, so accept only this command's validated status frame.
    // At least 12 reads even when the timer tick or a busy CPU stretches each Sleep past 10 ms.
    for (int attempt = 0; attempt < 12 || GetTickCount64() < deadline; ++attempt) {
        Sleep(10);
        std::vector<BYTE> r;
        if (d.GetFeature(0x51, r) && DecodeStatus(r, cable, s)) return true;
    }
    return false;
}
}  // namespace

// Feature 51 command 06, as the vendors' own DeviceDriver.exe sends it. The reply carries the mouse's
// vendor id at bytes 4-5, which identifies a Telink device (keychron.cpp:249-251 checks the same bytes).
// Byte 10 carries the link like DecodeStatus reads it: mode 0 is the cable, mode 1 is the 2.4 GHz link and
// bit 3 says the mouse is awake behind the receiver; mode 1 without bit 3 reports no live level.
bool TelinkStatusRead(const HidColl& collection, USHORT vendorId, DeviceStatus& status) {
    HidColl statusCollection = collection;
    statusCollection.caps.FeatureReportByteLength = kStatusLength;  // report 51 is 21 bytes, not the 1001-byte macro report
    HidDev device;
    if (!device.OpenFeatureOnly(statusCollection)) return false;
    std::vector<BYTE> request(kStatusLength, 0);
    request[0] = 0x51;
    request[1] = 0x06;
    if (!device.SetFeature(request)) return false;
    const ULONGLONG deadline = GetTickCount64() + 200;
    do {
        Sleep(10);
        std::vector<BYTE> reply;
        if (!device.GetFeature(0x51, reply) || reply.size() < 13) continue;
        if (reply[0] != 0x51 || reply[1] != 0x06 || reply[2] != 0x01) continue;
        if ((USHORT)(reply[4] | (reply[5] << 8)) != vendorId) continue;
        const BYTE mode = reply[10] & 7;
        if (mode > 1) continue;  // neither cable nor 2.4 GHz
        const bool connected = mode == 0 || (reply[10] & 8) != 0;  // cable, or receiver with the mouse linked
        status.connected = connected;
        if (connected) {
            if (reply[11] > 100 || reply[12] > 1) continue;
            status.percent = reply[11];
            status.charging = reply[12] == 0x01;
        }
        return true;
    } while (GetTickCount64() < deadline);
    return false;
}

void PollMachenike(PollContext& ctx) {
    bool haveCable = false;
    // A live cable reading takes precedence over the dongle's cached/disconnected mouse state.
    for (USHORT pid : { kCable, kReceiver }) {
        if (ctx.IsClaimed(kVendor, pid)) continue;
        bool cable = pid == kCable;
        for (const HidColl* c : ctx.Find(kVendor, pid, [cable](const HidColl& c) { return IsStatusCollection(c, cable); })) {
            if (HidProduct(*c) != L"L7 Mix") continue;
            // Reserve even on I/O failure: the later Ajazz poller shares VID 248A and would
            // otherwise send its different command to the L7's cable collection.
            ctx.Claim(kVendor, pid);
            if (haveCable) break;
            HidColl status = *c;
            // 1001 is the largest report on this collection (macro data). Report 51 is 21 bytes;
            // use its exact length in the common HID layer, as the official application does.
            status.caps.FeatureReportByteLength = kStatusLength;
            HidDev d;
            if (!d.OpenFeatureOnly(status)) break;
            DeviceStatus s;
            if (!QueryStatus(d, cable, s)) break;
            s.key = L"machenike:l7";  // keep the same tray entry when switching cable/receiver
            s.name = L"Machenike L7 Arctic / L7 Mix";
            s.kind = DeviceKind::Mouse;
            s.via = cable ? L"USB cable" : L"2.4 GHz receiver";
            s.graceSec = cable ? 0 : 1800;
            haveCable = cable;
            ctx.Add(s, kVendor, pid);
            break;  // one exact status collection and one bounded query per product
        }
    }
}
