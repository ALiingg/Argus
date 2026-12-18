#include "xenta_protocol.h"

namespace xenta_protocol {

bool ParseBatteryReport(const Bytes& bytes, BatteryReport& out) {
    if (bytes.size() < 5 || bytes[0] != 0x03 || (bytes[2] != 0x40 && bytes[2] != 0x41)) return false;
    out.model = bytes[1];
    out.event = bytes[2];
    out.state = bytes[3];
    out.level = bytes[4];
    return true;
}

bool IsStatusCollection(std::uint16_t pid, std::uint16_t page, std::uint16_t usage, int inLen, int outLen) {
    if (page == 0x000A) return inLen >= 5;
    return pid == 0xFA65 && page == 0xFF00 && usage == 0x0001 && inLen == 5 && outLen == 0;
}

}  // namespace xenta_protocol