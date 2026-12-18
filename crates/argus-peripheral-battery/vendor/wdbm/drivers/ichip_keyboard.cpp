// Protocol confirmed on a Yunzii B87 and matched to the MageGee Light87 receiver:
// https://github.com/jordan-lee-code/yunzii-applet/blob/main/battery_reader.py
// The 056D:C077 I-CHIP dongle caches the keyboard's last reported battery level.
#include "drivers.h"

#include <cwctype>

namespace {

constexpr USHORT kVid = 0x056D;
constexpr USHORT kPid = 0xC077;
constexpr BYTE kReportId = 0x0A;
constexpr BYTE kBatteryCommand = 0x05;
constexpr size_t kReportLength = 64;
constexpr size_t kBatteryOffset = 14;
constexpr size_t kVoltageOffset = 15;
constexpr int kReplyTimeoutMs = 500;

std::wstring DisplayName(const HidColl& c) {
    std::wstring name = HidProduct(c);
    std::wstring lower = name;
    for (auto& ch : lower) ch = (wchar_t)towlower(ch);
    if (name.empty() || lower.find(L"receiver") != std::wstring::npos)
        return L"I-CHIP wireless keyboard";
    return name;
}

bool ReadBattery(const HidColl& c, int& percent, int& millivolts) {
    HidDev d;
    if (!d.Open(c)) return false;
    d.Flush();

    std::vector<BYTE> request(kReportLength, 0);
    request[0] = kReportId;
    request[1] = kBatteryCommand;
    if (!d.Write(request)) return false;

    const ULONGLONG deadline = GetTickCount64() + kReplyTimeoutMs;
    std::vector<BYTE> reply;
    while ((LONGLONG)deadline - (LONGLONG)GetTickCount64() > 0) {
        const int remaining = (int)((LONGLONG)deadline - (LONGLONG)GetTickCount64());
        if (d.Read(reply, remaining) < 0) return false;
        if (reply.size() <= kVoltageOffset || reply[0] != kReportId || reply[1] != kBatteryCommand)
            continue;
        if (reply[kBatteryOffset] < 1 || reply[kBatteryOffset] > 100)
            continue;

        percent = reply[kBatteryOffset];
        millivolts = reply[kVoltageOffset] * 100;
        return true;
    }
    return false;
}

}  // namespace

void PollIChipKeyboard(PollContext& ctx) {
    if (ctx.IsClaimed(kVid, kPid)) return;
    for (const HidColl* c : ctx.Find(kVid, kPid, [](const HidColl& c) {
             return c.iface == 1 && c.page() == 0xFF00 && c.usage() == 0x0001 &&
                    c.inLen() == kReportLength && c.outLen() == kReportLength && c.featLen() == 0;
         })) {
        int percent = -1;
        int millivolts = 0;
        if (!ReadBattery(*c, percent, millivolts)) continue;

        DeviceStatus s;
        s.key = L"ichip:056D:C077";
        s.name = DisplayName(*c);
        s.kind = DeviceKind::Keyboard;
        s.via = L"2.4 GHz receiver";
        s.percent = percent;
        s.millivolts = millivolts;
        ctx.Add(s, kVid, kPid);
        break;
    }
}
