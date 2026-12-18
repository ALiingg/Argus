// Razer Kraken V3 Pro headset over its HyperSpeed dongle (1532:052C).
//
// Not the Razer HID protocol: the dongle's HID interface has media keys only; its settings channel is the
// USB CDC serial port (interface 4, "USB Serial Device (COMn)"). Protocol as documented by
// razer-peripherals-protocol (github.com/immortalbob/razer-peripherals-protocol, razer-kraken-v3-pro.md,
// from USB captures of Synapse, observed on Windows with the inbox usbser driver) and OmaKraken (MIT,
// github.com/Dankestrick/OmaKraken). HCI-style frames at 9600 8N1:
//
//   request  01 F3 FF 18 02 20 24 00 ... 00            28 bytes: vendor command FFF3, read (20), command 24
//   reply    04 0E 1C 01 F3 FF 00 02 20 24 V0 V1 V2 V3  31 bytes; V0 bit 2 = charging, V3 = level % (10 % steps)
//   events   04 FF 01 E8 / E9                          headset link up / down
//
// A headset that is off gives no reply at all. Only this read is sent. The port can have one owner only,
// so nothing is opened while Razer Synapse runs (it would lose the headset otherwise). Untested here.
#include "drivers.h"

#include <setupapi.h>
#include <tlhelp32.h>
#include <initguid.h>
#include <devguid.h>

#include <cwctype>

namespace {

constexpr USHORT kVid = 0x1532, kPid = 0x052C;

std::vector<std::wstring> FindPorts() {
    std::vector<std::wstring> out;
    HDEVINFO di = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (di == INVALID_HANDLE_VALUE) return out;
    SP_DEVINFO_DATA dd{ sizeof(dd) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(di, i, &dd); i++) {
        wchar_t inst[512];
        if (!SetupDiGetDeviceInstanceIdW(di, &dd, inst, 512, nullptr)) continue;
        std::wstring id = inst;
        for (auto& ch : id) ch = towupper(ch);
        if (id.find(L"VID_1532&PID_052C") == std::wstring::npos) continue;
        HKEY k = SetupDiOpenDevRegKey(di, &dd, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (k == INVALID_HANDLE_VALUE) continue;
        wchar_t name[32] = {};
        DWORD sz = sizeof(name) - sizeof(wchar_t), type = 0;
        if (RegQueryValueExW(k, L"PortName", nullptr, &type, (BYTE*)name, &sz) == ERROR_SUCCESS && type == REG_SZ) out.push_back(name);
        RegCloseKey(k);
    }
    SetupDiDestroyDeviceInfoList(di);
    return out;
}

bool SynapseRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W e{ sizeof(e) };
    bool found = false;
    for (BOOL more = Process32FirstW(snap, &e); more && !found; more = Process32NextW(snap, &e)) {
        std::wstring n = e.szExeFile;
        for (auto& ch : n) ch = towlower(ch);
        found = n.rfind(L"razer synapse", 0) == 0;
    }
    CloseHandle(snap);
    return found;
}

// Finds the status reply in the byte stream; true with (level, charging).
bool FindStatus(const std::vector<BYTE>& buf, int& level, bool& charging) {
    size_t i = 0;
    while (i < buf.size()) {
        if (buf[i] != 0x04) { i++; continue; }
        if (i + 2 >= buf.size()) return false;
        size_t end = i + 3 + buf[i + 2];
        if (end > buf.size()) return false;
        const BYTE* p = buf.data() + i;
        if (end - i >= 14 && p[1] == 0x0E && p[2] == 0x1C && p[3] == 0x01 && p[4] == 0xF3 && p[5] == 0xFF && p[7] == 0x02 &&
            p[8] == 0x20 && p[9] == 0x24 && p[13] <= 100) {
            level = p[13];
            charging = (p[10] & 0x04) != 0;
            return true;
        }
        i = end;
    }
    return false;
}

}  // namespace

void PollRazerKrakenV3Pro(PollContext& ctx) {
    // The dongle's HID interface shows it is plugged in; only then are serial ports looked up.
    if (ctx.IsClaimed(kVid, kPid) || ctx.Find(kVid, kPid, [](const HidColl&) { return true; }).empty() || SynapseRunning()) return;
    for (const std::wstring& port : FindPorts()) {
        HANDLE h = CreateFileW((L"\\\\.\\" + port).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        DCB dcb{ sizeof(dcb) };
        GetCommState(h, &dcb);
        dcb.BaudRate = CBR_9600;
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = FALSE;
        dcb.fOutX = dcb.fInX = FALSE;
        COMMTIMEOUTS to{};
        to.ReadIntervalTimeout = 50;
        to.ReadTotalTimeoutConstant = 200;
        to.WriteTotalTimeoutConstant = 300;
        BYTE req[28] = { 0x01, 0xF3, 0xFF, 0x18, 0x02, 0x20, 0x24 };
        DWORD n = 0;
        bool ok = SetCommState(h, &dcb) && SetCommTimeouts(h, &to);
        if (ok) PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
        if (!ok || !WriteFile(h, req, sizeof(req), &n, nullptr) || n != sizeof(req)) {
            CloseHandle(h);
            continue;
        }
        std::vector<BYTE> buf;
        int level = -1;
        bool charging = false, found = false;
        ULONGLONG end = GetTickCount64() + 700;
        while (!found && (LONGLONG)end - (LONGLONG)GetTickCount64() > 0 && buf.size() < 4096) {
            BYTE chunk[128];
            if (!ReadFile(h, chunk, sizeof(chunk), &n, nullptr)) break;
            buf.insert(buf.end(), chunk, chunk + n);
            found = FindStatus(buf, level, charging);
        }
        CloseHandle(h);
        DeviceStatus s;
        s.key = L"razer:kraken-v3-pro";
        s.name = L"Razer Kraken V3 Pro";
        s.kind = DeviceKind::Headset;
        s.via = L"2.4 GHz receiver";
        s.graceSec = 300;
        if (found) {
            s.percent = level;
            s.charging = charging;
        } else {
            s.connected = false;  // no reply: the headset is off
        }
        ctx.Add(s, kVid, kPid);
        return;
    }
}
