#pragma once
// Opt-in headset settings through the bundled headsetcontrol.exe (see headset_settings.h). The capability list
// comes from the battery poll HeadsetControl already runs (`-b -o json`), so looking it up sends nothing new.
#include "../platform_compat.h"  // <windows.h> on Windows, the typedefs on Linux

#include <string>
#include <vector>

namespace hsc {

struct Info {
    USHORT vid = 0, pid = 0;
    unsigned caps = 0;                     // headset_settings::Cap bits
    std::vector<std::wstring> eqPresets;   // preset names in HeadsetControl's order (index = -p value)
};

// Headsets in HeadsetControl's latest battery poll (no command is run here).
std::vector<Info> Devices();

#ifdef _WIN32  // applying a setting posts to a window: the Windows app only
// Result of ApplyAsync, posted to the window as the message's LPARAM (the receiver deletes it).
struct ApplyResult {
    std::wstring key;      // BatteryHub device key the setting was chosen for
    std::wstring pref;     // device_prefs field for the value (headset_settings::SettingInfo::pref)
    int value = 0;
    bool ok = false;
    std::wstring command;  // the exact command line that ran
    std::wstring output;   // HeadsetControl's last output line (its error message on failure)
};

// Runs headsetcontrol.exe with `argv` (from headset_settings::BuildArgs) on a worker thread: hidden window,
// 15 s timeout, exit code checked. Posts `msg` to `hwnd` with a new ApplyResult when done. False if
// headsetcontrol.exe is missing or the thread could not start (nothing is posted then).
bool ApplyAsync(HWND hwnd, UINT msg, const std::wstring& key, const std::wstring& pref, int value,
                const std::vector<std::wstring>& argv);
#endif

}  // namespace hsc
