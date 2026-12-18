// AKG N9 Hybrid on its USB-C dongle (0ECB:20D9, Harman vendor id).
// The dongle is an Airoha part and speaks Airoha's RACE protocol on the vendor collection FF13:0001
// (interface 3), wrapped the same way as the Audeze Maxwell (see audeze.cpp):
//   request:  62-byte output report 06: [06][07][80][05 5A 03 00 D6 0C 00]
//             = RACE command (05 5A), length 3, id 0x0CD6 (battery), agent 00; byte 1 = the 7 RACE bytes
//   answer:   62-byte input report 07, fetched with GetInputReport: [07][valid length][80] followed by
//             RACE bytes; the rest of the report is left over from earlier answers. A RACE frame can be split
//             over several reports. The dongle acknowledges with 05 5B .. D6 0C, then replies
//             [05 5D 05 00 D6 0C][status 00][agent][percent].
//             With the headset off there is no battery reply (only notifications 2C80 / 2CB1).
// Checked on an AKG N9 Hybrid playing music on the dongle: 05 5D 05 00 D6 0C 00 00 32 = 50 %, the level the
// AKG Headphones app showed at the same time. The dongle also keeps sending other RACE notifications (ids
// 0901, 2C80, 2C82, 2CB1) that are not needed here.
// From a user who debugged it on real hardware:
//   * queued unsolicited reports 07 are drained (until byte 1 is 0) before the query, so they are not
//     taken for the answer;
//   * the valid bytes of each report are put back together, and the 5D reply only counts after its 5B ack;
//   * one retry, and a grace period so the reading survives multipoint / Bluetooth source switches;
//   * a frame whose length bytes do not match (e.g. 06 08 80 ...) locks the dongle until it is replugged,
//     so the request is built from its RACE bytes and checked before it is sent.
// Only this single read-only query is sent. No charging flag is known.
#include "drivers.h"

#include <algorithm>

namespace {

constexpr USHORT kVid = 0x0ECB, kN9HybridDongle = 0x20D9;
constexpr USHORT kBatteryId = 0x0CD6;
constexpr int kReportLen = 62;

// Report 06 carrying one RACE frame: [06][RACE byte count][80][05 5A <len LE16> <payload>].
std::vector<BYTE> BuildRequest() {
    const BYTE payload[] = { (BYTE)kBatteryId, (BYTE)(kBatteryId >> 8), 0x00 };  // id, agent
    std::vector<BYTE> race = { 0x05, 0x5A, (BYTE)sizeof(payload), 0x00 };
    race.insert(race.end(), std::begin(payload), std::end(payload));
    std::vector<BYTE> req(kReportLen, 0);
    req[0] = 0x06;
    req[1] = (BYTE)race.size();
    req[2] = 0x80;
    std::copy(race.begin(), race.end(), req.begin() + 3);
    return req;
}

// True only for a report 06 whose wrapper count and RACE length agree with each other and the report size.
bool WellFormed(const std::vector<BYTE>& req) {
    if (req.size() != (size_t)kReportLen || req[0] != 0x06 || req[2] != 0x80) return false;
    size_t n = req[1];
    if (n < 4 || 3 + n > req.size() || req[3] != 0x05) return false;
    size_t raceLen = req[5] | (req[6] << 8);
    return raceLen + 4 == n;
}

// RACE frames put back together from the valid bytes of successive reports 07.
struct Stream {
    std::vector<BYTE> bytes;
    bool acked = false;
    int level = -1;

    void Add(const std::vector<BYTE>& r) {
        if (r.size() < 4 || r[0] != 0x07 || r[1] == 0) return;
        size_t end = (std::min)(r.size(), (size_t)3 + r[1]);
        bytes.insert(bytes.end(), r.begin() + 3, r.begin() + end);
        Parse();
    }

    void Parse() {
        for (;;) {
            if (bytes.empty()) return;
            if (bytes[0] != 0x05) { bytes.erase(bytes.begin()); continue; }  // resync on the next frame start
            if (bytes.size() < 4) return;
            size_t len = bytes[2] | (bytes[3] << 8);
            if (len > 256) { bytes.erase(bytes.begin()); continue; }  // not a frame header
            if (bytes.size() < 4 + len) return;                     // rest of the frame still to come
            BYTE type = bytes[1];
            USHORT id = len >= 2 ? (USHORT)(bytes[4] | (bytes[5] << 8)) : 0;
            if (id == kBatteryId && type == 0x5B) acked = true;
            if (id == kBatteryId && type == 0x5D && acked && len >= 5 && bytes[6] == 0x00 && bytes[8] <= 100)
                level = bytes[8];
            bytes.erase(bytes.begin(), bytes.begin() + 4 + len);
        }
    }
};

// Empties the queue of unsolicited reports 07 (valid length 0 = nothing left). Bounded.
void Drain(HidDev& d) {
    for (int i = 0; i < 32; i++) {
        std::vector<BYTE> r;
        if (!d.GetInputReport(0x07, r) || r.size() < 2 || r[1] == 0) return;
    }
}

int Exchange(HidDev& d, const std::vector<BYTE>& req) {
    Drain(d);
    if (!d.Write(req)) return -1;
    Stream s;
    ULONGLONG end = GetTickCount64() + 600;  // the reply shows up within ~100 ms while the headset is on
    while (GetTickCount64() < end) {
        Sleep(15);
        std::vector<BYTE> r;
        if (!d.GetInputReport(0x07, r)) continue;
        s.Add(r);
        if (s.level >= 0) return s.level;
    }
    return -1;
}

int ReadLevel(const HidColl& c) {
    const std::vector<BYTE> req = BuildRequest();
    if (!WellFormed(req) || c.outLen() != req.size()) return -1;  // never send a frame the dongle could choke on
    HidDev d;
    if (!d.Open(c)) return -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        int level = Exchange(d, req);
        if (level >= 0) return level;
    }
    return -1;
}

}  // namespace

void PollAkg(PollContext& ctx) {
    if (ctx.IsClaimed(kVid, kN9HybridDongle)) return;
    for (const HidColl* c : ctx.Find(kVid, kN9HybridDongle, [](const HidColl& c) {
             return c.iface == 3 && c.page() == 0xFF13 && c.usage() == 0x0001 && c.inLen() == 62 && c.outLen() == 62;
         })) {
        int level = ReadLevel(*c);
        if (level < 0) continue;
        DeviceStatus s;
        s.key = L"akg:" + Hex4(kN9HybridDongle);
        s.name = L"AKG N9 Hybrid";
        s.kind = DeviceKind::Headset;
        s.via = L"USB dongle";
        s.percent = level;
        s.graceSec = 600;  // multipoint / Bluetooth source switches leave the dongle without answers for a while
        ctx.Add(s, kVid, kN9HybridDongle);
        break;
    }
}
