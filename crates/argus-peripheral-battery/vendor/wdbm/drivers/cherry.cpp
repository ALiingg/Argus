// CHERRY MX 3.0S Wireless on its 2.4 GHz dongle (USB 046A:00EA, "MX 3.0S Dongle") or on the USB
// cable (046A:00E3, "MX 3.0S Wireless Keyboard"). Over Bluetooth Windows' own level is used instead.
// CHERRY MX-LP 2.1 Compact Wireless uses the same query on its 2.4 GHz dongle (046A:01B7)
// and USB cable (046A:01B2).
//
// Both expose a 64-byte vendor channel on usage page FF1C, usage 0092 (a second FF1C:0092
// collection with 9-byte reports is not used). The framing and the battery command come from the
// community tool B1Chat/BatteryWatch (MIT), which verified them on the CHERRY PIXIU 75 receiver
// (046A:01E4); the CHERRY MX 3.0S Wireless uses the same usage page, usage and report size.
//
//   frame:  [0] report ID 4, [1..2] checksum (LE) = sum(bytes[3..end]) & 0xFFFF, [3] type, [4..] payload
//   query:  type 0x1A, payload 03 00 00 55 (read-only status request)
//   reply:  [0] 4, [3] 0x1A, [8] battery percent, [9] non-zero while USB powered
//
// On a real MX-LP 2.1 receiver, an acknowledgement (type 0xAA) preceded the status reply (type 0x1A),
// which contained 0x21 in byte 8 (33%). The MX 3.0S receiver was also verified on hardware.
// The MX-LP 2.1 cable returned the same level and set byte 9 to 0x01 while USB powered.
// The MX 3.0S cable (00E3) uses the same channel layout and is assumed to answer the same query.
#include "drivers.h"

namespace {

constexpr USHORT kVid = 0x046A;  // CHERRY
constexpr USHORT kPage = 0xFF1C;
constexpr USHORT kUsage = 0x0092;
constexpr size_t kLen = 64;  // report length including the report ID
constexpr BYTE kReportId = 0x04;
constexpr BYTE kStatusType = 0x1A;

struct Model {
    const wchar_t* key;
    const wchar_t* name;
    USHORT receiverPid;
    USHORT cablePid;
};
constexpr Model kModels[] = {
    { L"cherry:mx30s", L"CHERRY MX 3.0S Wireless", 0x00EA, 0x00E3 },
    { L"cherry:mxlp21", L"CHERRY MX-LP 2.1 Compact Wireless", 0x01B7, 0x01B2 },
};

struct Transport {
    USHORT pid;
    const wchar_t* via;
};

// The one and only frame this driver ever sends.
std::vector<BYTE> BuildQuery() {
    std::vector<BYTE> f(kLen, 0);
    f[0] = kReportId;
    f[3] = kStatusType;
    f[4] = 0x03;
    f[7] = 0x55;
    unsigned sum = 0;
    for (size_t i = 3; i < f.size(); ++i) sum += f[i];
    f[1] = (BYTE)(sum & 0xFF);
    f[2] = (BYTE)((sum >> 8) & 0xFF);
    return f;
}

bool IsStatusReply(const std::vector<BYTE>& r) { return r.size() >= 10 && r[0] == kReportId && r[3] == kStatusType; }

}  // namespace

// Sends the status query on one collection. Returns false when nothing usable answered.
static bool Query(const HidColl& c, std::vector<BYTE>& reply) {
    HidDev d;
    if (!d.Open(c)) return false;
    d.Flush();
    const std::vector<BYTE> query = BuildQuery();

    // The dongle only answers while the keyboard is awake: two tries, well under a second in all.
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!d.Write(query, 300)) return false;
        const ULONGLONG end = GetTickCount64() + 400;
        for (;;) {
            const LONGLONG left = (LONGLONG)end - (LONGLONG)GetTickCount64();
            if (left <= 0) break;
            std::vector<BYTE> r;
            if (d.Read(r, (int)left) < 0) break;
            if (IsStatusReply(r)) {
                reply = std::move(r);
                return true;
            }
        }
    }
    return false;
}

static void PollCherryXtrfy(PollContext& ctx);  // Cherry XTRFY 1K Mouse Receiver, below

static void PollCherryKeyboard(PollContext& ctx, const Model& model) {
    // Prefer the cable when available and report at most one entry for this model.
    const Transport transports[] = {
        { model.cablePid, L"USB cable" },
        { model.receiverPid, L"2.4 GHz receiver" },
    };
    for (const Transport& transport : transports) {
        if (!transport.pid || ctx.IsClaimed(kVid, transport.pid)) continue;
        for (const HidColl* c : ctx.Find(kVid, transport.pid, [](const HidColl& c) {
                 return c.page() == kPage && c.usage() == kUsage && c.inLen() == kLen && c.outLen() == kLen;
             })) {
            std::vector<BYTE> reply;
            if (!Query(*c, reply)) continue;  // keyboard off or asleep: show nothing (last value is kept for a while)

            DeviceStatus s;
            s.key = model.key;
            s.name = model.name;
            s.kind = DeviceKind::Keyboard;
            s.via = transport.via;
            if (reply[8] <= 100) {
                s.percent = reply[8];
                s.charging = reply[9] != 0;  // USB powered, i.e. plugged in
            } else {
                s.asleep = true;  // answered without a usable level
            }
            s.graceSec = 1800;  // the dongle stops answering while the keyboard sleeps
            ctx.Add(s, kVid, transport.pid);
            return;
        }
    }
}

