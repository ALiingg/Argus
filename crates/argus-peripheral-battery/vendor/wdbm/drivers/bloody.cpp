// Bloody Wireless M-Esport mice (R72 / R73 / R76 / R77 series, VID 0x1956, E-Signal platform).
// Protocol notes and the 28-model table from Bloody Wireless M-Esport Editor (ESAPI.dll and
// VendorConfig.ini) live in bloody_protocol.h. Tested live on a Bloody R72 Ultra over its 2.4 GHz
// receiver (1956:3031); wired USB cable PIDs and charging/dock flags come from Wireless M-Esport
// Editor and are covered by simulated tests. Only read-only queries (0x80 firmware/link check and
// 0x80 0xFF status notify) are ever sent; older R36 Pro/Ultra devices (3001..3004, different
// ESAPI.dll) are not matched.
#include "drivers.h"
#include "bloody_protocol.h"

#include <algorithm>
#include <vector>

namespace {

bool IsCmdColl(const HidColl& c) {
    // Windows HIDP_CAPS counts a leading 0x00 report ID byte (65); Linux hidraw omits it (64).
    return c.page() == Bloody::kCmdPage && c.usage() == Bloody::kCmdUsage &&
           c.featLen() == Bloody::kCmdFeatLen &&
           (c.inLen() == Bloody::kCmdInLen || c.inLen() == Bloody::kCmdInLen - 1);
}

bool IsNotifyColl(const HidColl& c) {
    return c.page() == Bloody::kNotifyPage && c.usage() == Bloody::kNotifyUsage &&
           c.inLen() == Bloody::kNotifyInLen;
}

bool QueryFirmware(HidDev& cmdDev, Bloody::FirmwareInfo& out, ULONGLONG deadline) {
    cmdDev.Flush();
    if (!cmdDev.SetFeature(Bloody::FirmwareVersionFeature())) return false;
    ULONGLONG fwEnd = std::min(GetTickCount64() + 250, deadline);
    for (;;) {
        int left = (int)((LONGLONG)fwEnd - (LONGLONG)GetTickCount64());
        if (left <= 0) return false;
        std::vector<BYTE> r;
        if (cmdDev.Read(r, left) < 0) return false;
        if (Bloody::ParseFirmwareReply(r, out)) return true;
    }
}

void ReadNotifyBurst(HidDev& cmdDev, HidDev& notifyDev, Bloody::NotifyState& state, ULONGLONG deadline) {
    notifyDev.Flush();
    if (!cmdDev.SetFeature(Bloody::NotifyReadyFeature())) return;
    while (!state.done) {
        int left = (int)((LONGLONG)deadline - (LONGLONG)GetTickCount64());
        if (left <= 0) break;
        std::vector<BYTE> r;
        if (notifyDev.Read(r, left) < 0) break;
        Bloody::ApplyNotifyReport(r, state);
    }
}

void PollProduct(PollContext& ctx, USHORT pid, bool receiver) {
    auto cmdColls = ctx.Find(Bloody::kVid, pid, IsCmdColl);
    auto notifyColls = ctx.Find(Bloody::kVid, pid, IsNotifyColl);
    if (cmdColls.empty() || notifyColls.empty()) return;

    HidDev cmdDev;
    if (!cmdDev.Open(*cmdColls[0])) return;
    HidDev notifyDev;
    if (!notifyDev.OpenReadOnly(*notifyColls[0]) && !notifyDev.Open(*notifyColls[0])) return;

    const ULONGLONG deadline = GetTickCount64() + 600;
    Bloody::FirmwareInfo fw;
    if (receiver) {
        if (!QueryFirmware(cmdDev, fw, deadline)) return;  // silent / not our protocol
        if (!fw.rfConnected) {
            ctx.Claim(Bloody::kVid, pid);  // receiver alive, mouse asleep or turned off
            return;
        }
    }

    const Bloody::Model* model = receiver ? Bloody::FindModelById(fw.modelId)
                                          : Bloody::FindModelByWiredPid(pid);
    std::wstring key = L"bloody:" + Hex4(model ? model->wiredPid : pid);
    std::wstring name = model ? model->name : L"Bloody Wireless Mouse";

    auto existing = std::find_if(ctx.out.begin(), ctx.out.end(),
                                 [&](const DeviceStatus& o) { return o.key == key; });
    if (existing != ctx.out.end() && receiver) {
        ctx.Claim(Bloody::kVid, pid);  // USB cable already reported this mouse
        return;
    }

    Bloody::NotifyState state;
    ReadNotifyBurst(cmdDev, notifyDev, state, deadline);
    if (state.percent < 0) {
        if (receiver) ctx.Claim(Bloody::kVid, pid);
        return;
    }

    DeviceStatus s;
    s.key = key;
    s.name = name;
    s.kind = DeviceKind::Mouse;
    s.via = receiver ? L"2.4 GHz receiver" : L"USB cable";
    s.percent = state.percent;
    s.charging = state.charging || state.dockCharging;
    s.graceSec = 1800;

    if (existing == ctx.out.end()) {
        ctx.Add(s, Bloody::kVid, pid);
    } else {
        if (!receiver) *existing = s;
        ctx.Claim(Bloody::kVid, pid);
    }
}

}  // namespace

void PollBloody(PollContext& ctx) {
    std::vector<USHORT> wiredPids;
    std::vector<USHORT> receiverPids;
    for (auto [vid, pid] : ctx.Products(Bloody::kVid)) {
        if (Bloody::IsWiredPid(pid)) wiredPids.push_back(pid);
        else if (Bloody::IsReceiverPid(pid)) receiverPids.push_back(pid);
    }
    // Poll wired USB mice first so cable charging state wins over a simultaneously connected dongle.
    for (USHORT pid : wiredPids) PollProduct(ctx, pid, false);
    for (USHORT pid : receiverPids) PollProduct(ctx, pid, true);
}
