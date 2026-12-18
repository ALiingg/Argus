// USB devices whose HID battery Windows exposes as a battery device (GUID_DEVICE_BATTERY, "HID battery"),
// read with the documented battery IOCTLs. Only the ids listed here are read, so a UPS or a laptop battery is
// never taken for a device.
//   QCY H3 Pro in USB mode (3654:4A55): its report shows HidBatt beside the audio and media-key interfaces.
// Not confirmed on hardware.
#include "drivers.h"

#include <setupapi.h>
#include <batclass.h>
#include <devguid.h>

#include <cwctype>

namespace {

const GUID kBatteryClass = { 0x72631e54, 0x78a4, 0x11d0, { 0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a } };

struct Model {
    USHORT vid, pid;
    const wchar_t* name;
    DeviceKind kind;
};
const Model kModels[] = {
    { 0x3654, 0x4A55, L"QCY H3 Pro", DeviceKind::Headset },
};

std::vector<std::wstring> BatteryPaths() {
    std::vector<std::wstring> out;
    HDEVINFO di = SetupDiGetClassDevsW(&kBatteryClass, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return out;
    SP_DEVICE_INTERFACE_DATA ifd{ sizeof(ifd) };
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, nullptr, &kBatteryClass, i, &ifd); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(di, &ifd, nullptr, 0, &need, nullptr);
        if (need < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<DWORD> buf((need + 3) / 4);
        auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(di, &ifd, det, need, nullptr, nullptr)) out.push_back(det->DevicePath);
    }
    SetupDiDestroyDeviceInfoList(di);
    return out;
}

bool IsOf(std::wstring path, USHORT vid, USHORT pid) {
    for (auto& ch : path) ch = towlower(ch);
    wchar_t want[32];
    swprintf(want, 32, L"vid_%04x&pid_%04x", vid, pid);
    return path.find(want) != std::wstring::npos;
}

bool Read(const std::wstring& path, int& percent, bool& charging) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = false;
    DWORD n = 0, wait = 0;
    ULONG tag = 0;
    if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_TAG, &wait, sizeof(wait), &tag, sizeof(tag), &n, nullptr) && tag) {
        BATTERY_QUERY_INFORMATION q{};
        q.BatteryTag = tag;
        q.InformationLevel = BatteryInformation;
        BATTERY_INFORMATION info{};
        BATTERY_WAIT_STATUS ws{};
        ws.BatteryTag = tag;
        BATTERY_STATUS st{};
        if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_INFORMATION, &q, sizeof(q), &info, sizeof(info), &n, nullptr) &&
            DeviceIoControl(h, IOCTL_BATTERY_QUERY_STATUS, &ws, sizeof(ws), &st, sizeof(st), &n, nullptr) &&
            info.FullChargedCapacity > 0 && info.FullChargedCapacity != BATTERY_UNKNOWN_CAPACITY && st.Capacity != BATTERY_UNKNOWN_CAPACITY) {
            unsigned long long p = ((unsigned long long)st.Capacity * 100 + info.FullChargedCapacity / 2) / info.FullChargedCapacity;
            percent = (int)(p > 100 ? 100 : p);
            charging = (st.PowerState & BATTERY_CHARGING) != 0;
            ok = true;
        }
    }
    CloseHandle(h);
    return ok;
}

}  // namespace

void PollHidBatteryClass(PollContext& ctx) {
    std::vector<std::wstring> paths;
    bool listed = false;
    for (const Model& m : kModels) {
        // The battery list is read only while the device is plugged in.
        if (ctx.IsClaimed(m.vid, m.pid) || ctx.Find(m.vid, m.pid, [](const HidColl&) { return true; }).empty()) continue;
        if (!listed) { paths = BatteryPaths(); listed = true; }
        for (const std::wstring& p : paths) {
            int percent = -1;
            bool charging = false;
            if (!IsOf(p, m.vid, m.pid) || !Read(p, percent, charging)) continue;
            DeviceStatus s;
            wchar_t key[40];
            swprintf(key, 40, L"hidbatt:%04x:%04x", m.vid, m.pid);
            s.key = key;
            s.name = m.name;
            s.kind = m.kind;
            s.via = L"USB cable";
            s.percent = percent;
            s.charging = charging;
            ctx.Add(s, m.vid, m.pid);
            break;
        }
    }
}
