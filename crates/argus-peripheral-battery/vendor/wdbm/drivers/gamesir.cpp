// GameSir Nova Lite / Nova 2 / Nova 2 Lite on the 2.4 GHz receiver (3537:1098) or a USB cable.
// XInput reports these as a wired pad, so the battery is read from the vendor collection
// (usage page FF7A, 64-byte reports, no report ID) with the "device info" query GameSir's own
// client uses:
//   Request: 01 01
//   Reply:   [0]=01, [1..5] receiver address, [10..11] receiver firmware, [18] battery:
//            0..100 percent, FF = charging (no percentage while on the cable)
// Unsolicited "F4 00" state frames arrive on the same collection and are skipped.
// Protocol reference: github.com/WWWyyy452/GamesirBatteryTray and
// github.com/AJAY0406/Gamesir-Nova-2-Lite-Battery-Detection (both MIT).
//
// Cyclone 2 (3537:100B, XInput mode, 2.4 GHz receiver or cable): XInput reports it as wired, so the
// battery is read from the vendor collection FFF0:0040 (64-byte reports, ids 0F out / 12 in):
//   Request: 0F 03 (read-only; it makes the pad stream state frames)
//   Reply:   input report 12: [35] = cable/charging flag, [36] = battery percent (0..100)
// Protocol reference: github.com/vdemonchy/cyclone2-linux (docs/protocol.md); confirmed on a real
// Cyclone 2 (the level was read while on battery).
//
// From issue #2787 (read out of GameSir's client, untested on hardware):
//  * NOVA VISION (3537:1141 cable / 10BD wireless) and T3XS (105A / 10BE) answer the same FF7A "01 01"
//    query, but [18] carries bit 7 = charging and the low 7 bits = percent.
//  * Cyclone 3 (10ED / 10EF) and N3S (10E8 / 10E9), FF7A, 64-byte frames: BaseInfo query
//    Request: 00 20 00 04 24 (report id 00, zero padded)
//    Reply:   20 00 23 <31-byte payload> <checksum>: [21] = battery 0..100, [22] = 1 while on USB / dock
#include "drivers.h"

#include <algorithm>

namespace {

const USHORT kVid = 0x3537;

// 1098: receiver with a controller linked (it re-enumerates under another id when the pad is off).
// 100F: Nova 2 Lite on a cable.
bool IsNova(USHORT pid) { return pid == 0x1098 || pid == 0x100F || pid == 0x1040; }  // 1040: Nova Lite 2 receiver (issue #47, same FF7A collection; untested)
// NOVA VISION and T3XS: bit 7 of the level is the charging flag (issue #2787).
bool IsNovaBit7(USHORT pid) { return pid == 0x1141 || pid == 0x10BD || pid == 0x105A || pid == 0x10BE; }
// 100B: Cyclone 2 with the controller linked or on a cable (the receiver is 0575 while no pad is on).
bool IsCyclone2(USHORT pid) { return pid == 0x100B; }
bool IsCyclone3(USHORT pid) { return pid == 0x10ED || pid == 0x10EF || pid == 0x10E8 || pid == 0x10E9; }

const wchar_t* NovaName(USHORT pid) {
    if (pid == 0x1141 || pid == 0x10BD) return L"GameSir Nova Vision";
    if (pid == 0x105A || pid == 0x10BE) return L"GameSir T3XS";
    return L"GameSir Nova";
}

bool IsNovaCable(USHORT pid) { return pid == 0x100F || pid == 0x1141 || pid == 0x105A; }

void PollCyclone3(PollContext& ctx, USHORT vid, USHORT pid) {
    for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) { return c.page() == 0xFF7A && c.outLen() >= 6 && c.inLen() >= 36; })) {
        HidDev d;
        if (!d.Open(*c)) continue;
        d.Flush();
        if (!d.Write({ 0x00, 0x20, 0x00, 0x04, 0x24 })) continue;
        std::vector<BYTE> r;
        bool found = false;
        ULONGLONG end = GetTickCount64() + 800;
        while (!found && (LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
            if (d.Read(r, 200) < 35) continue;
            found = r[0] == 0x20 && r[1] == 0x00 && r[2] == 0x23 && r[21] <= 100;
        }
        if (!found) continue;
        DeviceStatus s;
        s.key = L"gamesir:" + Hex4(pid);
        s.name = (pid == 0x10E8 || pid == 0x10E9) ? L"GameSir N3S" : L"GameSir Cyclone 3";
        s.kind = DeviceKind::Gamepad;
        s.via = L"2.4 GHz receiver or USB";
        s.percent = r[21];
        s.charging = r[22] == 1;
        ctx.Add(s, vid, pid);
        break;
    }
}
// G7 Pro 8K PC (Aimlabs) on its cable (10C5) or 2.4 GHz receiver (10C6): the same 12 report on FFF0:0040, asked
// with 0F F2 (tested on hardware by a user). An unpaired
// receiver streams report 12 followed by zeros only.
bool IsG7Pro8k(USHORT pid) { return pid == 0x10C5 || pid == 0x10C6 || pid == 0x10B8; }

}  // namespace

