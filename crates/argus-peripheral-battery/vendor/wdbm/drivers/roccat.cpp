// ROCCAT Syn Max Air headset (1E7D:3A3F) on its 2.4 GHz receiver, a Turtle Beach "Stellar Wireless" platform
// sold under the ROCCAT brand (the Stealth 600 / 700 Gen 2 family uses the same receiver layout).
// Protocol captured with USBPcap from ROCCAT Swarm (firmware 1.08).
//   The receiver's vendor collection FF00:0001 (interface 0) has 64-byte unnumbered input and output reports and
//   relays one request to the headset, the same request Swarm sends every 6 s:
//     request  8A 07 06 01
//     reply    8A 83 06 02 LL 00 V1 V1 V2 V2 CC
//              LL     coarse level 0..5 (what Swarm displays; 6 while charging)
//              V1 V1  cell voltage in mV, little-endian, 20 mV resolution (50 0F = 3920 mV)
//              V2 V2  second (filtered) voltage
//              CC     01 while charging / on the dock
//   Byte 0 is a tag the headset echoes, so the reply can be told from the unsolicited E0..E6 event reports
//   (mic arm, wheels) the headset pushes on the same collection. No reply within 1.5 s: headset switched off or
//   asleep while the receiver stays enumerated.
// Percent comes from a voltage curve measured on one unit over a full discharge under typical load (audio and
// RGB on): 14.5 h from 4080 mV to 3660 mV, about 16 h in total, which matches the manufacturer's rating. While
// charging the terminal voltage jumps by 200-300 mV within minutes and says little about the state of charge, so
// only the device's own level is shown then. Nothing on the headset is changed; the request is read-only.
#include "drivers.h"

#include "roccat_xp_air_protocol.h"

namespace {

constexpr USHORT kVid = 0x1E7D;
constexpr USHORT kSynMaxAir = 0x3A3F;

// Discharging under load: voltage (mV) -> percent, measured on hardware.
struct Point { int mv, pct; };
const Point kDischarge[] = { { 4080, 100 }, { 4040, 97 }, { 4000, 92 }, { 3960, 86 }, { 3920, 78 }, { 3900, 74 },
                             { 3880, 70 },  { 3840, 66 }, { 3820, 63 }, { 3800, 60 }, { 3780, 53 }, { 3760, 45 },
                             { 3740, 34 },  { 3720, 26 }, { 3700, 20 }, { 3680, 15 }, { 3660, 11 }, { 3640, 7 },
                             { 3600, 3 },   { 3500, 0 } };

}  // namespace

int RoccatSynPercentFromMillivolts(int mv) {
    const size_t n = sizeof(kDischarge) / sizeof(kDischarge[0]);
    if (mv >= kDischarge[0].mv) return kDischarge[0].pct;
    if (mv <= kDischarge[n - 1].mv) return kDischarge[n - 1].pct;
    for (size_t i = 0; i + 1 < n; i++) {
        const Point& a = kDischarge[i];
        const Point& b = kDischarge[i + 1];
        if (mv <= a.mv && mv >= b.mv) return b.pct + (mv - b.mv) * (a.pct - b.pct) / (a.mv - b.mv);
    }
    return 0;
}

// Decodes the 8A 83 06 02 ... status reply (hidapi-style buffer, r[0] == 0x8A). False when it is not one.
bool RoccatSynDecode(const std::vector<BYTE>& r, DeviceStatus& s) {
    if (r.size() < 10 || r[0] != 0x8A || r[1] != 0x83 || r[2] != 0x06) return false;
    const int level = r[4];
    const int mv = r[6] | (r[7] << 8);
    const bool charging = r.size() > 10 && r[10] == 0x01;
    s.kind = DeviceKind::Headset;
    s.millivolts = mv;
    s.charging = charging;
    s.connected = true;
    if (charging) {
        // Terminal voltage says little while charging: show the device's own coarse level.
        s.percent = -1;
        s.full = mv >= 4180;
        s.levelText = s.full ? L"Full" : L"Charging";
        s.detail = std::to_wstring(mv) + L" mV, level " + std::to_wstring(level < 5 ? level : 5) + L"/5";
    } else {
        s.percent = RoccatSynPercentFromMillivolts(mv);
        s.detail = std::to_wstring(mv) + L" mV, level " + std::to_wstring(level < 5 ? level : 5) + L"/5";
    }
    return true;
}

