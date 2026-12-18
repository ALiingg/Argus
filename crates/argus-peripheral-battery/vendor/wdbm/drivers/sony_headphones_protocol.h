#pragma once
// Sony Bluetooth headphones / earbuds ("MDR" protocol used by the Sony Headphones Connect app).
// Kept independent of Win32 so captured frames can be checked without the headphones.
//
// Frame:   3E [type][seq][len: 4 bytes big-endian][payload...][checksum] 3C
//   checksum = sum of type, seq, len and payload bytes, low 8 bits
//   inside the frame 3C / 3D / 3E are escaped as 3D followed by (byte & 0xEF)
// Types:   0x01 ACK (no payload, seq = 1 - acknowledged seq), 0x0C command / reply
// Read-only requests sent by the driver:
//   00 00         protocol info (the headphones answer 01 ...; some ignore requests until asked)
//   10 <type>     battery level, type 00 = headphones, 01 = left + right earbuds, 0A = case
// Replies:
//   11 00 <level> <charging>                                   single battery
//   11 01 <left> <left charging> <right> <right charging>      earbuds (0 = earbud not connected)
//   11 0A <level> <charging>                                   case
// Protocol v2 (WF-C510, WF-1000XM4/XM5, LinkBuds, WH-1000XM5 ...; the protocol info reply has an
// 8-byte payload instead of 4):
//   06 00         Table-1 supported functions -> 07 00 <n> (<funcType> <priority>) * n
//                 battery functions: 20/28 = single (00/08), 21/29 = dual (01/09), 22/2A = case (02/0A)
//   22 <type>     battery level -> 23 <type> ..., same layouts as above (types 08/09/0A append threshold bytes)
// Sources: Gadgetbridge (devices/sony/headphones: Message.java, MessageType.java,
// protocol/impl/v1/SonyProtocolImplV1.java, protocol/impl/v2/SonyProtocolImplV2.java, BatteryType.java)
// and MDR v2 Table-1 specification (sonymdr_open connect_common_power.md).
#include <cstddef>
#include <cstdint>
#include <vector>

