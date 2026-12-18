// AJAZZ AJ200 / AJ200P receivers, the SONiX FEFC keyboard receiver and VGN Dragonfly Turbo mice. Untested here.
#include "drivers.h"

#include <cwctype>

#include "ask.h"

// AJAZZ AJ200 / AJ200P "NL AI" mice on their 2.4 GHz receivers (VID 363C, e.g. 363C:ED0A). Protocol as documented
// by OpenMouse mouse-protocol (AGPL-3.0, docs/ajazz-aj200p.md and src/ajazz/aj200p.ts; hardware-checked there on
// the ED1C receiver only). Vendor collection FFA0:0002, 128-byte input and output reports:
//   request  0B 13 00 ...                13 = read identity and battery
//   reply    0A|0B 13 LEN 00 <payload>   00 = ok; payload [13] charging, [14] level %, [16] 1 = wireless
void PollAjazzAj200p(PollContext& ctx) {
    constexpr USHORT kVid = 0x363C;
    const USHORT receivers[] = { 0xED00, 0xED05, 0xED08, 0xED0A, 0xED0C, 0xED1C, 0xED1E, 0xED26,
                                 0xFC08, 0xFC0A, 0xFC0C, 0xFC1C, 0xFC1E, 0xFC26 };
    for (USHORT pid : receivers) {
        if (ctx.IsClaimed(kVid, pid)) continue;
        auto colls = ctx.Find(kVid, pid, [](const HidColl& c) {
            return c.page() == 0xFFA0 && c.usage() == 0x0002 && c.inLen() == 128 && c.outLen() == 128;
        });
        if (colls.empty()) continue;
        DeviceStatus s;
        s.key = L"aj200p:" + Hex4(pid);
        s.name = HidProduct(*colls[0]);
        if (s.name.empty()) s.name = L"AJAZZ AJ200 mouse";
        s.kind = DeviceKind::Mouse;
        s.via = L"2.4 GHz receiver";
        s.graceSec = 1800;
        s.connected = false;
        for (const HidColl* c : colls) {
            HidDev d;
            if (!d.Open(*c)) continue;
            if (AskHid(d, { 0x0B, 0x13, 0x00 }, 500, [&](const std::vector<BYTE>& r) {
                    if (r.size() < 21 || (r[0] != 0x0A && r[0] != 0x0B) || r[1] != 0x13 || r[2] < 18 || r[3] != 0) return false;
                    if (r[18] < 1 || r[18] > 100) return false;
                    s.percent = r[18];
                    s.charging = r[20] != 1 && r[17] == 1;
                    s.connected = true;
                    return true;
                }))
                break;
        }
        ctx.Add(s, kVid, pid);
    }
}

// AJAZZ AK820 MAX, AULA F87 Pro V2C and other keyboards on the SONiX 2.4 GHz receiver 0C45:FEFC. Protocol as
// documented by HaloBattery (MIT, providers/aula.py: recovered from AULA HUB and confirmed on an F87 Pro V2C on
// this receiver). Vendor collection FF80:0001, 33-byte reports (report ID 0 + 32 bytes):
//   request  AA 10 00 ...
//   reply    55 10 .. ... LL ...     LL (byte 25 of the 32) = level 1..100
// No charging state. A keyboard that is off or asleep does not answer; it is then not listed (the app keeps
// the last level, dimmed).
void PollSonixFefc(PollContext& ctx) {
    constexpr USHORT kVid = 0x0C45, kPid = 0xFEFC;
    if (ctx.IsClaimed(kVid, kPid)) return;
    auto colls = ctx.Find(kVid, kPid, [](const HidColl& c) {
        return c.page() == 0xFF80 && c.usage() == 0x0001 && c.inLen() == 33 && c.outLen() == 33;
    });
    for (const HidColl* c : colls) {
        HidDev d;
        if (!d.Open(*c)) continue;
        int level = -1;
        auto accept = [&](const std::vector<BYTE>& r) {
            if (r.size() <= 25 || r[0] != 0x55 || r[1] != 0x10 || r[25] < 1 || r[25] > 100) return false;
            level = r[25];
            return true;
        };
        if (!AskHid(d, { 0x00, 0xAA, 0x10 }, 750, accept) && !AskHid(d, { 0x00, 0xAA, 0x10 }, 750, accept)) continue;
        DeviceStatus s;
        s.key = L"aula-hub:fefc";
        std::wstring name = HidProduct(*c), lower = name;
        for (auto& ch : lower) ch = (wchar_t)towlower(ch);
        bool generic = name.empty() || lower.find(L"2.4g") != std::wstring::npos || lower.find(L"dongle") != std::wstring::npos ||
                       lower.find(L"receiver") != std::wstring::npos;
        s.name = generic ? L"Wireless keyboard" : name;
        s.kind = DeviceKind::Keyboard;
        s.via = L"2.4 GHz receiver";
        s.percent = level;
        s.graceSec = 1800;
        ctx.Add(s, kVid, kPid);
        return;
    }
}