namespace {

// Sends the status request and waits for the reply with our tag, skipping the headset's event reports.
bool Query(HidDev& d, std::vector<BYTE>& reply) {
    d.Flush();
    if (!d.Write({ 0x00, 0x8A, 0x07, 0x06, 0x01 })) return false;
    const ULONGLONG deadline = GetTickCount64() + 1500;
    for (;;) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return false;
        std::vector<BYTE> r;
        if (d.Read(r, (int)(deadline - now)) <= 0) return false;
        if (!r.empty() && r[0] == 0x8A) {
            reply = r;
            return true;
        }
    }
}

// ROCCAT Kone Pro Air: its 2.4 GHz dongle (2C8E, vendor page FF00) and the mouse on its cable (2C92, FF13 on
// interface 1), 64-byte unnumbered frames. Request 90 0A; answer 90 0A 04 00 00 LL (level %), 90 0A 03 .. =
// asleep. Request from eruption (roccat_kone_pro_air.rs) and OpenMouse mouse-protocol
// (docs/roccat-kone-pro-air-testing.md, whose capture matched byte 5 with Swarm's battery log), Not confirmed on hardware.
void PollKoneProAir(PollContext& ctx) {
    struct Link { USHORT pid, page; int iface; bool cable; };
    for (const Link& l : { Link{ 0x2C8E, 0xFF00, -1, false }, Link{ 0x2C92, 0xFF13, 1, true } }) {
        if (ctx.IsClaimed(0x1E7D, l.pid)) continue;
        auto colls = ctx.Find(0x1E7D, l.pid, [&l](const HidColl& c) {
            return c.page() == l.page && (l.iface < 0 || c.iface == l.iface) && c.inLen() == 65 && c.outLen() == 65;
        });
        if (colls.empty()) continue;
        HidDev d;
        if (!d.Open(*colls[0])) continue;
        DeviceStatus s;
        s.key = L"roccat:kone-pro-air";
        s.name = L"ROCCAT Kone Pro Air";
        s.kind = DeviceKind::Mouse;
        s.via = l.cable ? L"USB cable" : L"2.4 GHz receiver";
        s.graceSec = 1800;
        s.connected = false;
        d.Flush();
        if (d.Write({ 0x00, 0x90, 0x0A })) {
            std::vector<BYTE> r;
            ULONGLONG end = GetTickCount64() + 600;
            for (;;) {
                int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
                if (left <= 0 || d.Read(r, left) < 0) break;
                if (r.size() >= 6 && r[0] == 0x90 && r[1] == 0x0A && r[2] == 0x04 && r[5] >= 1 && r[5] <= 100) {
                    s.percent = r[5];
                    s.connected = true;
                    s.charging = l.cable;
                    break;
                }
            }
        }
        if (!s.connected && l.cable) continue;
        // The mouse on its cable beside its dongle is one entry, shown as charging.
        bool merged = false;
        for (auto& o : ctx.out)
            if (o.key == s.key) {
                if (s.connected) o = s;
                merged = true;
            }
        if (merged) ctx.Claim(0x1E7D, l.pid);
        else ctx.Add(s, 0x1E7D, l.pid);
    }
}

// ROCCAT Kone XP Air: cable 1E7D:2CB2 (target 0) and dongle 1E7D:2CB6 (target 1), 30-byte feature
// report 06 on FF03:FF00 (interface 2). Protocol from konexp docs/PROTOCOL-XP-AIR.md, confirmed on
// hardware. The dongle answers 0c to every request until Swarm's link check ran; Swarm also writes
// 4e ("software active") afterwards, which this driver does not send because it is not a read.
bool XpAirRead(HidDev& d, BYTE target, BYTE cmd, BYTE op, std::vector<BYTE>& reply) {
    std::vector<BYTE> req(30, 0);
    req[0] = roccat_xp_air::kReportId;
    req[1] = target;
    req[2] = cmd;
    req[3] = op;
    req[4] = 0;  // no request payload
    d.Flush();
    if (!d.SetFeature(req)) return false;
    Sleep(90);
    return d.GetFeature(roccat_xp_air::kReportId, reply) && reply.size() >= 5 &&
           reply[0] == roccat_xp_air::kReportId;
}

