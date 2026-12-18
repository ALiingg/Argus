// Logitech G435 LIGHTSPEED headset on the older 046D:0ACB dongle. Untested here: written from the
// published protocol and the collections a user sent (MI_03, FFC0:0001, input 8 / output 515 /
// feature 64 bytes).
//
// The dongle's USB chip (Realtek) only passes commands to the headset's radio SoC while it is in its
// "bootloader". On report 6 of the FFC0 collection: 06 01 03 enters it, 06 04 03 <len lo> <len hi>
// <PA command> passes a command, 06 08 03 leaves it; each is ACKed with 06 5A on the input endpoint and
// the SoC's reply is read with GET_FEATURE 6. A read is: enter, REMOTE_GET_CONNECT_STATUS (0 = headset
// off, stop), GET_BATTERY (millivolts), leave. GET_BATTERY is never the first command of a session:
// sent first it has left the dongle answering nothing until it was replugged.
//
// Remote mode: the dongle starts in mode 0 after being plugged in (and falls back to it at times), and
// then answers GET_BATTERY itself with a meaningless value. Only in that case REMOTE_SET_MODE 01 is sent
// and the battery asked again. Like SET_MODE on the 0ADF dongle this only selects where the dongle routes
// the command: it is not a user setting, is not written to flash and is gone after a replug. Nothing else
// is sent: no settings, OTA, flash or NVDS commands.
//
// The trade-off: entering the bootloader stops the dongle's audio AND microphone streams. deddroid
// measured about 0.2 s of lost samples plus about 0.45 s of silence per read (about 0.6 s, "the floor
// with this firmware"; minchiki's docs say up to about a second). There is no known way around it. So:
//  * a read runs at most every 15 minutes (deddroid's default); a failed read is retried after 5
//    minutes, never in a loop; a newly plugged dongle is left alone for 15 s;
//  * a due read waits while the G435's speakers or microphone carry signal (WASAPI peak meters, as the
//    Jieli G435 driver does), re-checking every 30 s, for as long as that lasts. A call with the mic
//    open but quiet is not "in use", so a drop can still land in a silent moment of one; if Windows
//    shows no G435 audio endpoint, the reads are not gated;
//  * the device's opt-in "Read battery during audio" setting skips the wait for quiet;
//  * between reads the last reading is shown again.
// The cost is that a level can be up to 15 minutes old, or older during long playback.
//
// Charging: the dongle reports none, so it is inferred from a rising voltage (G435Acb::ChargeInference)
// and shown as such; the voltage reads high while charging.
//
// Protocol: github.com/deddroid/logitech-g435-battery (MIT; docs/PROTOCOL.md, src/device.rs), from
// endes' "USB HID down the rabbit hole" write-up. Also github.com/minchiki/g435-hub (MIT; docs/battery.md).
#include "drivers.h"
#include "../device_prefs.h"
#include "logitech_g435_0acb.h"
#include "logitech_g435_0adf.h"

#include <mmdeviceapi.h>

#include <cwctype>
#include <map>

// IAudioMeterInformation (endpointvolume.h); some MinGW versions only forward-declare it. Not in the
// anonymous namespace: see IAudioMeterG435 in logitech_g435_jieli.cpp.
struct IAudioMeterG435Acb : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetPeakValue(float* peak) = 0;
};

