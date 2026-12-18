#pragma once
// Glorious Model I 2 Wireless: the 2.4 GHz receiver (093A:821D) pushes an 8-byte input report 6
// on the vendor collection FF00:FF00 (interface 1):
//
//   report  06 FB <percent> <toggle> 00 00 00 00
//
// Source: tvollstaedt/glorious-i2-battery (protocol notes taken from Glorious CORE captures).
// The frame is push-only; the receiver accepts no battery query. Byte 3 is not a charging flag
// (Glorious CORE treats it as one and gets it wrong), and the cable (093A:821A) sends no frames
// at all, so a plugged-in mouse is detected by the cable's presence.
#include <cstdint>
#include <vector>

namespace glorious_model_i2 {

// Returns true and fills `percent` when the report is a battery frame.
inline bool ParseBatteryReport(const std::vector<uint8_t>& report, int& percent) {
    if (report.size() < 3) return false;
    if (report[0] != 0x06) return false;  // numbered input report
    if (report[1] != 0xFB) return false;  // battery frame
    if (report[2] > 100) return false;
    percent = report[2];
    return true;
}

}  // namespace glorious_model_i2