// Link check, read-only half of Swarm's open sequence: target 0, command 0, op 04 then 05, each
// polled until the status leaves 00. Op 05 with status 08 and byte 13 = 01 means the mouse is linked.
bool XpAirLink(HidDev& d) {
    bool linked = false;
    for (BYTE op : { (BYTE)0x04, (BYTE)0x05 }) {
        std::vector<BYTE> reply;
        bool answered = false;
        for (int attempt = 0; attempt < 20; attempt++) {
            if (!XpAirRead(d, 0, 0x00, op, reply)) return false;
            if (reply[3] != 0) {
                answered = true;
                break;
            }
            Sleep(50);
        }
        if (!answered || reply[3] != roccat_xp_air::kStatusOk) return false;
        if (op == 0x05) linked = reply.size() > 13 && reply[13] == 0x01;
    }
    return linked;
}

void PollKoneXpAir(PollContext& ctx) {
    struct Link { USHORT pid; BYTE target; bool cable; };
    for (const Link& l : { Link{ 0x2CB2, 0, true }, Link{ 0x2CB6, 1, false } }) {
        if (ctx.IsClaimed(kVid, l.pid)) continue;
        auto colls = ctx.Find(kVid, l.pid, [](const HidColl& c) {
            return c.iface == 2 && c.page() == 0xFF03 && c.usage() == 0xFF00 && c.featLen() == 30;
        });
        if (colls.empty()) continue;
        HidDev d;
        if (!d.Open(*colls[0]) && !d.OpenFeatureOnly(*colls[0])) continue;
        if (!l.cable && !XpAirLink(d)) continue;  // unlinked dongle: every answer is status 0c
        std::vector<BYTE> reply;
        if (!XpAirRead(d, l.target, roccat_xp_air::kCmdBattery, roccat_xp_air::kOpRead, reply)) continue;
        int percent = -1;
        bool charging = false;
        if (!roccat_xp_air::ParseBatteryReply(reply, percent, charging)) continue;
        DeviceStatus s;
        s.key = L"roccat:kone-xp-air";
        s.name = L"ROCCAT Kone XP Air";
        s.kind = DeviceKind::Mouse;
        s.via = l.cable ? L"USB cable" : L"2.4 GHz receiver";
        s.percent = percent;
        s.charging = charging || l.cable;
        s.graceSec = 1800;
        // The mouse on its cable beside its dongle is one entry, shown as charging.
        bool merged = false;
        for (auto& o : ctx.out)
            if (o.key == s.key) {
                if (l.cable || !o.charging) o = s;
                merged = true;
            }
        if (merged) ctx.Claim(kVid, l.pid);
        else ctx.Add(s, kVid, l.pid);
    }
}

}  // namespace

void PollRoccat(PollContext& ctx) {
    PollKoneProAir(ctx);
    PollKoneXpAir(ctx);
    if (ctx.IsClaimed(kVid, kSynMaxAir)) return;
    auto colls = ctx.Find(kVid, kSynMaxAir, [](const HidColl& c) {
        return c.page() == 0xFF00 && c.usage() == 0x0001 && c.inLen() >= 64 && c.outLen() >= 64;
    });
    if (colls.empty()) return;
    DeviceStatus s;
    s.key = L"roccat:" + Hex4(kSynMaxAir);
    s.name = L"ROCCAT Syn Max Air";
    s.kind = DeviceKind::Headset;
    s.via = L"2.4 GHz receiver";
    s.graceSec = 60;
    HidDev d;
    std::vector<BYTE> reply;
    if (d.Open(*colls[0]) && Query(d, reply) && RoccatSynDecode(reply, s)) {
        ctx.Add(s, kVid, kSynMaxAir);
        return;
    }
    // Receiver present, headset switched off or asleep (or Swarm holding the collection): hidden until it answers.
    s.connected = false;
    ctx.Add(s, kVid, kSynMaxAir);
}
