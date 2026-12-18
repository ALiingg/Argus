#pragma once
// Per-device choices made in a device's menu: its own icon, icon colour, glow, red-warning level, "battery only",
// the connection it is joined to, and when it was last seen (for forgetting devices gone for 7 days).
// Stored in one REG_MULTI_SZ, "DevicePrefs" under HKCU\Software\WirelessBattery: one entry per device,
// "<device key>\t<field>=<value>\t<field>=<value>...". Unknown fields are kept as they are.
#include <map>
#include <string>
#include <vector>

namespace device_prefs {

struct Prefs {
    std::wstring icon;        // custom icon file (ICO, PNG, BMP, GIF, JPEG); empty = the built-in glyph
    int color = -1;           // icon colour 0xRRGGBB; -1 = automatic (taskbar text, or the brand's with brand colours)
    bool glow = false;        // soft glow around the icon in its colour
    int warn = 0;             // red at or below this level (5..50); 0 = the default 15%
    bool batteryOnly = false; // no history, statistics or forecast: only the level is shown
    std::wstring joinTo;      // this connection is shown under that device key (two connections of one device)
    long long lastSeen = 0;   // Unix time the device was last listed (0 = unknown)
    std::map<std::wstring, std::wstring> extra;  // fields of newer versions, kept when saving

    bool Empty() const {
        return icon.empty() && color < 0 && !glow && warn == 0 && !batteryOnly && joinTo.empty() && lastSeen == 0 && extra.empty();
    }
};

// Encoding (pure, for tests): entries as they appear in the registry value.
std::vector<std::wstring> Encode(const std::map<std::wstring, Prefs>& all);
std::map<std::wstring, Prefs> Decode(const std::vector<std::wstring>& entries);

void Load();
void Save();
// The device's prefs (created empty when missing).
Prefs& Get(const std::wstring& key);
const Prefs* Find(const std::wstring& key);
// Removes everything stored for the device.
void Forget(const std::wstring& key);
const std::map<std::wstring, Prefs>& All();

// Red-warning level of a device (its own, else 15).
int WarnLevel(const std::wstring& key);
inline bool BatteryOnly(const std::wstring& key) {
    const Prefs* p = Find(key);
    return p && p->batteryOnly;
}

enum class G435Monitoring { Unset, Quiet, Continuous };
bool IsG435AcbDevice(const std::wstring& key);
// The polling thread reads only the atomic monitoring choice.
G435Monitoring GetG435Monitoring();
bool G435ReadDuringAudio();
void SetG435ReadDuringAudio(bool enabled);


}  // namespace device_prefs
