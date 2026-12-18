// Redragon wireless mice on Areson/CompX 2.4 GHz receivers (vendor 25A7), e.g. M913 Impact Elite
// and M915RGB-WL. The battery is not pushed; it has to be asked for with a read-only "GetPower"
// command, so nothing is ever written to the mouse (no LED, DPI or configuration report):
//   request  SET_FEATURE on the FF02:0002 collection of interface 1, 17 bytes:
//            [08][04][00 ...][checksum]  checksum = 0x55 - sum(bytes 0..15)
//   reply    input report on the FF01:0000 collection of interface 1:
//            [09][04][00][..][..][..][level][charging][00 ...][checksum]
//            the whole frame sums to 0x55 (mod 256); level is 0..10 -> 0..100%
//            (the official software showed 80% for level 8); charging is any non-zero byte.
// Sources:
//  * https://github.com/Qehbr/m913-ctl (M913 Linux driver: 17-byte frames, 0x55 checksum)
//  * https://github.com/Doomguy-BFG9000/redragon-m913-battery-tray (M913 battery reader)
//  * own capture of the official Redragon software against an M915RGB-WL on the 25A7:FA07
//    receiver, which is what pinned down the two collections and the reply layout above.
// Only the FA07/FA08/FA09/FA0A/FA34/FA48/FA49/FA55/FA99 product ids are handled: the FA7B/FA7C
// family reports the level on a different scale, and reporting it here would show a wrong percentage.
// FA99 is the Xtrfy M4 RGB Wireless (device request #2448, untested), FA09 covers the Redragon
// Sniper Pro and M801P-RGB (device requests #3740, #2230, #4319, untested): their dumps list the
// same two collections, if1 FF02:0002 with a 17-byte feature report and if1 FF01:0000 with 17-byte
// input reports.
#include "drivers.h"

namespace {

// One GetPower exchange. percent is 0..100, or -1 when the mouse never answered.
// `flexible` also accepts the sibling Fantech reply layout (level 0..100 directly), used by some
// 25A7 receivers such as the Xtrfy M4 (FA99): the level is then at byte 5/6 instead of byte 6 in
// tens. Both variants answer the same read-only 08 04 request, so nothing new is sent to the mouse.
struct Power {
    int percent = -1;
    bool charging = false;
};

bool QueryPower(HidDev& cmd, HidDev& reply, Power& out, bool flexible) {
    std::vector<BYTE> req(17, 0);
    req[0] = 0x08;  // report id
    req[1] = 0x04;  // GetPower
    int sum = 0;
    for (int i = 0; i < 16; i++) sum += req[i];
    req[16] = (BYTE)(0x55 - sum);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (attempt) Sleep(200);
        reply.Flush();  // a report queued before the request would be mistaken for the answer
        if (!cmd.SetFeature(req)) return false;  // receiver gone; retrying will not help
        std::vector<BYTE> r;
        if (reply.Read(r, 1800) < 17) continue;  // asleep or out of range
        unsigned total = 0;
        for (BYTE b : r) total += b;
        if ((total & 0xFF) == 0x55 && r[0] == 0x09 && r[1] == 0x04 && r[2] == 0x00 && r[6] <= 10) {
            out.percent = Clamp100(r[6] * 10);  // Areson: level in tens (0..10)
            out.charging = r[7] != 0;
            return true;
        }
        if (flexible) {
            // Fantech-style reply: the command byte can be at index 0 or 1, and the level is
            // a plain percentage. Accepted only for products we know need it (FA99).
            auto plausible = [&](size_t level, size_t charge) {
                if (r.size() <= charge) return false;
                int p = r[level], c = r[charge];
                if (p < 1 || p > 100 || c > 1) return false;
                out.percent = p;
                out.charging = c != 0;
                return true;
            };
            if (r[0] == 0x04 && plausible(5, 6)) return true;
            if (r[0] == 0x04 && plausible(4, 5)) return true;
            if (r[1] == 0x04 && plausible(6, 7)) return true;
        }
        continue;
    }
    return false;
}

// Appends the mouse behind one receiver. Returns false (claiming nothing) when it does not answer,
// so a sleeping mouse simply keeps its last reading instead of clearing it.
bool Probe(PollContext& ctx, const HidColl& cmdColl, const HidColl& replyColl, USHORT vid, USHORT pid) {
    HidDev cmd;
    if (!cmd.OpenFeatureOnly(cmdColl)) return false;  // zero access is enough for feature reports
    HidDev reply;
    if (!reply.Open(replyColl)) return false;
    Power p;
    if (!QueryPower(cmd, reply, p, pid == 0xFA99)) return false;

    DeviceStatus s;
    s.key = L"areson:" + Hex4(vid) + L":" + Hex4(pid);
    s.name = pid == 0xFA99 ? L"Xtrfy M4 RGB Wireless" : L"Redragon wireless mouse";
    s.kind = DeviceKind::Mouse;
    s.via = L"2.4 GHz receiver";
    s.percent = p.percent;
    s.charging = p.charging;
    s.graceSec = 1800;  // existing UI keeps the last reading, dimmed, while the mouse sleeps
    ctx.Add(s, vid, pid);
    return true;
}

}  // namespace

void PollAreson(PollContext& ctx) {
    for (auto [vid, pid] : ctx.Products(0x25A7)) {
        // FA4A, FA09 and FA0A/FA34/FA48/FA49/FA55: the same two collections as FA07 / FA08; their
        // level scale is not confirmed yet.
        if (pid != 0xFA07 && pid != 0xFA08 && pid != 0xFA09 && pid != 0xFA0A && pid != 0xFA34 &&
            pid != 0xFA48 && pid != 0xFA49 && pid != 0xFA55 && pid != 0xFA99 && pid != 0xFA4A) continue;  // FA7B/FA7C: another scale
        bool done = false;
        for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) {
                 return c.iface == 1 && c.page() == 0xFF02 && c.usage() == 0x0002 && c.featLen() >= 17;
             })) {
            for (const HidColl* i : ctx.Find(vid, pid, [](const HidColl& c) {
                     return c.iface == 1 && c.page() == 0xFF01 && c.usage() == 0x0000 && c.inLen() >= 17;
                 })) {
                if (Probe(ctx, *c, *i, vid, pid)) done = true;
                if (done) break;
            }
            if (done) break;
        }
    }
}
