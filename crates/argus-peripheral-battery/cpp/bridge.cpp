// Minimal C ABI bridge between Argus (Rust) and the headless driver core of
// krisgfx9/Wireless-Device-Battery-Monitor (GPL-3.0).
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "battery_history.h"
#include "device_prefs.h"
#include "devices.h"
#include "report.h"

// Minimal stubs required by devices.cpp / drivers so the GUI & history
// subsystems of Wireless-Device-Battery-Monitor are not linked.
namespace battery_history {
const std::set<std::wstring>& KeysAtStartup() {
    static const std::set<std::wstring> empty;
    return empty;
}
}  // namespace battery_history

namespace device_prefs {
bool G435ReadDuringAudio() { return false; }
}  // namespace device_prefs

namespace report {
std::wstring DumpExtras() { return L""; }
}  // namespace report

namespace {

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

void AppendJsonString(std::string& out, const std::string& utf8) {
    out.push_back('"');
    for (unsigned char c : utf8) {
        switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void AppendJsonWString(std::string& out, const std::wstring& s) {
    AppendJsonString(out, WideToUtf8(s));
}

const char* KindName(DeviceKind kind) {
    switch (kind) {
        case DeviceKind::Mouse: return "mouse";
        case DeviceKind::Headset: return "headset";
        case DeviceKind::Keyboard: return "keyboard";
        case DeviceKind::Gamepad: return "gamepad";
        case DeviceKind::Phone: return "phone";
        case DeviceKind::Microphone: return "microphone";
        case DeviceKind::Speaker: return "speaker";
        case DeviceKind::Other:
        default: return "other";
    }
}

std::string SerializeDevices(const std::vector<DeviceStatus>& devices) {
    std::string out;
    out.reserve(devices.size() * 256 + 16);
    out.push_back('[');
    for (size_t i = 0; i < devices.size(); ++i) {
        if (i > 0) out.push_back(',');
        const auto& d = devices[i];
        out.append("{\"key\":");
        AppendJsonWString(out, d.key);
        out.append(",\"name\":");
        AppendJsonWString(out, d.name);
        out.append(",\"via\":");
        AppendJsonWString(out, d.via);
        out.append(",\"kind\":");
        AppendJsonString(out, KindName(d.kind));
        out.append(",\"percent\":");
        out.append(std::to_string(d.percent));
        out.append(",\"detail\":");
        AppendJsonWString(out, d.detail);
        out.append(",\"levelText\":");
        AppendJsonWString(out, d.levelText);
        out.append(",\"note\":");
        AppendJsonWString(out, d.note);
        out.append(",\"charging\":");
        out.append(d.charging ? "true" : "false");
        out.append(",\"full\":");
        out.append(d.full ? "true" : "false");
        out.append(",\"asleep\":");
        out.append(d.asleep ? "true" : "false");
        out.append(",\"connected\":");
        out.append(d.connected ? "true" : "false");
        out.append(",\"millivolts\":");
        out.append(std::to_string(d.millivolts));
        out.append(",\"graceSec\":");
        out.append(std::to_string(d.graceSec));
        out.append(",\"vid\":");
        out.append(std::to_string(static_cast<unsigned>(d.vid)));
        out.append(",\"unsupported\":");
        out.append(d.unsupported ? "true" : "false");
        out.append(",\"showLastBatteryOffline\":");
        out.append(d.showLastBatteryOffline ? "true" : "false");
        out.append(",\"hasCapacity\":");
        out.append(d.hasCapacity ? "true" : "false");
        out.append(",\"designCapacityMwh\":");
        out.append(std::to_string(d.designCapacityMwh));
        out.append(",\"fullChargeCapacityMwh\":");
        out.append(std::to_string(d.fullChargeCapacityMwh));
        out.append(",\"batteries\":[");
        for (size_t j = 0; j < d.batteries.size(); ++j) {
            if (j > 0) out.push_back(',');
            const auto& b = d.batteries[j];
            out.append("{\"name\":");
            AppendJsonWString(out, b.name);
            out.append(",\"percent\":");
            out.append(std::to_string(b.percent));
            out.append(",\"charging\":");
            out.append(b.charging ? "true" : "false");
            out.append(",\"full\":");
            out.append(b.full ? "true" : "false");
            out.push_back('}');
        }
        out.append("]}");
    }
    out.push_back(']');
    return out;
}

}  // namespace

extern "C" {

char* argus_pb_poll_json(void) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = SUCCEEDED(hr);
    std::string json = "[]";
    try {
        auto list = PollAllDevices();
        json = SerializeDevices(list);
    } catch (...) {
        json = "[]";
    }
    if (need_uninit) {
        CoUninitialize();
    }
    char* buf = static_cast<char*>(std::malloc(json.size() + 1));
    if (!buf) return nullptr;
    std::memcpy(buf, json.data(), json.size());
    buf[json.size()] = '\0';
    return buf;
}

void argus_pb_free(char* ptr) {
    std::free(ptr);
}

void argus_pb_shutdown(void) {
    try {
        ShutdownDevices();
    } catch (...) {
    }
}

}  // extern "C"