// AULA F99 MAX on the shared 05AC:024F 2.4 GHz dongle. The receiver id is the same as the SONiX keyboards in
// sonix.cpp, but this keyboard answers a different AULA HUB query and ignores the SONiX `20 01` request, which
// made it show "no battery info". Protocol from MyFinder (github.com/wushuai0802/myfinder-device-battery, issue
// #1158, captured on an F99 MAX: product string "F99 MAX Dongle", interface 3, 33-byte reports, firmware reports
// itself as 0C45:800A). Vendor collection FF60:0061, 33-byte reports (report ID 0 + 32 bytes), two exchanges:
//   request  00 AA 10 18 00 00 00 00 ...            reply 55 10 18 00 ... 45 0C 0A 80 ... LL CH ...
//   request  00 AA 10 18 18 00 00 01 ...            reply 55 10 18 18 18 00 00 01 ...
// LL = byte 25 of the 32-byte payload (1..100), CH = byte 26 (1 = charging). The identity bytes 45 0C 0A 80 tell
// this firmware apart from a SONiX reply. The second exchange carries no battery data but is part of the query.
// 2.4 GHz only. Runs before PollSonix, which shares the vendor id, and only for the exact F99 MAX product string
// so the other dongles on 05AC:024F (AJAZZ AK820 MAX, AULA F108 Pro, EPOMAKER EA75) keep the SONiX driver.
namespace {

bool QueryAulaF99Max(HidDev& d, int& level, bool& charging) {
    bool gotBattery = AskHid(d, HidFrame({ 0x00, 0xAA, 0x10, 0x18, 0x00, 0x00, 0x00, 0x00 }, 33), 750,
                            [&](const std::vector<BYTE>& r) {
                                if (r.size() != 32 || r[0] != 0x55 || r[1] != 0x10 || r[2] != 0x18 || r[3] != 0x00) return false;
                                if (r[12] != 0x45 || r[13] != 0x0C || r[14] != 0x0A || r[15] != 0x80) return false;
                                if (r[25] < 1 || r[25] > 100 || r[26] > 1) return false;
                                level = r[25];
                                charging = r[26] == 1;
                                return true;
                            });
    if (!gotBattery) return false;
    return AskHid(d, HidFrame({ 0x00, 0xAA, 0x10, 0x18, 0x18, 0x00, 0x00, 0x01 }, 33), 750,
                  [](const std::vector<BYTE>& r) {
                      return r.size() == 32 && r[0] == 0x55 && r[1] == 0x10 && r[2] == 0x18 && r[3] == 0x18 &&
                             r[4] == 0x00 && r[5] == 0x00 && r[6] == 0x01;
                  });
}

}  // namespace

