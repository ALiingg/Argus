#pragma once
// Opt-in headset settings through the bundled HeadsetControl (menu "Headset controls (HeadsetControl)", off by
// default). The one exception to BatteryHub's read-only rule: a setting is only ever sent when the user picks
// it in a headset's "Headset settings" submenu, never on a poll, at startup or on a timer.
//
// Pure logic (no Windows calls, unit-tested in tests/headset_settings_test.cpp): which settings a headset
// offers according to HeadsetControl's capability list, the menu slot of each choice, and the fixed argument
// list for headsetcontrol.exe built from a slot. Arguments only ever come from these tables, never from text
// the user typed.
#include <cstdio>
#include <string>
#include <vector>

namespace headset_settings {

// Capability bits, from the "capabilities" array of `headsetcontrol -o json`.
enum Cap : unsigned {
    kCapLights = 1u << 0,        // CAP_LIGHTS            -l 0|1
    kCapSidetone = 1u << 1,      // CAP_SIDETONE          -s 0..128
    kCapInactiveTime = 1u << 2,  // CAP_INACTIVE_TIME     -i 0..90 (minutes, 0 = never)
    kCapVoicePrompts = 1u << 3,  // CAP_VOICE_PROMPTS     -v 0|1
    kCapEqPreset = 1u << 4,      // CAP_EQUALIZER_PRESET  -p N
};

inline unsigned CapFromName(const std::string& name) {
    if (name == "CAP_LIGHTS") return kCapLights;
    if (name == "CAP_SIDETONE") return kCapSidetone;
    if (name == "CAP_INACTIVE_TIME") return kCapInactiveTime;
    if (name == "CAP_VOICE_PROMPTS") return kCapVoicePrompts;
    if (name == "CAP_EQUALIZER_PRESET") return kCapEqPreset;
    return 0;
}

enum class Setting { Lights, Sidetone, InactiveTime, VoicePrompts, EqPreset };

struct SettingInfo {
    Setting setting;
    unsigned cap;
    const wchar_t* flag;  // headsetcontrol.exe option
    const wchar_t* pref;  // device_prefs field holding the last value set (not a reading, see Remember below)
    int firstSlot;
    std::vector<int> values;  // fixed choices; empty for EqPreset (0 .. preset count - 1)
};

// Sidetone 0-128 as HeadsetControl documents it (it scales to each headset's own range). Inactive time is
// limited to 0-90 minutes by HeadsetControl.
constexpr int kMaxEqPresets = 16;
constexpr int kSlotCount = 32;  // menu slots per headset

inline const std::vector<SettingInfo>& Settings() {
    static const std::vector<SettingInfo> all = {
        { Setting::Lights, kCapLights, L"-l", L"hsc_lights", 0, { 0, 1 } },
        { Setting::Sidetone, kCapSidetone, L"-s", L"hsc_sidetone", 2, { 0, 32, 64, 128 } },
        { Setting::InactiveTime, kCapInactiveTime, L"-i", L"hsc_inactive", 6, { 0, 10, 30, 60, 90 } },
        { Setting::VoicePrompts, kCapVoicePrompts, L"-v", L"hsc_voice", 11, { 0, 1 } },
        { Setting::EqPreset, kCapEqPreset, L"-p", L"hsc_eqpreset", 16, {} },
    };
    return all;
}

inline const SettingInfo* Find(Setting s) {
    for (const auto& i : Settings())
        if (i.setting == s) return &i;
    return nullptr;
}

// Number of choices a setting has on this headset (0 when it is not offered).
inline int ChoiceCount(const SettingInfo& i, unsigned caps, int eqPresets) {
    if (!(caps & i.cap)) return 0;
    if (i.setting == Setting::EqPreset) return eqPresets < 0 ? 0 : eqPresets > kMaxEqPresets ? kMaxEqPresets : eqPresets;
    return (int)i.values.size();
}

inline int ChoiceValue(const SettingInfo& i, int index) {
    return i.setting == Setting::EqPreset ? index : i.values[index];
}

// Menu slot (0 .. kSlotCount-1) -> setting and value, only if this headset offers it. Rejects everything else.
inline bool DecodeSlot(int slot, unsigned caps, int eqPresets, Setting& setting, int& value) {
    for (const auto& i : Settings()) {
        int n = ChoiceCount(i, caps, eqPresets);
        if (slot >= i.firstSlot && slot < i.firstSlot + n) {
            setting = i.setting;
            value = ChoiceValue(i, slot - i.firstSlot);
            return true;
        }
    }
    return false;
}

// Whether `value` is one of the menu's choices for that setting on this headset.
inline bool ValidChoice(Setting setting, int value, unsigned caps, int eqPresets) {
    const SettingInfo* i = Find(setting);
    if (!i) return false;
    int n = ChoiceCount(*i, caps, eqPresets);
    for (int k = 0; k < n; k++)
        if (ChoiceValue(*i, k) == value) return true;
    return false;
}

// The arguments for headsetcontrol.exe, e.g. {"-d", "1038:12ad", "-l", "0"}. The device is always named, so
// a second headset is never changed by mistake. False (and argv untouched) for an unknown device, a setting
// the headset does not have, or a value that is not one of the menu's choices.
inline bool BuildArgs(unsigned caps, int eqPresets, unsigned short vid, unsigned short pid, Setting setting, int value,
                      std::vector<std::wstring>& argv) {
    if (vid == 0 || pid == 0) return false;
    if (!ValidChoice(setting, value, caps, eqPresets)) return false;
    wchar_t dev[16];
    swprintf(dev, 16, L"%04x:%04x", vid, pid);
    argv = { L"-d", dev, Find(setting)->flag, std::to_wstring(value) };
    return true;
}

// The command line: the quoted executable, then the arguments (which never contain spaces or quotes).
inline std::wstring CommandLine(const std::wstring& exe, const std::vector<std::wstring>& argv) {
    std::wstring cmd = L"\"" + exe + L"\"";
    for (const auto& a : argv) cmd += L" " + a;
    return cmd;
}

}  // namespace headset_settings
