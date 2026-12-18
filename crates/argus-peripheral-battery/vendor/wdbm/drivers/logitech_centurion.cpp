// Logitech G PRO X 2 LIGHTSPEED (046D:0AF7), G522 LIGHTSPEED (046D:0B18), G325 LIGHTSPEED (046D:0B21)
// and ASTRO A20 X (046D:0B35) headsets over their 2.4 GHz receivers.
//
// Not HID++ on FF43: Logitech's "Centurion" transport on the vendor collection FFA0:0001, 64-byte
// output / input report 51 (G522, G325 and A20 X: prefix 50 23). Protocol as documented by HeadsetControl
// (GPL-3.0, lib/devices/logitech_gpro_x2_lightspeed.hpp, logitech_g522_lightspeed.hpp,
// logitech_astro_a20x.hpp and protocols/logitech_centurion_protocol.hpp), Solaar (its PRO X 2 device dump),
// HaloBattery (MIT, providers/logitech_centurion.py, confirmed on hardware in its issue #103).
//
//   frame   <prefix> LL 00 <payload>                 LL = payload length + 1
//   direct  payload <feature index> <function | 01> <params>; the reply echoes the index, data at 2
//   bridge  payload <bridge> 11 <size hi> <size lo> 00 <headset feature index> <function | 01> <params>
//           the receiver acknowledges (<bridge> 11), the headset answers
//           <bridge> 10 .. .. 00 <index> <function> <data>   (<index> FF = rejected)
//   event   <bridge> 00 00 00                        headset disconnected
//
// Root (index 0) function 0 with feature 0003 gives the receiver's bridge index; through the bridge,
// Root function 0 with 0104 gives the headset's battery feature index; its function 0 answers
// [level %] [..] [state], state 1 / 2 = charging, 3 = charged. On the G325 (046D:0B21), function 0
// reports coarse 10 % steps while function 1 returns [voltage hi][voltage lo][temp1 x2][temp2 x2]..
// in millivolts (verified on hardware: 0E 5A = 3674 mV -> 0E 59 = 3673 mV while discharging at 10 %).
// When discharging, interpolating that live millivolt reading gives 1 % resolution; while charging or
// full (where terminal voltage rises with charge current), function 0's percentage is kept. PRO X 2
// firmware without 0104 gets HeadsetControl's fixed request 51 08 00 03 1A 00 03 00 04 0A instead
// (never sent to the G522 / G325 / A20 X). Only these reads are sent; no setting is changed.
#include "drivers.h"

#include <map>

#include "ask.h"