namespace SonyMdr {

constexpr std::uint8_t kStart = 0x3E, kEnd = 0x3C, kEscape = 0x3D;
constexpr std::uint8_t kTypeAck = 0x01, kTypeCommand = 0x0C;
constexpr std::uint8_t kBatterySingle = 0x00, kBatteryDual = 0x01, kBatteryCase = 0x0A;
constexpr std::uint8_t kBatteryCasePlain = 0x02;  // v2 CRADLE_BATTERY (without threshold)
constexpr std::uint8_t kBatterySingleV2 = 0x08;   // v2 BATTERY_WITH_THRESHOLD
constexpr std::uint8_t kBatteryDualV2 = 0x09;     // v2 LR_BATTERY_WITH_THRESHOLD; 0x01 is LEFT_RIGHT_BATTERY
constexpr std::uint8_t kSupportFuncRequest = 0x06, kSupportFuncReply = 0x07;
constexpr std::uint8_t kBatteryRequestV1 = 0x10, kBatteryReplyV1 = 0x11;
constexpr std::uint8_t kBatteryRequestV2 = 0x22, kBatteryReplyV2 = 0x23;

struct Message {
    std::uint8_t type = 0;
    std::uint8_t seq = 0;
    std::vector<std::uint8_t> payload;
};

inline std::vector<std::uint8_t> Encode(std::uint8_t type, std::uint8_t seq, const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> raw = { type, seq };
    std::uint32_t n = (std::uint32_t)payload.size();
    raw.push_back((std::uint8_t)(n >> 24));
    raw.push_back((std::uint8_t)(n >> 16));
    raw.push_back((std::uint8_t)(n >> 8));
    raw.push_back((std::uint8_t)n);
    raw.insert(raw.end(), payload.begin(), payload.end());
    std::uint8_t sum = 0;
    for (std::uint8_t b : raw) sum = (std::uint8_t)(sum + b);
    raw.push_back(sum);
    std::vector<std::uint8_t> out = { kStart };
    for (std::uint8_t b : raw) {
        if (b == kStart || b == kEnd || b == kEscape) {
            out.push_back(kEscape);
            out.push_back((std::uint8_t)(b & 0xEF));
        } else {
            out.push_back(b);
        }
    }
    out.push_back(kEnd);
    return out;
}

// Takes the first complete, valid frame out of `buf` (dropping anything before it).
// Returns false when no complete frame is buffered yet.
inline bool TakeMessage(std::vector<std::uint8_t>& buf, Message& msg) {
    for (;;) {
        std::size_t start = 0;
        while (start < buf.size() && buf[start] != kStart) start++;
        if (start) buf.erase(buf.begin(), buf.begin() + start);
        if (buf.empty()) return false;
        std::size_t end = 1;
        while (end < buf.size() && buf[end] != kEnd && buf[end] != kStart) end++;
        if (end >= buf.size()) return false;           // frame not complete yet
        if (buf[end] == kStart) {                      // truncated frame: resync on the next start byte
            buf.erase(buf.begin(), buf.begin() + end);
            continue;
        }
        std::vector<std::uint8_t> raw;
        bool bad = false;
        for (std::size_t i = 1; i < end; i++) {
            if (buf[i] == kEscape) {
                if (++i >= end) { bad = true; break; }
                raw.push_back((std::uint8_t)(buf[i] | 0x10));
            } else {
                raw.push_back(buf[i]);
            }
        }
        buf.erase(buf.begin(), buf.begin() + end + 1);
        if (bad || raw.size() < 7) continue;
        std::uint32_t n = ((std::uint32_t)raw[2] << 24) | ((std::uint32_t)raw[3] << 16) | ((std::uint32_t)raw[4] << 8) | raw[5];
        if (n != raw.size() - 7) continue;
        std::uint8_t sum = 0;
        for (std::size_t i = 0; i + 1 < raw.size(); i++) sum = (std::uint8_t)(sum + raw[i]);
        if (sum != raw.back()) continue;
        msg.type = raw[0];
        msg.seq = raw[1];
        msg.payload.assign(raw.begin() + 6, raw.end() - 1);
        return true;
    }
}

struct Battery {
    int level = -1;      // headphones, or the lower earbud
    int left = -1, right = -1, caseLevel = -1;
    bool charging = false;
    bool leftCharging = false, rightCharging = false;
    bool dual = false;
};

struct BatteryCaps {
    bool known = false;  // true when RET_SUPPORT_FUNCTION listed a battery function
    bool hasSingle = false;
    std::uint8_t singleType = kBatterySingle;
    bool hasDual = false;
    std::uint8_t dualType = kBatteryDual;
    bool hasCase = false;
    std::uint8_t caseType = kBatteryCase;
};

// Parses v2 Table-1 RET_SUPPORT_FUNCTION: [0x07, 0x00, n, (funcType, priority) * n].
// Determines whether the device reports single headphones battery or dual (L/R) earbuds + case.
inline bool ParseSupportFunctions(const std::vector<std::uint8_t>& p, BatteryCaps& caps) {
    if (p.size() < 3 || p[0] != kSupportFuncReply || p[1] != 0x00) return false;
    const std::size_t n = p[2];
    if (p.size() < 3 + 2 * n) return false;
    caps = BatteryCaps{};
    for (std::size_t i = 0; i < n; i++) {
        switch (p[3 + 2 * i]) {
            case 0x20: caps.hasSingle = true; caps.singleType = kBatterySingle; break;
            case 0x28: caps.hasSingle = true; caps.singleType = kBatterySingleV2; break;
            case 0x21: caps.hasDual = true; caps.dualType = kBatteryDual; break;
            case 0x29: caps.hasDual = true; caps.dualType = kBatteryDualV2; break;
            case 0x22: caps.hasCase = true; caps.caseType = kBatteryCasePlain; break;
            case 0x2A: caps.hasCase = true; caps.caseType = kBatteryCase; break;
            default: break;
        }
    }
    caps.known = caps.hasSingle || caps.hasDual;
    return true;
}

inline int Level(std::uint8_t v) { return v <= 100 ? v : -1; }

// Applies a battery reply (payload starting with 0x11, or 0x23 / 0x25 in protocol v2) to `b`.
// Returns false for other payloads.
inline bool ParseBattery(const std::vector<std::uint8_t>& p, Battery& b) {
    if (p.size() < 4) return false;
    if (p[0] == kBatteryReplyV2 || p[0] == 0x25) {
        std::vector<std::uint8_t> q(p);
        q[0] = kBatteryReplyV1;
        if (q[1] == kBatterySingleV2) q[1] = kBatterySingle;
        else if (q[1] == kBatteryDualV2) q[1] = kBatteryDual;
        else if (q[1] == kBatteryCasePlain) q[1] = kBatteryCase;
        return ParseBattery(q, b);
    }
    if (p[0] != kBatteryReplyV1) return false;
    if (p[1] == kBatterySingle) {
        b.level = Level(p[2]);
        b.charging = p[3] == 1;
        return b.level >= 0;
    }
    if (p[1] == kBatteryDual && p.size() >= 6) {
        b.dual = true;
        b.left = p[2] >= 1 ? Level(p[2]) : -1;
        b.right = p[4] >= 1 ? Level(p[4]) : -1;
        b.leftCharging = p[3] == 1;
        b.rightCharging = p[5] == 1;
        b.charging = b.leftCharging || b.rightCharging;
        if (b.left >= 0 && b.right >= 0) b.level = b.left < b.right ? b.left : b.right;
        else b.level = b.left >= 0 ? b.left : b.right;
        return b.level >= 0;
    }
    if (p[1] == kBatteryCase) {
        b.caseLevel = p[2] >= 1 ? Level(p[2]) : -1;
        return true;
    }
    return false;
}

}  // namespace SonyMdr