void PollGameSir(PollContext& ctx) {
    for (auto [vid, pid] : ctx.Products(kVid)) {
        bool bit7 = IsNovaBit7(pid);
        if (!IsNova(pid) && !bit7) continue;
        for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) { return c.page() == 0xFF7A && c.outLen() >= 3; })) {
            HidDev d;
            if (!d.Open(*c)) continue;
            d.Flush();
            if (!d.Write({ 0x00, 0x01, 0x01 })) continue;
            std::vector<BYTE> r;
            bool found = false;
            ULONGLONG end = GetTickCount64() + 800;
            while (!found && (LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
                if (d.Read(r, 200) < 19) continue;
                if (r[0] != 0x01) continue;  // state frame (F4 00 ...) or anything else
                found = true;
            }
            if (!found) continue;
            BYTE level = bit7 ? (BYTE)(r[18] & 0x7F) : r[18];
            if (level > 100 && (bit7 || level != 0xFF)) continue;
            DeviceStatus s;
            s.key = L"gamesir:" + Hex4(pid);
            s.name = NovaName(pid);
            s.kind = DeviceKind::Gamepad;
            s.via = IsNovaCable(pid) ? L"USB cable" : L"2.4 GHz receiver";
            if (bit7) {
                s.percent = level;
                s.charging = (r[18] & 0x80) != 0;
            } else if (level == 0xFF) {
                s.charging = true;  // percent stays -1: the last known value is kept
            } else {
                s.percent = level;
            }
            ctx.Add(s, vid, pid);
            break;
        }
    }
}

void PollGameSirCyclone(PollContext& ctx) {
    for (auto [vid, pid] : ctx.Products(kVid)) {
        if (IsCyclone3(pid)) {
            PollCyclone3(ctx, vid, pid);
            continue;
        }
        const bool g7 = IsG7Pro8k(pid);
        if (!IsCyclone2(pid) && !g7) continue;
        for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) { return c.page() == 0xFFF0 && c.usage() == 0x0040 && c.outLen() >= 3 && c.inLen() >= 37; })) {
            HidDev d;
            if (!d.Open(*c)) continue;
            d.Flush();
            if (!d.Write({ 0x0F, (BYTE)(g7 ? 0xF2 : 0x03) })) continue;
            std::vector<BYTE> r;
            bool found = false;
            ULONGLONG end = GetTickCount64() + 1500;
            while (!found && (LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
                if (d.Read(r, 200) < 37) continue;
                found = r[0] == 0x12 && r[36] <= 100;  // the 0x10 event reports carry no battery
                if (found && g7) found = std::any_of(r.begin() + 1, r.end(), [](BYTE b) { return b != 0; });
            }
            if (!found) continue;
            DeviceStatus s;
            s.key = L"gamesir:" + Hex4(pid);
            s.name = g7 ? L"GameSir G7 Pro 8K" : L"GameSir Cyclone 2";
            s.kind = DeviceKind::Gamepad;
            s.via = g7 ? (pid == 0x10C5 ? L"USB cable" : L"2.4 GHz receiver") : L"2.4 GHz receiver or USB";
            s.percent = r[36];
            s.charging = g7 ? (r[35] & 1) != 0 : r[35] == 1;
            ctx.Add(s, vid, pid);
            break;
        }
    }
}
