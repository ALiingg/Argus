#pragma once
// Read-only Huawei FreeBuds 6 MDN/SPP battery frames. Portable C++17.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cwctype>
#include <string>

namespace huawei_freebuds {
struct Battery {
    std::array<int, 3> level{{-1, -1, -1}};
    std::array<bool, 3> charging{{false, false, false}};
};
inline bool Matches(std::wstring name) {
    for (auto& ch : name) ch = static_cast<wchar_t>(std::towlower(ch));
    return name == L"huawei freebuds 6" || name == L"freebuds 6";
}
inline std::uint16_t Crc(const std::uint8_t* p, std::size_t n) {
    std::uint16_t crc = 0;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= static_cast<std::uint16_t>(p[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = static_cast<std::uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}
inline std::array<std::uint8_t, 14> Query() {
    std::array<std::uint8_t, 14> q{{0x5a,0,9,0,1,8,1,0,2,0,3,0,0,0}};
    auto crc = Crc(q.data(), q.size() - 2);
    q[12] = static_cast<std::uint8_t>(crc >> 8);
    q[13] = static_cast<std::uint8_t>(crc);
    return q;
}
inline bool ParseFrame(const std::uint8_t* p, std::size_t n, Battery& out) {
    if (n < 8 || p[0] != 0x5a || p[3] != 0 || p[4] != 1 || (p[5] != 8 && p[5] != 0x27)) return false;
    if (static_cast<std::size_t>((p[1] << 8) | p[2]) + 5 != n) return false;
    if (Crc(p, n - 2) != ((p[n - 2] << 8) | p[n - 1])) return false;
    Battery b;
    bool split = false;
    for (std::size_t i = 6; i < n - 2;) {
        if (n - 2 - i < 2) return false;
        unsigned type = p[i++], len = p[i++];
        if (len > n - 2 - i) return false;
        if (type == 2 && len == 3) {
            split = true;
            for (std::size_t j = 0; j < 3; ++j)
                b.level[j] = p[i+j] >= 1 && p[i+j] <= 100 ? p[i+j] : -1;
        }
        if (type == 3 && len == 3)
            for (std::size_t j = 0; j < 3; ++j) b.charging[j] = p[i+j] == 1;
        i += len;
    }
    if (!split || (b.level[0] < 0 && b.level[1] < 0 && b.level[2] < 0)) return false;
    out = b;
    return true;
}
inline bool FindBattery(const std::uint8_t* p, std::size_t n, Battery& out) {
    for (std::size_t i = 0; i + 8 <= n; ++i) {
        if (p[i] != 0x5a) continue;
        std::size_t size = static_cast<std::size_t>((p[i+1] << 8) | p[i+2]) + 5;
        if (size < 8 || size > 4096 || size > n - i) continue;
        if (ParseFrame(p + i, size, out)) return true;
    }
    return false;
}
} // namespace huawei_freebuds