namespace {

constexpr USHORT kVid = 0x046D;
constexpr int kWaitMs = 1500;

struct Model {
    USHORT pid;
    std::vector<BYTE> prefix;
    const wchar_t* name;
    bool legacy;       // the PRO X 2's fixed battery request as a fallback
    bool readVoltage;  // query 0x0104 fn 1 for live mV and 1 % discharging resolution (G325 fn 0 is 10 % stepped)
};

const Model kModels[] = {
    { 0x0AF7, { 0x51 }, L"Logitech G PRO X 2 LIGHTSPEED", true, false },
    { 0x0B18, { 0x50, 0x23 }, L"Logitech G522 LIGHTSPEED", false, false },
    { 0x0B21, { 0x50, 0x23 }, L"Logitech G325 LIGHTSPEED", false, true },
    { 0x0B35, { 0x50, 0x23 }, L"Logitech ASTRO A20 X", false, false },
};

// Voltage -> % for a single-cell Li-ion battery (same discharge table as logitech.cpp LiIonPercent).
int LiIonPercent(int mv) {
    static const int v[] = { 4186, 4067, 3989, 3922, 3859, 3811, 3778, 3751, 3717, 3671, 3646, 3579, 3500 };
    static const int p[] = { 100, 90, 80, 70, 60, 50, 40, 30, 20, 10, 5, 2, 0 };
    if (mv >= v[0]) return p[0];
    for (int i = 1; i < 13; ++i) {
        if (mv >= v[i]) {
            int span = v[i - 1] - v[i];
            return p[i] + ((p[i - 1] - p[i]) * (mv - v[i]) + span / 2) / (span ? span : 1);
        }
    }
    return p[12];
}

std::vector<BYTE> Frame(const std::vector<BYTE>& pre, const std::vector<BYTE>& payload) {
    std::vector<BYTE> f(64, 0);
    size_t h = pre.size();
    std::copy(pre.begin(), pre.end(), f.begin());
    f[h] = (BYTE)(payload.size() + 1);
    size_t n = std::min(payload.size(), 62 - h);
    std::copy(payload.begin(), payload.begin() + n, f.begin() + h + 2);
    return f;
}

// The payload of a received frame, or false.
bool Payload(const std::vector<BYTE>& pre, const std::vector<BYTE>& r, std::vector<BYTE>& p) {
    size_t h = pre.size();
    if (r.size() < h + 3 || !std::equal(pre.begin(), pre.end(), r.begin())) return false;
    size_t len = r[h];
    if (len <= 1 || len + h >= r.size()) return false;
    p.assign(r.begin() + h + 2, r.begin() + h + 1 + len);
    return true;
}

enum class Err { None, Offline, NotSupported, Failed };

Err AskDirect(HidDev& d, const std::vector<BYTE>& pre, BYTE index, std::vector<BYTE> params, std::vector<BYTE>& data) {
    std::vector<BYTE> p = { index, 0x01 };
    p.insert(p.end(), params.begin(), params.end());
    bool ok = AskHid(d, Frame(pre, p), kWaitMs, [&](const std::vector<BYTE>& r) {
        std::vector<BYTE> pl;
        if (!Payload(pre, r, pl) || pl.size() < 2 || pl[0] != index) return false;
        data.assign(pl.begin() + 2, pl.end());
        return true;
    });
    return ok ? Err::None : Err::Failed;
}

Err AskBridged(HidDev& d, const std::vector<BYTE>& pre, BYTE bridge, BYTE index, BYTE fn, std::vector<BYTE> params,
               std::vector<BYTE>& data) {
    size_t size = 3 + params.size();
    std::vector<BYTE> p = { bridge, 0x11, (BYTE)((size >> 8) & 0x0F), (BYTE)size, 0x00, index,
                            (BYTE)((fn << 4) | 0x01) };
    p.insert(p.end(), params.begin(), params.end());
    bool acked = false;
    Err result = Err::Failed;
    AskHid(d, Frame(pre, p), kWaitMs, [&](const std::vector<BYTE>& r) {
        std::vector<BYTE> pl;
        if (!Payload(pre, r, pl)) return false;
        if (pl.size() >= 4 && pl[0] == 0xFF && pl[1] == bridge && pl[2] == 0x11) { result = Err::Offline; return true; }
        if (pl.size() < 2 || pl[0] != bridge) return false;
        if (pl[1] == 0x00) {
            if (pl.size() >= 4 && pl[3] == 0x00) { result = Err::Offline; return true; }
            return false;
        }
        if ((pl[1] >> 4) != 0x1) return false;
        if ((pl[1] & 0x0F) == 0x01) { acked = true; return false; }
        if ((pl[1] & 0x0F) != 0x00 || pl.size() < 7 || pl[4] != 0x00) return false;
        if (pl[5] == index) {
            data.assign(pl.begin() + 7, pl.end());
            result = Err::None;
            return true;
        }
        if (pl[5] == 0xFF && pl[6] == index) { result = Err::Offline; return true; }
        return false;
    });
    // Acknowledged by the receiver but never answered by the headset: off or out of range.
    if (result == Err::Failed && acked) result = Err::Offline;
    return result;
}

Err AskLegacy(HidDev& d, int& level, bool& charging) {
    int skips = 0;
    Err result = Err::Failed;
    AskHid(d, { 0x51, 0x08, 0x00, 0x03, 0x1A, 0x00, 0x03, 0x00, 0x04, 0x0A }, kWaitMs, [&](const std::vector<BYTE>& r) {
        if (r.size() < 2 || r[0] != 0x51) return false;
        if (r[1] == 0x05 && r.size() >= 7 && r[6] == 0x00) { result = Err::Offline; return true; }
        if (r[1] == 0x03 || r[1] == 0x05) return ++skips >= 4;
        if (r[1] == 0x0B && r.size() >= 13 && r[8] == 0x04 && r[10] <= 100) {
            level = r[10];
            charging = r[12] == 0x02;
            result = Err::None;
            return true;
        }
        return false;
    });
    return result;
}

// Bridge and battery feature index per collection path, kept while they keep working (0 = look it up).
std::map<std::wstring, std::pair<BYTE, BYTE>> g_indexes;

Err Read(const HidColl& c, const Model& m, DeviceStatus& s) {
    HidDev d;
    if (!d.Open(c)) return Err::Failed;
    auto& idx = g_indexes[c.path];
    std::vector<BYTE> data;
    if (!idx.first) {
        if (AskDirect(d, m.prefix, 0x00, { 0x00, 0x03 }, data) != Err::None || data.empty() || !data[0]) return Err::Failed;
        idx.first = data[0];
    }
    if (!idx.second) {
        Err e = AskBridged(d, m.prefix, idx.first, 0x00, 0, { 0x01, 0x04 }, data);
        if (e == Err::None) e = (!data.empty() && data[0]) ? Err::None : Err::NotSupported;
        if (e == Err::NotSupported && m.legacy) {
            int level = -1;
            bool charging = false;
            e = AskLegacy(d, level, charging);
            if (e == Err::None) { s.percent = level; s.charging = charging; }
            return e;
        }
        if (e != Err::None) return e;
        idx.second = data[0];
    }
    Err e = AskBridged(d, m.prefix, idx.first, idx.second, 0, {}, data);
    if (e != Err::None) {
        idx.second = 0;  // look the feature up again next time
        return e;
    }
    if (data.empty() || data[0] > 100) return Err::Failed;
    BYTE state = data.size() > 2 ? data[2] : 0;
    s.percent = data[0];
    s.charging = state == 1 || state == 2;
    s.full = state == 3;
    if (m.readVoltage) {
        std::vector<BYTE> vdata;
        if (AskBridged(d, m.prefix, idx.first, idx.second, 1, {}, vdata) == Err::None && vdata.size() >= 2) {
            int mv = (vdata[0] << 8) | vdata[1];
            if (mv >= 2500 && mv <= 4500) {
                s.millivolts = mv;
                if (!s.charging && !s.full) s.percent = LiIonPercent(mv);
            }
        }
    }
    return Err::None;
}

}  // namespace

