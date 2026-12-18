// DEXP GS Flare wireless mouse on its "2.4G Wireless Receiver" (32C2:0027).
// Protocol from krisgfx9/Wireless-Device-Battery-Monitor issue #4205 (USBPcap captures of the vendor
// "DEXP GS Flare" app and the app's own parser), not hardware-tested here:
//   vendor collection FF0F:0001, 32-byte input / 16-byte output reports, report id 0E.
//   request: output [0E 20 00 .. 00] (16 bytes)
//   reply:   input  [0E 20 03 15 45 00 1C 48 b8 b9 ..] (32 bytes)
//            b8: bit 7 = charging, bits 0..6 = battery percent; b9: bit 7 = mouse linked to the receiver.
// The receiver also pushes 0E 20 reports on link up / down, which carry the same fields.
// Read-only: the request only asks for the status report.
#include "drivers.h"

#include <algorithm>

namespace {

constexpr USHORT kVid = 0x32C2;
constexpr USHORT kPidFlare = 0x0027;

// Returns false when no status reply arrived; linked tells whether the mouse is connected.
bool QueryStatus(HidDev& d, BYTE& level, bool& linked)
{
    d.Flush();
    std::vector<BYTE> req(16, 0);
    req[0] = 0x0E;
    req[1] = 0x20;
    if (!d.Write(req)) return false;

    std::vector<BYTE> r;
    ULONGLONG end = GetTickCount64() + 1000;
    for (;;) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (left <= 0) break;
        int n = d.Read(r, std::min(left, 200));
        if (n < 0) break;
        if (n < 10 || r.size() < 10 || r[0] != 0x0E || r[1] != 0x20) continue;
        level = r[8];
        linked = (r[9] & 0x80) != 0;
        return true;
    }
    return false;
}

}  // namespace

void PollDexp(PollContext& ctx)
{
    for (auto [vid, pid] : ctx.Products(kVid)) {
        if (pid != kPidFlare) continue;
        for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) {
                 return c.page() == 0xFF0F && c.usage() == 0x0001 && c.inLen() == 32 && c.outLen() == 16;
             })) {
            HidDev d;
            if (!d.Open(*c)) continue;
            BYTE level = 0;
            bool linked = false;
            if (!QueryStatus(d, level, linked)) continue;

            DeviceStatus s;
            s.key = L"dexp:" + Hex4(pid);
            s.name = L"DEXP GS Flare";
            s.kind = DeviceKind::Mouse;
            s.via = L"2.4 GHz receiver";
            s.connected = linked;
            if (linked && (level & 0x7F) <= 100) {
                s.percent = level & 0x7F;
                s.charging = (level & 0x80) != 0;
            }
            ctx.Add(s, vid, pid);
            break;
        }
    }
}