namespace {

constexpr USHORT kVid = 0x046D, kPid = 0x0ACB;
constexpr wchar_t kWaitingForQuiet[] = L"Waiting for a pause in the audio to read the battery";

const IID kIidAudioMeter = { 0xC02216F6, 0x8C67, 0x4B5B, { 0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64 } };
// PKEY_Device_FriendlyName {A45C254E-DF1C-4EFD-8020-67D146A850E0}, 14 ("Headphones (G435 ...)")
const PROPERTYKEY kFriendlyName = { { 0xA45C254E, 0xDF1C, 0x4EFD, { 0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0 } }, 14 };

// "g435" as a whole word, outside Bluetooth endpoint names.
bool IsG435UsbEndpoint(std::wstring name) {
    for (auto& ch : name) ch = (wchar_t)std::towlower(ch);
    if (name.find(L"hands-free") != std::wstring::npos || name.find(L"bluetooth") != std::wstring::npos) return false;
    for (size_t pos = 0; (pos = name.find(L"g435", pos)) != std::wstring::npos; pos += 4) {
        bool left = pos == 0 || !std::iswalnum(name[pos - 1]);
        bool right = pos + 4 >= name.size() || !std::iswalnum(name[pos + 4]);
        if (left && right) return true;
    }
    return false;
}

// True while a G435 playback or recording endpoint carries signal, sampled a few times over ~200 ms.
bool G435AudioInUse() {
    std::vector<IAudioMeterG435Acb*> meters;
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&en))) && en) {
        IMMDeviceCollection* list = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(eAll, DEVICE_STATE_ACTIVE, &list)) && list) {
            UINT count = 0;
            list->GetCount(&count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice* dev = nullptr;
                if (FAILED(list->Item(i, &dev)) || !dev) continue;
                std::wstring name;
                IPropertyStore* props = nullptr;
                if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(props->GetValue(kFriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) name = pv.pwszVal;
                    PropVariantClear(&pv);
                    props->Release();
                }
                IAudioMeterG435Acb* meter = nullptr;
                if (IsG435UsbEndpoint(name) &&
                    SUCCEEDED(dev->Activate(kIidAudioMeter, CLSCTX_INPROC_SERVER, nullptr, reinterpret_cast<void**>(&meter))) && meter)
                    meters.push_back(meter);
                dev->Release();
            }
            list->Release();
        }
        en->Release();
    }
    bool inUse = false;
    for (int sample = 0; sample < 5 && !inUse && !meters.empty(); sample++) {
        if (sample) Sleep(50);
        for (auto* m : meters) {
            float peak = 0;
            if (SUCCEEDED(m->GetPeakValue(&peak)) && peak > 0.001f) inUse = true;
        }
    }
    for (auto* m : meters) m->Release();
    if (SUCCEEDED(init)) CoUninitialize();
    return inUse;
}

// Waits up to 800 ms for the bridge ACK, skipping volume-key reports.
int WaitAck(HidDev& d) {
    ULONGLONG end = GetTickCount64() + 800;
    std::vector<BYTE> r;
    for (;;) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (left <= 0) return -1;
        if (d.Read(r, std::min(left, 100)) < 0) continue;
        int ack = G435Acb::ParseAck(r.data(), r.size());
        if (ack >= 0) return ack;
    }
}

bool Bridge(HidDev& d, const std::vector<BYTE>& msg) {
    d.Flush();
    return d.Write(msg) && WaitAck(d) >= 0;
}

struct Session {
    HidDev& d;
    BYTE seq = 1;
    ~Session() { Bridge(d, G435Acb::Leave()); }  // always leave the bootloader: the audio is stopped until then

    // Sends a PA command and polls GET_FEATURE 6 for up to 1.5 s until `parse` finds its reply (>= 0).
    template <class Parse>
    int Query(BYTE cat, BYTE len, std::initializer_list<BYTE> payload, Parse parse) {
        auto pa = G435Acb::Pa(cat, seq, len, payload);
        seq = G435Acb::NextSeq(seq);
        if (!Bridge(d, G435Acb::Send(pa))) return -1;
        ULONGLONG end = GetTickCount64() + 1500;
        std::vector<BYTE> r;
        while (GetTickCount64() < end) {
            if (!d.GetFeature(G435Acb::kReportId, r)) return -1;
            if (G435Acb::IsEmpty(r.data(), r.size())) {
                Sleep(30);
                continue;
            }
            int v = parse(r);
            if (v >= 0) return v;
        }
        return -1;
    }
    int Battery() {
        return Query(G435Acb::kCatOta, 1, { 0x00, 0x31 },
                     [](const std::vector<BYTE>& r) { return G435Acb::ParseBatteryRaw(r.data(), r.size()); });
    }
};

enum class Result { Ok, Off, Failed };

