#pragma once
// Which Xbox-protocol pads report a real battery percentage, and how XInput's coarse levels are shown.
// Pure logic, no Windows calls, so it can be tested without a controller.
#include <cstdint>
#include <string>

namespace coarse_level {

// Xbox 360 (XUSB) pads only know four battery levels. Many third-party pads in XInput mode (Flydigi Dune
// Fox / Direwolf 3, 8BitDo, GameSir) present themselves as a wired Xbox 360 pad, 045E:028E, or come
// through the Xbox 360 wireless receiver (045E:0719, 02A1). For these, Windows.Gaming.Input's battery
// report holds no measurement (a Flydigi showed a constant 100%), so they are left to the XInput
// fallback, which shows the level as text.
inline bool IsXusbPad(std::uint16_t vid, std::uint16_t pid) {
    return vid == 0x045E && (pid == 0x028E || pid == 0x0719 || pid == 0x02A1);
}

// Vendors whose controllers report a real battery through Windows.Gaming.Input: Microsoft's own
// Xbox One / Series pads, GameSir in Xbox (GIP) mode (e.g. G7 Pro on its receiver, 3537:105E), and
// 8BitDo's Xbox-licensed Ultimate 3 Controller for Xbox (2DC8:2072, whose receiver has no HID interface).
inline bool WgiHasRealBattery(std::uint16_t vid, std::uint16_t pid) {
    if (vid == 0x2DC8) return pid == 0x2072;
    return (vid == 0x045E || vid == 0x3537) && !IsXusbPad(vid, pid);
}

struct Coarse {
    int percent;  // only fills the battery bar and low-battery checks; never shown as a number
    const wchar_t* text;
};

// XInput BATTERY_LEVEL_EMPTY / LOW / MEDIUM / FULL (0..3).
inline Coarse FromXInput(std::uint8_t level) {
    switch (level) {
    case 0: return { 5, L"Empty" };
    case 1: return { 25, L"Low" };
    case 2: return { 60, L"Medium" };
    default: return { 100, L"Full" };
    }
}

// What a tray icon shows for a reading: the level's first letter when the device only gives a coarse
// level ("Full" -> "F"), so 100 / 60 / 25 never appear as if they were measured. Readings whose text
// carries a number (an estimate such as "~45%") keep the number. Empty for a normal percentage.
inline std::wstring IconLabel(const std::wstring& levelText) {
    if (levelText.empty()) return {};
    for (wchar_t ch : levelText)
        if (ch >= L'0' && ch <= L'9') return {};
    return levelText.substr(0, 1);
}

}  // namespace coarse_level
