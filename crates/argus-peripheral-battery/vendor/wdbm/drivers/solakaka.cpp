// Solakaka SM809 Pro wireless mouse (ELAN controller): 2.4 GHz receiver 04F3:026F ("2.4G Wireless mouse"),
// USB cable 04F3:026E ("MMO Gaming Mouse"). Battery is pushed; no commands or handshake are sent.
// Source: captures from the owner's mouse (hardware-tested on receiver and cable). On interface 1, the
// 000A:0000 input collection (32-byte reports) carries report 04 about every 5 s:
//     04 LL 01 01 PP CC 00 00 01 11 00 01 00 ...
//   LL  1 = the mouse currently reports over this link. While the cable is plugged in, the receiver
//       keeps sending the same frame with LL = 0 and the cable interface sends LL = 1. With the mouse
//       switched off, the receiver keeps pushing LL = 0 with the last known (stale) percent, so an LL = 0
//       frame is never shown as a reading.
//   PP  battery percent (vendor app "GamingMS" shows it as Sufficient / Normal / Insufficient).
//       Observed 0x3C (60) while charging and 0x32 (50) right after unplugging: the level reads
//       higher while the cable is connected.
//   CC  1 while charging over the cable, 0 otherwise.
// Exact product ids only: vendor 04F3 is ELAN, which is also used by touchpads and other devices.
#include "drivers.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>

namespace {

struct Frame {
    int percent = -1;
    bool charging = false;
    bool active = false;  // LL: the mouse is reporting over this link
};

bool Decode(const std::vector<BYTE>& r, Frame& f) {
    if (r.size() < 12 || r[0] != 0x04 || r[2] != 0x01 || r[3] != 0x01) return false;
    if (r[1] > 1 || r[4] > 100 || r[5] > 1) return false;
    f.active = r[1] == 1;
    f.percent = r[4];
    f.charging = r[5] == 1;
    return true;
}

// Keep handles open between polls (like the Rapoo driver) so Windows queues the pushed reports
// that arrive during the refresh interval; the next poll then reads them without waiting.
std::map<std::wstring, std::unique_ptr<HidDev>> g_sm809;  // by collection path

bool DrainQueued(HidDev& d, Frame& f) {
    bool got = false;
    for (int i = 0; i < 64; i++) {
        std::vector<BYTE> r;
        if (d.Read(r, 30) < 0) break;
        if (Decode(r, f)) got = true;  // keep the newest frame
    }
    return got;
}

bool WaitFrame(HidDev& d, Frame& f, ULONGLONG end) {
    do {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        std::vector<BYTE> r;
        if (left <= 0 || d.Read(r, left) < 0) return false;
        if (Decode(r, f)) return true;
    } while (GetTickCount64() < end);
    return false;
}

bool ReadFrame(std::unique_ptr<HidDev>& slot, const HidColl& c, Frame& f, bool fresh) {
    if (!fresh && DrainQueued(*slot, f)) return true;
    // The mouse pushes every 5 s, so the first read after opening (or after a reconnect) waits up to 5 s,\r
    // as the Rapoo driver does. One absolute deadline covers unrelated reports. Later polls drain the\r
    // reports Windows queued on the persistent handle instead of waiting.
    ULONGLONG start = GetTickCount64();
    ULONGLONG end = start + 5000;
    if (WaitFrame(*slot, f, end)) return true;
    // A persistent handle that fails at once (receiver unplugged and replugged between polls): reopen once.
    if (!fresh && GetTickCount64() - start < 50) {
        slot->Close();
        if (slot->OpenReadOnly(c)) return WaitFrame(*slot, f, end);
    }
    return false;
}

}  // namespace

void PollSolakaka(PollContext& ctx) {
    std::set<std::wstring> present;
    for (auto [vid, pid] : ctx.Products(0x04F3)) {
        if (pid != 0x026E && pid != 0x026F) continue;
        const bool cable = pid == 0x026E;
        for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) {
                 return c.page() == 0x000A && c.usage() == 0x0000 && c.inLen() == 32;
             })) {
            present.insert(c->path);
            auto& slot = g_sm809[c->path];
            bool fresh = !slot;
            if (fresh) {
                slot = std::make_unique<HidDev>();
                if (!slot->OpenReadOnly(*c)) {
                    g_sm809.erase(c->path);
                    continue;
                }
            }
            Frame f;
            if (!ReadFrame(slot, *c, f, fresh)) continue;
            ctx.Claim(vid, pid);
            if (!f.active) break;  // the other link (cable) carries the reading

            DeviceStatus s;
            s.key = L"solakaka:sm809pro";
            s.name = L"Solakaka SM809 Pro";
            s.kind = DeviceKind::Mouse;
            s.via = cable ? L"USB cable" : L"2.4 GHz receiver";
            s.percent = f.percent;  // Decode() accepts 0..100 only
            s.charging = f.charging;
            s.graceSec = 1800;  // keep the last reading, dimmed, while the mouse sleeps

            auto existing = std::find_if(ctx.out.begin(), ctx.out.end(),
                                         [&](const DeviceStatus& o) { return o.key == s.key; });
            if (existing == ctx.out.end()) ctx.Add(s, vid, pid);
            else if (cable) *existing = s;  // prefer the cable while it is plugged in
            break;
        }
    }
    for (auto it = g_sm809.begin(); it != g_sm809.end();)
        it = present.count(it->first) ? std::next(it) : g_sm809.erase(it);
}