void PollLogitechCenturion(PollContext& ctx) {
    for (const Model& m : kModels) {
        if (ctx.IsClaimed(kVid, m.pid)) continue;
        auto colls = ctx.Find(kVid, m.pid, [](const HidColl& c) {
            return c.page() == 0xFFA0 && c.usage() == 0x0001 && c.inLen() >= 64 && c.outLen() >= 64;
        });
        if (colls.empty()) continue;
        DeviceStatus s;
        s.key = L"logi-centurion:" + Hex4(m.pid);
        s.name = m.name;
        s.kind = DeviceKind::Headset;
        s.via = L"2.4 GHz receiver";
        s.graceSec = 60;
        bool read = false;
        for (const HidColl* c : colls)
            if (Read(*c, m, s) == Err::None) { read = true; break; }
        if (!read) { s.connected = false; s.percent = -1; }
        ctx.Add(s, kVid, m.pid);
    }
}

// Logitech G321 LIGHTSPEED headset (046D:0B39) over its 2.4 GHz receiver. The receiver has no HID++
// collections; the battery is asked on the vendor collection FF00:0212 of interface 3 (numbered reports,
// 67-byte feature / 61-byte input), which relays the request to the headset:
//   request  feature report 24 2B 00 ..
//   reply    input report   27 2B 00 0B <peer address x6> <version x4> <percent 0..100>
// No reply: headset off or out of range. The reply has no charging flag. Protocol from G321 Studio
// (MIT, github.com/gleyssonsc/g321-studio, LightspeedConnection.cs); tested on hardware
// (on battery, charging, off).
void PollLogitechG321(PollContext& ctx) {
    constexpr USHORT kPid = 0x0B39;
    if (ctx.IsClaimed(kVid, kPid)) return;
    auto colls = ctx.Find(kVid, kPid, [](const HidColl& c) {
        return c.iface == 3 && c.page() == 0xFF00 && c.usage() == 0x0212 && c.featLen() >= 3 && c.inLen() > 14;
    });
    if (colls.empty()) return;
    DeviceStatus s;
    s.key = L"logi-g321:" + Hex4(kPid);
    s.name = L"Logitech G321 LIGHTSPEED";
    s.kind = DeviceKind::Headset;
    s.via = L"2.4 GHz receiver";
    s.graceSec = 60;
    s.connected = false;
    for (const HidColl* c : colls) {
        HidDev d;
        if (!d.Open(*c)) continue;
        d.Flush();
        if (!d.SetFeature({ 0x24, 0x2B, 0x00 })) continue;
        std::vector<BYTE> r;
        ULONGLONG end = GetTickCount64() + 800;
        for (;;) {
            int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
            if (left <= 0 || d.Read(r, left) < 0) break;
            if (r.size() > 14 && r[0] == 0x27 && r[1] == 0x2B && r[2] == 0x00 && r[3] == 0x0B && r[14] <= 100) {
                s.percent = r[14];
                s.connected = true;
                break;
            }
        }
        if (s.connected) break;
    }
    ctx.Add(s, kVid, kPid);
}