void PollAulaF99Max(PollContext& ctx) {
    constexpr USHORT kVid = 0x05AC, kPid = 0x024F;
    if (ctx.IsClaimed(kVid, kPid)) return;
    auto colls = ctx.Find(kVid, kPid, [](const HidColl& c) {
        return c.iface == 3 && c.page() == 0xFF60 && c.usage() == 0x0061 && c.inLen() == 33 && c.outLen() == 33;
    });
    for (const HidColl* c : colls) {
        std::wstring product = HidProduct(*c), lower = product;
        for (auto& ch : lower) ch = (wchar_t)towlower(ch);
        if (lower != L"f99 max dongle") continue;
        HidDev d;
        if (!d.Open(*c)) continue;
        int level = -1;
        bool charging = false;
        // The keyboard only answers while it is awake on 2.4 GHz; the first request can go unanswered
        // while the link wakes up, so the whole two-frame exchange is retried once.
        if (!QueryAulaF99Max(d, level, charging) && !QueryAulaF99Max(d, level, charging)) continue;
        DeviceStatus s;
        s.key = L"aula-f99max:" + Hex4(kVid) + L":" + Hex4(kPid);
        s.name = L"AULA F99 MAX";
        s.kind = DeviceKind::Keyboard;
        s.via = L"2.4 GHz receiver";
        s.percent = level;
        s.charging = charging;
        s.graceSec = 1800;
        ctx.Add(s, kVid, kPid);
        return;
    }
}

// VGN Dragonfly Turbo mice on their 2.4 GHz receivers (VID 391D, VGN HUB's "kc2" family). Protocol from MyFinder
// (github.com/wushuai0802/myfinder-device-battery, engine/providers/vgn_kc2.py, from VGN HUB's driver), as ported in
// VGN HUB. Vendor collection FFC1:0001, numbered 64-byte reports:
//   request  B3 06 00 ...      device info (read only)
//   reply    B4 06 ... [20]    bits 0..6 = level %, 0 = asleep. No charging state.
// Runs before the VGN client driver, which shares the vendor id. Untested here.
void PollVgnTurbo(PollContext& ctx) {
    constexpr USHORT kVid = 0x391D;
    struct Mouse { USHORT pid; const wchar_t* name; };
    const Mouse mice[] = {
        { 0x1A20, L"VGN Dragonfly 3 Turbo" },        { 0x1A21, L"VGN Dragonfly 3 Turbo+" },
        { 0x1A22, L"VGN Dragonfly F1 V5 Turbo" },    { 0x1A23, L"VGN Dragonfly F1 V5 Turbo+" },
        { 0x1A35, L"VGN Dragonfly 3 MINI Turbo" },   { 0x1A36, L"VGN Dragonfly 3 MINI Turbo+" },
        { 0x1A3B, L"VGN Dragonfly F1 V5 Air Turbo" }, { 0x1A3C, L"VGN Dragonfly F1 V5 Air Turbo+" },
        { 0x1A3E, L"VGN Dragonfly 3 RT+" },
    };
    for (const Mouse& m : mice) {
        if (ctx.IsClaimed(kVid, m.pid)) continue;
        auto colls = ctx.Find(kVid, m.pid, [](const HidColl& c) {
            return c.page() == 0xFFC1 && c.usage() == 0x0001 && c.inLen() == 64 && c.outLen() == 64;
        });
        if (colls.empty()) continue;
        HidDev d;
        if (!d.Open(*colls[0])) continue;
        DeviceStatus s;
        s.key = L"vgn:" + Hex4(m.pid);
        s.name = m.name;
        s.kind = DeviceKind::Mouse;
        s.via = L"2.4 GHz receiver";
        s.graceSec = 1800;
        s.connected = false;
        AskHid(d, { 0xB3, 0x06 }, 600, [&](const std::vector<BYTE>& r) {
            if (r.size() < 21 || r[0] != 0xB4 || r[1] != 0x06) return false;
            int level = r[20] & 0x7F;
            if (level < 1 || level > 100) return false;
            s.percent = level;
            s.connected = true;
            return true;
        });
        ctx.Add(s, kVid, m.pid);
    }
}
