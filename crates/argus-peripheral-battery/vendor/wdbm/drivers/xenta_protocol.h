#pragma once

#include <cstdint>
#include <vector>

namespace xenta_protocol {

using Bytes = std::vector<std::uint8_t>;

struct BatteryReport {
    std::uint8_t model = 0;
    std::uint8_t event = 0;
    std::uint8_t state = 0;
    std::uint8_t level = 0;
};

bool ParseBatteryReport(const Bytes& bytes, BatteryReport& out);

// True for the collection that broadcasts the status frames: usage page 000A on most receivers, FF00:0001
// (5-byte input, no output report) on the "2.4G 8K HS Receiver" variant of FA65.
bool IsStatusCollection(std::uint16_t pid, std::uint16_t page, std::uint16_t usage, int inLen, int outLen);

}  // namespace xenta_protocol