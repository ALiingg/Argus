// MCHOSE wireless mice on the 2.4 GHz receiver or USB cable (VID 5253): L7 / L7 Pro / L7 Ultra,
// M7 / M7 Ultra, A7 / A7 Ultra, K7 (the receiver PID is 1020 for several of them, so the model is
// not told apart by PID; the product string is used for the name). The same protocol also runs on
// the Realtek ODM dongles with VID 3837 (A5 V2 Ultra receiver 3837:100C verified on real hardware;
// the A7 V2 Ultra+ receiver 3837:100B is requested in issue 227, and 1001 / 100A / 1012 appear as
// MCHOSE products in the protocol projects). Other 3837 products (the G3 V2, keyboards) use other
// protocols and are deliberately not probed here.
//   request: 65-byte feature report on the vendor collection FF01:0001, report id 0x12, payload
//            [06 00 00 ...] with EVERY payload byte inverted (^ 0xFF), padding included
//   reply:   the same report read back: [12][F9 = 06 ^ FF][payload, inverted]
//            payload = paired vid:u16, model:u16, firmware:u32,
//            flags:u8 (09 on the receiver, 00 on the cable), level:u8, charging:u8
// The receiver only has a value while the mouse itself is awake: asleep, it still echoes the
// command but with an all-zero payload, so that is reported as "asleep" (the last value is kept).
// The request must be sent again for every read attempt; reading again without asking returns
// the request itself.
// Protocol: github.com/alexfrih/mchose-linux (PROTOCOL.md, recovered from MCHOSE's M HUB driver),
// confirmed on a real MCHOSE L7 Ultra (5253:1020, receiver) and MCHOSE A5 V2 Ultra (3837:100C,
// receiver, level verified against the vendor software).
#include "drivers.h"

#include <cwctype>

namespace {

const USHORT kVid = 0x5253;
const USHORT kVidRealtek = 0x3837;
// 3837 dongle PIDs seen in the wild; kept explicit so keyboards and the G3 V2 on the same vendor
// id are never probed with this protocol.
const USHORT kRealtekPids[] = { 0x100C, 0x100B, 0x100A, 0x1009, 0x1001, 0x1012 };
const BYTE kCmdStatus = 0x06;
// Feature reports, in the order they are tried. Some receivers answer on the family's short report 11
// instead of 12 (same bytes): HaloBattery (MIT, providers/mchose.py, M7 Ultra on 5253:1020) and MouseDock
// (MIT, docs/A7-ULTRA-M2-V5-HE.md, A7 Ultra on 5253:1020) read it there (L7 Ultra+).
const BYTE kReports[] = { 0x12, 0x11 };
// MCHOSE A5 Ultra on Realtek's own vendor id: asked only when the product string names it, on report 11, with
// the vid field 0001 or 0BDA followed by its own pid (M HUB's V2 read; battery-hub's mchose-mouse.js and
// myfinder's capture). Level 0 is the receiver without its mouse.
const USHORT kA5UltraVid = 0x0BDA, kA5UltraPid = 0x4762;

bool IsA5Ultra(USHORT vid, USHORT pid) { return vid == kA5UltraVid && pid == kA5UltraPid; }

// Returns 1 for a status reply, 0 for a valid echo with an empty payload (mouse asleep), -1 otherwise.
int ParseStatus(const std::vector<BYTE>& r, BYTE report, USHORT vid, USHORT pid, int& level, int& charging, int& flags) {
    if (r.size() < 13 || r[0] != report || r[1] != (kCmdStatus ^ 0xFF)) return -1;
    BYTE p[11];
    for (int i = 0; i < 11; i++) p[i] = r[2 + i] ^ 0xFF;
    bool allZero = true;
    for (BYTE b : p)
        if (b) allZero = false;
    if (allZero) return 0;
    const USHORT pairedVid = (USHORT)(p[0] | (p[1] << 8));
    const USHORT model = (USHORT)(p[2] | (p[3] << 8));
    if (IsA5Ultra(vid, pid)) {
        if ((pairedVid != 0x0001 && pairedVid != 0x0BDA) || model != kA5UltraPid || p[9] > 100) return -1;
        if (p[9] == 0) return 0;
    } else {
        // The L7 Ultra+ on the shared 5253:1020 receiver reports its paired identity as 3837:4016.
        const bool l7UltraPlus = vid == kVid && pid == 0x1020 && pairedVid == kVidRealtek && model == 0x4016;
        if (pairedVid != vid && !(vid == kVidRealtek && pairedVid == 0x41E4) && !l7UltraPlus) return -1;
    }
    level = p[9];
    charging = p[10];
    flags = p[8];
    return level <= 100 ? 1 : -1;
}

void PollProduct(PollContext& ctx, USHORT vid, USHORT pid) {
    for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) { return c.page() == 0xFF01 && c.usage() == 0x0001 && c.featLen() >= 65; })) {
        HidDev d;
        if (!d.OpenFeatureOnly(*c)) continue;
        int state = -1, level = 0, charging = 0, flags = 0;
        for (BYTE report : kReports) {
            if (IsA5Ultra(vid, pid) && report != 0x11) continue;
            std::vector<BYTE> req(c->featLen(), 0xFF);  // inverted zero padding
            req[0] = report;
            req[1] = kCmdStatus ^ 0xFF;
            for (int attempt = 0; attempt < 5 && state != 1; attempt++) {
                if (attempt) Sleep(100);
                std::vector<BYTE> r;
                if (!d.SetFeature(req)) break;
                Sleep(120);
                if (!d.GetFeature(report, r)) continue;
                int st = ParseStatus(r, report, vid, pid, level, charging, flags);
                if (st > state) state = st;
            }
            if (state >= 0) break;
        }
        if (state < 0) continue;  // not answering this protocol
        DeviceStatus s;
        s.key = L"mchose:" + Hex4(pid);
        s.name = HidProduct(*c);
        if (s.name.empty()) s.name = L"MCHOSE mouse";
        s.kind = DeviceKind::Mouse;
        if (state == 1) {
            s.percent = Clamp100(level);
            s.charging = charging != 0;
            s.via = flags == 0 && charging ? L"USB cable" : L"2.4 GHz receiver";
        } else {
            s.asleep = true;
            s.via = L"2.4 GHz receiver";
        }
        ctx.Add(s, vid, pid);
        break;
    }
}

}  // namespace

void PollMchose(PollContext& ctx) {
    for (auto [vid, pid] : ctx.Products(kVid)) {
        PollProduct(ctx, vid, pid);
    }
    for (USHORT pid : kRealtekPids) {
        if (ctx.IsClaimed(kVidRealtek, pid)) continue;
        // The vid field differs between 3837 dongles: 41E4 on the A5 V2 Ultra (100C), 3837 on the
        // K7 Ultra (1001).
        PollProduct(ctx, kVidRealtek, pid);
    }
    if (!ctx.IsClaimed(kA5UltraVid, kA5UltraPid)) {
        auto colls = ctx.Find(kA5UltraVid, kA5UltraPid, [](const HidColl&) { return true; });
        if (!colls.empty()) {
            std::wstring n = HidProduct(*colls[0]);
            for (auto& ch : n) ch = (wchar_t)towlower(ch);
            while (!n.empty() && n.back() == L' ') n.pop_back();
            while (!n.empty() && n.front() == L' ') n.erase(n.begin());
            if (n == L"a5 ultra" || n == L"mchose a5 ultra") PollProduct(ctx, kA5UltraVid, kA5UltraPid);
        }
    }
}