void PollCherry(PollContext& ctx) {
    for (const Model& model : kModels) PollCherryKeyboard(ctx, model);
    PollCherryXtrfy(ctx);
}

// ---------------------------------------------------------------------------
// Cherry XTRFY 1K Mouse Receiver (046A:0330) and the mouse paired to it.
//
// The receiver exposes a 17-byte vendor channel on usage page FF02, usage 0002 (in 17 / out 17).
// It speaks the shared CompX framing also used by the Corsair Sabre V2 Pro (1B1C:2B2A, corsair.cpp)
// and the Areson receivers (areson.cpp): 17-byte frames, report ID 08, checksum = 0x55 - sum of
// the first 16 bytes. Two read-only commands are sent, nothing else:
//   query:  [08][cmd][00 ...][checksum]
//     03 = link status -> [6] non-zero while the mouse is connected
//     04 = GetPower    -> [6] percent, [7] charging, [8..9] millivolts (big endian)
//   reply:  arrives on the same collection.
// Captured live from a Cherry XTRFY 1K Mouse Receiver with the mouse at 95% / 4084 mV:
//   08 04 00 00 00 02 5f 00 0f f4 00 00 00 00 00 00 e5
namespace {

constexpr USHORT kXtrfyPid = 0x0330;
constexpr size_t kXtrfyLen = 17;
constexpr BYTE kXtrfyReportId = 0x08;
constexpr BYTE kXtrfyLink = 0x03;
constexpr BYTE kXtrfyPower = 0x04;

std::vector<BYTE> XtrfyQuery(BYTE cmd) {
    std::vector<BYTE> f(kXtrfyLen, 0);
    f[0] = kXtrfyReportId;
    f[1] = cmd;
    unsigned sum = 0;
    for (size_t i = 0; i + 1 < f.size(); ++i) sum += f[i];
    f[kXtrfyLen - 1] = (BYTE)(0x55 - sum);
    return f;
}

bool XtrfyChecksumOk(const std::vector<BYTE>& r) {
    if (r.size() != kXtrfyLen) return false;
    unsigned sum = 0;
    for (size_t i = 0; i + 1 < r.size(); ++i) sum += r[i];
    return (BYTE)(0x55 - sum) == r[kXtrfyLen - 1];
}

// One command/reply exchange on the FF02:0002 collection. Fills `r` when a well-formed reply to
// exactly this command arrived.
bool XtrfyExchange(HidDev& d, BYTE cmd, std::vector<BYTE>& r) {
    d.Flush();
    if (!d.Write(XtrfyQuery(cmd), 300)) return false;
    const ULONGLONG end = GetTickCount64() + 500;
    for (;;) {
        const LONGLONG left = (LONGLONG)end - (LONGLONG)GetTickCount64();
        if (left <= 0) return false;
        std::vector<BYTE> frame;
        if (d.Read(frame, (int)left) < 0) return false;
        if (frame.size() == kXtrfyLen && frame[0] == kXtrfyReportId && frame[1] == cmd && XtrfyChecksumOk(frame)) {
            r = std::move(frame);
            return true;
        }
    }
}

}  // namespace

static void PollCherryXtrfy(PollContext& ctx) {
    if (ctx.IsClaimed(kVid, kXtrfyPid)) return;
    for (const HidColl* c : ctx.Find(kVid, kXtrfyPid, [](const HidColl& c) {
             return c.page() == 0xFF02 && c.usage() == 0x0002 && c.inLen() == kXtrfyLen && c.outLen() == kXtrfyLen;
         })) {
        HidDev d;
        if (!d.Open(*c)) return;
        DeviceStatus s;
        std::vector<BYTE> r;
        bool answered = false;
        // Check whether the mouse is switched on and linked before asking it for power.
        if (XtrfyExchange(d, kXtrfyLink, r)) {
            answered = true;
            s.connected = r[6] != 0;
        }
        if ((!answered || s.connected) && XtrfyExchange(d, kXtrfyPower, r)) {
            answered = true;
            s.connected = true;
            if (r[6] <= 100) s.percent = r[6];
            s.charging = r[7] != 0;
            s.millivolts = (r[8] << 8) | r[9];
        } else if (answered && s.connected) {
            s.asleep = true;  // linked, but no usable power reply
        }
        if (!answered) return;  // silent: mouse switched off or asleep; the last value is kept
        if (!s.connected) { ctx.Claim(kVid, kXtrfyPid); return; }
        s.key = L"cherry:xtrfy";
        s.name = L"Cherry XTRFY wireless mouse";
        s.kind = DeviceKind::Mouse;
        s.via = L"2.4 GHz receiver";
        s.graceSec = 1800;  // existing UI keeps the last reading, dimmed, while the mouse sleeps
        ctx.Add(s, kVid, kXtrfyPid);
        return;
    }
}