Result ReadMillivolts(HidDev& d, int& mv) {
    d.Flush();
    if (!d.Write(G435Acb::Enter())) return Result::Failed;
    Session s{ d };  // from here on, leaving is sent whatever happens
    if (WaitAck(d) < 0) return Result::Failed;
    std::vector<BYTE> r;
    for (int i = 0; i < 16 && d.GetFeature(G435Acb::kReportId, r) && !G435Acb::IsEmpty(r.data(), r.size()); i++) {}

    int connected = s.Query(G435Acb::kCatWireless, 1, { G435Acb::kGetConnect }, [](const std::vector<BYTE>& r) {
        return G435Acb::ParseRemoteValue(r.data(), r.size(), G435Acb::kGetConnect);
    });
    if (connected == 0) return Result::Off;

    mv = s.Battery();
    if (G435Acb::IsBatteryMv(mv)) return Result::Ok;
    // Remote mode 0: the dongle answered for itself. Route the command to the headset and ask once more.
    s.Query(G435Acb::kCatWireless, 2, { G435Acb::kSetMode, 0x01 }, [](const std::vector<BYTE>&) { return 0; });  // status only
    mv = s.Battery();
    return G435Acb::IsBatteryMv(mv) ? Result::Ok : Result::Failed;
}

// The dongle is claimed whenever it is present, so no other driver probes its collections.
void PollG435Acb(PollContext& ctx, bool (*audioInUse)()) {
    struct Dongle {
        G435Acb::Gate gate;
        G435Acb::ChargeInference charge;
        DeviceStatus last;
        bool haveLast = false;
    };
    static std::map<std::wstring, Dongle> dongles;  // by HID path: a replugged dongle starts over
    static bool polled = false;
    const bool appRunning = polled;
    polled = true;

    if (ctx.IsClaimed(kVid, kPid)) return;
    bool present = false;
    for (const auto& c : ctx.colls) present |= c.vid == kVid && c.pid == kPid;
    auto colls = ctx.Find(kVid, kPid, [](const HidColl& c) {
        return c.page() == 0xFFC0 && c.usage() == 0x0001 && c.featLen() == 64 && c.outLen() >= 64;
    });
    for (auto it = dongles.begin(); it != dongles.end();) {
        bool still = false;
        for (const HidColl* c : colls) still |= c->path == it->first;
        it = still ? std::next(it) : dongles.erase(it);
    }
    if (!present) return;
    ctx.Claim(kVid, kPid);
    if (colls.empty()) return;

    const HidColl& c = *colls.front();
    Dongle& dg = dongles[c.path];
    const ULONGLONG now = GetTickCount64();
    dg.gate.Seen(now, appRunning);

    DeviceStatus s;
    s.key = G435Acb::kDeviceKey;
    s.name = L"Logitech G435";
    s.kind = DeviceKind::Headset;
    s.via = L"2.4 GHz receiver";
    // Keep the receiver in the device menu while its first battery read is pending.
    auto reportLast = [&](const wchar_t* noteWithoutReading = L"") {
        if (dg.haveLast) {
            ctx.Add(dg.last, kVid, kPid);
        } else {
            s.note = noteWithoutReading;
            ctx.Add(s, kVid, kPid);
        }
    };

    const bool readDuringAudio = device_prefs::G435ReadDuringAudio();
    if (!dg.gate.Due(now, readDuringAudio)) {
        reportLast(dg.gate.WaitingForAudio(now) ? kWaitingForQuiet : L"");
        return;
    }
    if (dg.gate.DeferForAudio(now, readDuringAudio, audioInUse)) {
        reportLast(kWaitingForQuiet);
        return;
    }

    HidDev d;
    int mv = -1;
    Result res = d.Open(c) ? ReadMillivolts(d, mv) : Result::Failed;
    dg.gate.Done(GetTickCount64(), res != Result::Failed);
    if (res == Result::Failed) {
        reportLast();
        return;
    }
    if (res == Result::Off) {
        s.connected = false;  // dongle present, headset off or out of range
    } else {
        s.millivolts = mv;
        s.percent = G435Adf::Percent(mv);
        s.charging = dg.charge.Observe(mv, now);
        if (s.charging) s.detail = L"Charging inferred from a rising battery voltage";
    }
    dg.last = s;
    dg.haveLast = true;
    ctx.Add(s, kVid, kPid);
}

}  // namespace

void PollLogitechG435Acb(PollContext& ctx) {
    PollG435Acb(ctx, G435AudioInUse);
}
