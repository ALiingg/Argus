// Headsets whose 2.4 GHz dongle answers the "55 65" battery read on the vendor collection FF90:0001
// (report 55, 64 bytes each way):
//   * MCHOSE X9 (3837:6045) and V9 Turbo+ (3837:600A). Protocol from HeadsetControl (GPL-3.0,
//     lib/devices/mchose_x9.hpp, from a USB capture of M HUB); the V9 Turbo+ answered 55 65 64 02 (100 %,
//     matching M HUB) in HaloBattery (MIT) issue #193 / PR #215.
//   * ATK N9 V2 Ultimate / PRO / Ultra (373B:1262 / 12D4 / 12D6). Protocol from BrimDeck (Brands/AtkHeadsets.cs,
//     after Voltide's MIT provider, checked there on an Ultimate dongle).
//   * VXE V1 (10D6:0016) and Havit H2039BG (10D6:B011), experimental. Both dongles show the same vendor
//     collection (FF90:0001, 64/64, next to FF82:0001 64/64) as the ATK N9 V2 (VXE is ATK's brand), but
//     other Actions 10D6 dongles with that collection (10D6:4801 / 4802) accept 55 65 and never reply, so
//     these two are only listed once a valid 55 xx reply comes back; silence adds and claims nothing.
//   * Dark Project HS5 V2 (10D6:B011, USB product string "DP-HS-1015"). On hardware, the same
//     request returned 55 65 01 LL (e.g. 55 65 01 1C at 28%); the third byte echoes the request
//     and the fourth is the level. No charging flag was observed. The receiver stays enumerated
//     when the headset is off and stops answering the battery query.
//
//   request  55 65 01 00 ...
//   reply    55 65 LL SS      LL = level %, SS = 02 on battery, 03 charging, 04 full, 1A headset gone
//            55 0A ...        headset off
//
// Only this read is sent.
#include "drivers.h"

#include "ask.h"

#include <algorithm>

namespace {

struct Model {
    USHORT vid, pid;
    const wchar_t* key;
    const wchar_t* name;
    bool needsReply = false;  // list only after a valid reply (unconfirmed dongles)
};

const Model kModels[] = {
    { 0x3837, 0x6045, L"mchose:x9", L"MCHOSE X9" },
    { 0x3837, 0x600A, L"mchose:v9turbo", L"MCHOSE V9 Turbo+" },
    { 0x373B, 0x1262, L"atkn9:1262", L"ATK N9 V2 Ultimate" },
    { 0x373B, 0x12D4, L"atkn9:12d4", L"ATK N9 V2 PRO" },
    { 0x373B, 0x12D6, L"atkn9:12d6", L"ATK N9 V2 Ultra" },
    { 0x10D6, 0x0016, L"vxe:v1", L"VXE V1", true },
    { 0x10D6, 0xB011, L"havit:h2039bg", L"Havit H2039BG", true },
};

}  // namespace

void PollHub5565Headsets(PollContext& ctx) {
    for (const Model& m : kModels) {
        if (ctx.IsClaimed(m.vid, m.pid)) continue;
        auto colls = ctx.Find(m.vid, m.pid, [](const HidColl& c) {
            return c.page() == 0xFF90 && c.usage() == 0x0001 && c.inLen() == 64 && c.outLen() == 64;
        });
        if (colls.empty()) continue;
        bool darkProject = false;
        if (m.vid == 0x10D6 && m.pid == 0xB011) {
            auto receiver = std::find_if(colls.begin(), colls.end(), [](const HidColl* c) {
                return HidProduct(*c) == L"DP-HS-1015";
            });
            if (receiver != colls.end()) {
                darkProject = true;
                colls = { *receiver };
            }
        }
        DeviceStatus s;
        s.key = m.key;
        s.name = darkProject ? L"Dark Project HS5 V2" : m.name;
        s.kind = DeviceKind::Headset;
        s.via = L"2.4 GHz receiver";
        s.graceSec = 600;
        s.connected = false;
        s.showLastBatteryOffline = darkProject;
        bool answered = false;
        for (const HidColl* c : colls) {
            HidDev d;
            if (!d.Open(*c)) continue;
            answered = AskHid(d, { 0x55, 0x65, 0x01 }, darkProject ? 1000 : 1500, [&](const std::vector<BYTE>& r) {
                if (r.size() < 2 || r[0] != 0x55) return false;
                if (r[1] == 0x0A) return true;  // headset off
                if (r[1] != 0x65 || r.size() < 4) return false;
                if (darkProject) {
                    if (r.size() != 64 || r[2] != 0x01 || r[3] < 1 || r[3] > 100) return false;
                    s.connected = true;
                    s.percent = r[3];
                    return true;
                }
                BYTE level = r[2], state = r[3];
                if (state == 0x1A) return true;  // headset gone
                if (state == 0x04) {
                    s.connected = true;
                    s.full = true;
                    s.percent = level <= 100 && level > 0 ? level : 100;
                    return true;
                }
                if ((state == 0x02 || state == 0x03) && level <= 100) {
                    s.connected = true;
                    s.percent = level;
                    s.charging = state == 0x03;
                    return true;
                }
                return false;
            });
            if (answered) break;
        }
        if (m.needsReply && !answered && !darkProject) continue;
        ctx.Add(s, m.vid, m.pid);
    }
}
