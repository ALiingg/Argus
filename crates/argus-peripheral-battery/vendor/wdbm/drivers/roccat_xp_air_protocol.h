#pragma once
// ROCCAT Kone XP Air: 30-byte feature report 06 on the vendor collection FF03:FF00 (interface 2).
//
//   request  06 <target> <cmd> 07 <len=0>
//   reply    06 <target> <cmd> <status> <len> <data...>   (data starts at byte 5)
//
// Battery: cmd 0x44, status 08, data byte 0 = ack, byte 1 = 0 on the cable / charging and 1 over
// the 2.4 GHz link, byte 2 = level in percent (the firmware rounds it to 10).
// Source: konexp docs/PROTOCOL-XP-AIR.md (confirmed on hardware, cable and dongle).
#include <cstdint>
#include <vector>

namespace roccat_xp_air {

constexpr uint8_t kReportId = 0x06;
constexpr uint8_t kCmdBattery = 0x44;
constexpr uint8_t kOpRead = 0x07;
constexpr uint8_t kStatusOk = 0x08;

// Returns true and fills the level when the reply is a valid 0x44 battery answer.
inline bool ParseBatteryReply(const std::vector<uint8_t>& reply, int& percent, bool& charging) {
    if (reply.size() < 8) return false;
    if (reply[0] != kReportId) return false;
    if (reply[2] != kCmdBattery) return false;
    if (reply[3] != kStatusOk) return false;  // 00 busy, anything else an error
    const uint8_t wired = reply[6];
    const uint8_t level = reply[7];
    if (wired > 1) return false;
    if (level > 100) return false;
    percent = level;
    charging = wired == 0;
    return true;
}

}  // namespace roccat_xp_air
