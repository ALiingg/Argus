// Sony PlayStation wireless headsets whose 2.4 GHz dongle pushes the same 8-byte B0 status report on the
// vendor collection FF01:0020: PULSE 3D (CFI-ZWH1) on 054C:0D5E, Gold wireless headset (CUHYA-0080) on
// 12BA:0035 and Platinum wireless headset on 12BA:0050.
//
// Protocol from HeadsetControl (lib/devices/sony_pulse_3d.hpp) for the PULSE 3D and from
// hid-playstation-headset (counter185, GPL-2.0, README) for the Gold / Platinum receivers (the Gold's collection
// and reports were checked on a CUHYA-0080). The dongle never answers a query; it pushes B0 only
// when something changes (power, a button, volume, the charger, a battery step about hourly):
//
//   B0 VV CC LL FF .. 11 00   LL = 0..100, or 0x80 while charging; FF bit 0x08 = headset connected
//
// Windows drops input reports that arrive while no handle is open, so one small thread per dongle keeps
// the collection open read-only and records each status; polls only read what it recorded. The thread
// ends when the dongle is gone or no poll has seen it for two minutes. Nothing is ever sent; at start the
// current input report B0 is asked for once over the control pipe (a read).
#include "drivers.h"

#include <memory>
#include <mutex>
#include <thread>

namespace {

struct Model {
    USHORT vid, pid;
    const wchar_t* key;
    const wchar_t* name;
};

const Model kModels[] = {
    { 0x054C, 0x0D5E, L"sony:pulse3d", L"Sony PULSE 3D" },
    { 0x12BA, 0x0035, L"sony:gold-wireless", L"Sony Gold Wireless" },
    { 0x12BA, 0x0050, L"sony:platinum-wireless", L"Sony Platinum Wireless" },
};
constexpr size_t kCount = sizeof(kModels) / sizeof(kModels[0]);

struct Slot {
    bool haveStatus = false;
    int level = -1;
    bool charging = false, connected = true;
    std::wstring path;  // collection the listener holds; empty: none
    unsigned generation = 0;
    ULONGLONG seen = 0;
};

std::mutex g_mutex;
Slot g_slots[kCount];

void Remember(size_t i, const std::vector<BYTE>& r) {
    if (r.size() < 8 || r[0] != 0xB0) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    Slot& s = g_slots[i];
    s.haveStatus = true;
    s.connected = (r[4] & 0x08) != 0;
    s.charging = r[3] == 0x80;
    if (r[3] <= 100) s.level = r[3];  // a charging report carries no level: keep the last one
}

bool Wanted(size_t i, unsigned generation) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const Slot& s = g_slots[i];
    return s.generation == generation && !s.path.empty() && GetTickCount64() - s.seen < 120000;
}

void Listen(size_t i, unsigned generation, HidColl c) {
    {
        HidDev d;
        if (d.OpenReadOnly(c)) {
            std::vector<BYTE> r;
            if (d.GetInputReport(0xB0, r)) Remember(i, r);
            int fails = 0;
            while (fails < 10 && Wanted(i, generation)) {
                ULONGLONG started = GetTickCount64();
                if (d.Read(r, 2000) >= 0) {
                    fails = 0;
                    Remember(i, r);
                } else if (GetTickCount64() - started < 1000) {  // failed at once: the handle is dead
                    fails++;
                    Sleep(500);
                } else {
                    fails = 0;
                }
            }
        }
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_slots[i].generation == generation) g_slots[i].path.clear();
}

void EnsureListener(size_t i, const HidColl& c) {
    unsigned generation;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Slot& s = g_slots[i];
        s.seen = GetTickCount64();
        if (s.path == c.path) return;
        generation = ++s.generation;
        s.path = c.path;
    }
    try {
        std::thread(Listen, i, generation, c).detach();
    } catch (...) {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_slots[i].generation == generation) g_slots[i].path.clear();
    }
}

void StopListener(size_t i, bool forget) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_slots[i].path.clear();
    if (forget) g_slots[i] = Slot{ false, -1, false, true, L"", g_slots[i].generation, 0 };
}

}  // namespace

void PollSonyPulse3d(PollContext& ctx) {
    for (size_t i = 0; i < kCount; i++) {
        const Model& m = kModels[i];
        if (ctx.IsClaimed(m.vid, m.pid)) {
            StopListener(i, false);
            continue;
        }
        auto colls = ctx.Find(m.vid, m.pid, [](const HidColl& c) { return c.page() == 0xFF01 && c.usage() == 0x0020 && c.inLen() >= 8; });
        if (colls.empty()) {
            StopListener(i, true);
            continue;
        }
        EnsureListener(i, *colls[0]);
        DeviceStatus s;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            s.connected = g_slots[i].connected;
            s.percent = g_slots[i].level;
            s.charging = g_slots[i].charging;
        }
        s.key = m.key;
        s.name = m.name;
        s.kind = DeviceKind::Headset;
        s.via = L"Wireless adapter";
        s.graceSec = 3600;  // the headset only sends a battery step about once an hour
        s.vid = 0x054C;     // the PlayStation colour, also for the licensed 12BA dongles
        ctx.Add(s, m.vid, m.pid);
    }
}
