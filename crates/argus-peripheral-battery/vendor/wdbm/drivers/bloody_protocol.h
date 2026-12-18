#pragma once
// Bloody Wireless M-Esport mice (R72 / R73 / R76 / R77 series, VID 0x1956, E-Signal platform).
// Kept independent of Win32 so captured frames can be checked without hardware.
//
// Source: Bloody Wireless M-Esport Editor (2026.0908), ESAPI.dll and embedded VendorConfig.ini
// (GetFirmwareVersion, setUiReadyForNotify, m_onVendorRecv). Verified live on a Bloody R72 Ultra
// via its 2.4 GHz shared receiver (1956:3031); wired USB cable PIDs and charging/dock flags are
// derived from Wireless M-Esport Editor and covered by simulated tests.
//
// Transport:
//  * Command collection: FF02:0001 (9-byte feature report, 65-byte input/output reports, Report ID 0x00).
//    Feature request payload is 8 bytes whose byte sum mod 256 equals 0xFF:
//      - 0x80 (GetFirmwareVersion): [0x00, 0x80, 0, 0, 0, 0, 0, 0, 0x7F]
//        Input reply on FF02:0001 (after leading 0x00 report ID is stripped):
//        [0x80, fw_hi, fw_lo, 0x00, model_id, rf_connected, ...]
//      - 0x80 0xFF (setUiReadyForNotify): [0x00, 0x80, 0xFF, 0, 0, 0, 0, 0, 0x80]
//        Triggers an immediate burst of 8-byte numbered input reports (Report ID 0x06) on FF01:0001.
//  * Notification collection: FF01:0001 (8-byte input reports, Report ID 0x06):
//      - [0x06, 0x56, percent, charging, ...]  (percent 0..100, 0xFF = unknown/asleep; charging != 0)
//      - [0x06, 0x58, dock_active, ...]        (dock_active != 0 when charging on dock)
//      - [0x06, 0x55, 0xBB, ...]               (end-of-burst sentinel)
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Bloody {

constexpr std::uint16_t kVid = 0x1956;

constexpr std::uint16_t kCmdPage = 0xFF02;
constexpr std::uint16_t kCmdUsage = 0x0001;
constexpr std::uint16_t kCmdFeatLen = 9;
constexpr std::uint16_t kCmdInLen = 65;

constexpr std::uint16_t kNotifyPage = 0xFF01;
constexpr std::uint16_t kNotifyUsage = 0x0001;
constexpr std::uint16_t kNotifyInLen = 8;
constexpr std::uint8_t kNotifyReportId = 0x06;

struct Model {
    std::uint8_t modelId;
    std::uint16_t wiredPid;
    const wchar_t* name;
};

struct FirmwareInfo {
    std::uint8_t modelId = 0;
    bool rfConnected = false;
};

struct NotifyState {
    int percent = -1;       // 0..100 when valid; -1 when unknown/0xFF
    bool sawBattery = false;    // 0x56 battery notification seen in this burst
    bool charging = false;  // cable / USB charging flag (0x56 byte 3)
    bool dockCharging = false;  // charging dock node active (0x58 byte 2)
    bool done = false;      // trailing end-of-burst sentinel (0x55 0xBB) seen after 0x56
};

inline constexpr std::uint16_t kReceiverPids[] = {
    0x3031,  // R72 / R73 / R76 / R77 shared 2.4 GHz receiver
    0x3064,  // R72 / R73 Duo / +60E shared receiver
    0x3088,  // R72 / R73 / R76 Duo3 shared receiver
    0x2088,  // R73-61F shared receiver
};

inline constexpr Model kModels[] = {
    { 0x01, 0x3065, L"Bloody R72 Ultra" },
    { 0x02, 0x3066, L"Bloody R72 Pro" },
    { 0x03, 0x3067, L"Bloody R73 Ultra" },
    { 0x04, 0x3068, L"Bloody R73 Pro" },
    { 0x0B, 0x3046, L"Bloody R72 Ultra Duo" },
    { 0x0C, 0x3047, L"Bloody R72 Pro Duo" },
    { 0x0F, 0x3050, L"Bloody R73 Ultra Duo" },
    { 0x10, 0x3051, L"Bloody R73 Pro Duo" },
    { 0x15, 0x3078, L"Bloody R72 Ultra Duo3" },
    { 0x16, 0x3079, L"Bloody R72 Pro Duo3" },
    { 0x17, 0x3080, L"Bloody R73 Ultra Duo3" },
    { 0x18, 0x3081, L"Bloody R73 Pro Duo3" },
    { 0x19, 0x3117, L"Bloody R76 Ultra Duo3" },
    { 0x1A, 0x3118, L"Bloody R76 Pro Duo3" },
    { 0x1C, 0x3154, L"Bloody R72A2 Ultra" },
    { 0x32, 0x3082, L"Bloody R72 Ultra3" },
    { 0x33, 0x3083, L"Bloody R72 Pro3" },
    { 0x34, 0x3084, L"Bloody R73 Ultra3" },
    { 0x35, 0x3085, L"Bloody R73 Pro3" },
    { 0x36, 0x3115, L"Bloody R76 Ultra3" },
    { 0x37, 0x3116, L"Bloody R76 Pro3" },
    { 0x38, 0x3139, L"Bloody R77 Ultra3" },
    { 0x40, 0x2149, L"Bloody R73-61F Ultra" },
    { 0x41, 0x2150, L"Bloody R73-61F Pro" },
    { 0x42, 0x1149, L"Bloody R72 Ultra+60E" },
    { 0x43, 0x1150, L"Bloody R72 Pro+60E" },
    { 0x44, 0x3165, L"Bloody R72 Ultra3" },
    { 0x45, 0x3172, L"Bloody R72 Ultra Duo" },
};

inline bool IsReceiverPid(std::uint16_t pid) {
    for (std::uint16_t p : kReceiverPids) {
        if (p == pid) return true;
    }
    return false;
}

inline const Model* FindModelById(std::uint8_t modelId) {
    if (modelId == 0) return nullptr;
    for (const Model& m : kModels) {
        if (m.modelId == modelId) return &m;
    }
    return nullptr;
}

inline const Model* FindModelByWiredPid(std::uint16_t pid) {
    for (const Model& m : kModels) {
        if (m.wiredPid == pid) return &m;
    }
    return nullptr;
}

inline bool IsWiredPid(std::uint16_t pid) {
    return FindModelByWiredPid(pid) != nullptr;
}

inline std::vector<std::uint8_t> FirmwareVersionFeature() {
    return { 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F };
}

inline std::vector<std::uint8_t> NotifyReadyFeature() {
    return { 0x00, 0x80, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80 };
}

// Parses an input report returned on FF02:0001 after HidDev::Read drops the leading 0x00 report ID.
inline bool ParseFirmwareReply(const std::vector<std::uint8_t>& r, FirmwareInfo& out) {
    if (r.size() < 6 || r[0] != 0x80) return false;
    out.modelId = r[4];
    out.rfConnected = (r[5] != 0);
    return true;
}

// Applies one numbered 0x06 notification report from FF01:0001 to `state`.
inline void ApplyNotifyReport(const std::vector<std::uint8_t>& r, NotifyState& state) {
    if (r.size() < 3 || r[0] != kNotifyReportId) return;
    if (r[1] == 0x56 && r.size() >= 4) {
        state.sawBattery = true;
        if (r[2] <= 100) {
            state.percent = r[2];
            state.charging = (r[3] != 0);
        }
    } else if (r[1] == 0x58) {
        state.dockCharging = (r[2] != 0);
    } else if (r[1] == 0x55 && r[2] == 0xBB && state.sawBattery) {
        state.done = true;
    }
}

}  // namespace Bloody
