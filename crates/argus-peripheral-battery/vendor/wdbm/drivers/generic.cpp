// Fallbacks that work for any vendor:
//  * HID devices exposing a standard battery usage (Generic Device Controls "Battery Strength",
//    Battery System "Absolute State Of Charge") in a feature or input report.
//  * Bluetooth devices: Windows keeps the level it reads over HFP (classic) or the GATT Battery
//    Service (LE) in a device property, the same value Settings > Bluetooth & devices shows.
//    Earbuds that send Google Fast Pair battery broadcasts get their left / right / case split from
//    those (fastpair.cpp); Windows itself only has one level for them.
#include "drivers.h"
#include "battery_sanity.h"
#include "bluetooth_identity.h"
#include "ble_adverts.h"

#include <setupapi.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <map>

namespace {

constexpr bool MergeConnectedState(bool previous, bool current) {
    return previous || current;
}

static_assert(!MergeConnectedState(false, false));
static_assert(MergeConnectedState(false, true));
static_assert(MergeConnectedState(true, false));
static_assert(MergeConnectedState(true, true));

// Enumeration order must not change the result.
static_assert(MergeConnectedState(MergeConnectedState(false, true), false));
static_assert(MergeConnectedState(MergeConnectedState(false, false), true));

// Bluetooth address from a main device node id ("BTHENUM\DEV_6CFBED129847\..." or "BTHLE\DEV_..."), 0 if none.
UINT64 BtAddress(const wchar_t* inst) {
    const wchar_t* p = wcsstr(inst, L"\\DEV_");
    if (!p) return 0;
    p += 5;
    UINT64 a = 0;
    for (int i = 0; i < 12; i++) {
        wchar_t c = p[i];
        int v = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'A' && c <= L'F' ? c - L'A' + 10 : c >= L'a' && c <= L'f' ? c - L'a' + 10 : -1;
        if (v < 0) return 0;
        a = a << 4 | (UINT64)v;
    }
    return a;
}

// Left / right / case split from a Fast Pair broadcast. Like the AirPods driver, the shown level is the
// lower bud that is in use (discharging); charging only when every bud that reports is charging.
void ApplyFastPair(DeviceStatus& s, const FastPairBattery& b) {
    int disLo = -1, chgLo = -1;
    for (auto [pct, chg] : { std::make_pair(b.left, b.leftChg), std::make_pair(b.right, b.rightChg) }) {
        if (pct < 0) continue;
        int& dst = chg ? chgLo : disLo;
        if (dst < 0 || pct < dst) dst = pct;
    }
    if (disLo >= 0 || chgLo >= 0) {
        s.percent = disLo >= 0 ? disLo : chgLo;
        s.charging = disLo < 0;
    }
    auto part = [&](const wchar_t* label, int pct, bool chg) {
        if (pct < 0) return;
        if (!s.detail.empty()) s.detail += L", ";
        s.detail += label + std::to_wstring(pct) + L"%" + (chg ? L" \x26A1" : L"");
    };
    part(L"L ", b.left, b.leftChg);
    part(L"R ", b.right, b.rightChg);
    part(L"case ", b.box, b.boxChg);
}

bool IsBatteryUsage(USHORT page, USAGE usage) {
    return (page == 0x06 && usage == 0x20) || (page == 0x85 && usage == 0x65);
}

const DEVPROPKEY kBtBattery = { { 0x104EA319, 0x6EE2, 0x4701, { 0xBD, 0x47, 0x8D, 0xDB, 0xF4, 0x25, 0xBB, 0xE5 } }, 2 };
const DEVPROPKEY kIsConnected = { { 0x83DA6326, 0x97A6, 0x4088, { 0x94, 0x53, 0xA1, 0x92, 0x3F, 0x57, 0x3B, 0x29 } }, 15 };
const DEVPROPKEY kClassOfDevice = { { 0x2BD67D8B, 0x8BEB, 0x48D5, { 0x87, 0xE0, 0x6C, 0xDA, 0x34, 0x28, 0x04, 0x0A } }, 10 };

constexpr DeviceKind KindFromClassOfDevice(UINT32 cod) {
    UINT32 major = (cod >> 8) & 0x1F, minor = (cod >> 2) & 0x3F;
    if (major == 0x02) return DeviceKind::Phone;
    if (major == 0x04) return DeviceKind::Headset;
    if (major == 0x05) {
        if ((minor & 0x0F) == 0x01 || (minor & 0x0F) == 0x02) return DeviceKind::Gamepad;
        if ((minor >> 4) == 1) return DeviceKind::Keyboard;
        if ((minor >> 4) == 2) return DeviceKind::Mouse;
    }
    return DeviceKind::Other;
}

static_assert(KindFromClassOfDevice(0x0200) == DeviceKind::Phone);
static_assert(KindFromClassOfDevice(0x0204) == DeviceKind::Phone);

static_assert(KindFromClassOfDevice(0x0400) == DeviceKind::Headset);
static_assert(KindFromClassOfDevice(0x0540) == DeviceKind::Keyboard);
static_assert(KindFromClassOfDevice(0x0580) == DeviceKind::Mouse);
static_assert(KindFromClassOfDevice(0x0504) == DeviceKind::Gamepad);

static_assert(KindFromClassOfDevice(0x0000) == DeviceKind::Other);


std::wstring StrProp(HDEVINFO di, SP_DEVINFO_DATA* dd, const DEVPROPKEY& key) {
    DEVPROPTYPE t;
    wchar_t buf[256] = {};
    if (SetupDiGetDevicePropertyW(di, dd, &key, &t, (PBYTE)buf, sizeof(buf) - sizeof(wchar_t), nullptr, 0) && t == DEVPROP_TYPE_STRING)
        return buf;
    return L"";
}

// Container properties like the category are string lists; only the first entry matters here.
std::wstring FirstStringProp(HDEVINFO di, SP_DEVINFO_DATA* dd, const DEVPROPKEY& key) {
    DEVPROPTYPE t;
    wchar_t buf[256] = {};
    if (SetupDiGetDevicePropertyW(di, dd, &key, &t, (PBYTE)buf, sizeof(buf) - sizeof(wchar_t), nullptr, 0) &&
        (t == DEVPROP_TYPE_STRING_LIST || t == DEVPROP_TYPE_STRING))
        return buf;
    return L"";
}

// Classic Bluetooth devices carry a Class of Device, but LE devices (BTHLE\DEV_...) usually do not,
// so KindFromClassOfDevice has nothing to work with and a LE keyboard or mouse ends up as "Other".
// Windows still files the device under a category for Settings > Bluetooth & devices; use it.
DeviceKind KindFromCategory(const std::wstring& c) {
    if (c == L"Communication.Phone" ||
        c.rfind(L"Communication.Phone.", 0) == 0)
        return DeviceKind::Phone;
    if (c == L"Input.Keyboard") return DeviceKind::Keyboard;
    if (c == L"Input.Mouse") return DeviceKind::Mouse;
    if (c == L"Input.Gaming") return DeviceKind::Gamepad;
    if (c.rfind(L"Communication.Headset", 0) == 0 || c == L"Audio.Headphones") return DeviceKind::Headset;
    return DeviceKind::Other;
}

// Bluetooth LE keyboards that also expose a mouse collection (for the knob or macros), so
// KindFromCollections would call them a mouse. Matched on the exact HID vid/pid seen on the LE link.
//  * 3151:4013 Attack Shark K86 (Rongyuan firmware) over Bluetooth, from the reporter's --dump in
//    krisgfx9/Wireless-Device-Battery-Monitor#168. Its USB ids are 3151:4011 / 4015 (OpenRGB issue 4074).
//  * 19F5:324A NuPhy WH80 over Bluetooth, hardware-tested. Its two keyboard collections
//    coexist with a mouse collection; USB cable mode uses 19F5:A011 instead.
//  * 0C45:FEFE AJAZZ V83 Pro over Bluetooth (issue #3993). The BT HID link exposes a boot keyboard
//    collection next to a 6-byte mouse collection, and the model reuses the 2.4 GHz dongle's ids, so
//    KindFromCollections sees the mouse collection and the keyboard is drawn as a mouse.
//  * 0C45:FEFE MINI60HE MAX-1 (Sonix firmware) over Bluetooth LE, from the reporter's PnP nodes:
//    six collections, COL01/COL05 keyboard, COL03 mouse, COL02 system control, COL04 consumer,
//    COL06 vendor-defined. USB cable mode uses 0C45:80A1 instead.
DeviceKind KindFromBleIds(USHORT vid, USHORT pid) {
    if (vid == 0x3151 && pid == 0x4013) return DeviceKind::Keyboard;
    if (vid == 0x19F5 && pid == 0x324A) return DeviceKind::Keyboard;
    if (vid == 0x0C45 && pid == 0xFEFE) return DeviceKind::Keyboard;  // both models above
    return DeviceKind::Other;
}

// Same trap as above, but keyed off the collection layout instead of a fixed vid/pid list: a keyboard
// with a knob or macro keys exposes one extra mouse collection, and KindFromCollections sees the
// mouse first. A real mouse that emulates a few keyboard keys still has a single keyboard collection,
// so two or more keyboard collections (usage page 0x01 / usage 0x06) mean this is a keyboard.
DeviceKind KindFromDuplicateKeyboardCollections(const std::vector<HidColl>& all, USHORT vid, USHORT pid) {
    int keyboards = 0;
    for (const auto& c : all) {
        if (c.vid != vid || c.pid != pid || c.page() != 0x01) continue;
        if (c.usage() == 0x06 && ++keyboards >= 2) return DeviceKind::Keyboard;
    }
    return DeviceKind::Other;
}

std::wstring StripServiceSuffix(std::wstring n) {
    for (const wchar_t* suf : { L" Hands-Free AG", L" Hands-Free", L" Avrcp Transport", L" Stereo", L" Audio Gateway" }) {
        size_t l = wcslen(suf);
        if (n.size() > l && n.compare(n.size() - l, l, suf) == 0) return n.substr(0, n.size() - l);
    }
    return n;
}

// Container id ("{...}") of the physical device an HID interface belongs to, formatted like
// PollBluetooth's keys, or "" if unknown. Uses SetupAPI: CM_Get_Device_Interface_PropertyW is
// missing from older MinGW import libraries.
std::wstring ContainerOf(const std::wstring& path) {
    HDEVINFO di = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (di == INVALID_HANDLE_VALUE) return L"";
    std::wstring result;
    SP_DEVICE_INTERFACE_DATA ifd{ sizeof(ifd) };
    SP_DEVINFO_DATA dd{ sizeof(dd) };
    GUID g{};
    DEVPROPTYPE t;
    if (SetupDiOpenDeviceInterfaceW(di, path.c_str(), 0, &ifd) &&
        SetupDiGetDeviceInterfaceDetailW(di, &ifd, nullptr, 0, nullptr, &dd) == FALSE && dd.DevInst &&
        SetupDiGetDevicePropertyW(di, &dd, &DEVPKEY_Device_ContainerId, &t, (PBYTE)&g, sizeof(g), nullptr, 0) &&
        t == DEVPROP_TYPE_GUID) {
        wchar_t buf[64];
        StringFromGUID2(g, buf, 64);
        result = buf;
    }
    SetupDiDestroyDeviceInfoList(di);
    return result;
}
}  // namespace

std::wstring HidContainer(const std::wstring& path) { return ContainerOf(path); }

namespace {

// Charging state from the USB HID Battery System page (0x85) in the report that carried the level
// (PR #632): 0x44 Charging, 0x45 Discharging, 0x46 Fully Charged, 0xD0 AC Present, declared either as
// buttons or as 1-bit / 8-bit values. Devices without these usages are left as not charging.
void ReadHidCharge(HIDP_REPORT_TYPE type, PHIDP_PREPARSED_DATA pp, std::vector<BYTE>& report, DeviceStatus& s) {
    bool charging = false, full = false, ac = false, discharging = false;
    PCHAR buf = (PCHAR)report.data();
    ULONG len = (ULONG)report.size();
    ULONG max = HidP_MaxUsageListLength(type, 0x85, pp);
    if (max) {
        std::vector<USAGE> on(max);
        ULONG count = max;
        if (HidP_GetUsages(type, 0x85, 0, on.data(), &count, pp, buf, len) == HIDP_STATUS_SUCCESS) {
            for (ULONG i = 0; i < count; i++) {
                charging |= on[i] == 0x44;
                discharging |= on[i] == 0x45;
                full |= on[i] == 0x46;
                ac |= on[i] == 0xD0;
            }
        }
    }
    USHORT n = 0;
    if (HidP_GetValueCaps(type, nullptr, &n, pp) == HIDP_STATUS_BUFFER_TOO_SMALL && n) {
        std::vector<HIDP_VALUE_CAPS> vc(n);
        if (HidP_GetValueCaps(type, vc.data(), &n, pp) == HIDP_STATUS_SUCCESS) {
            for (const auto& v : vc) {
                USAGE u = v.IsRange ? v.Range.UsageMin : v.NotRange.Usage;
                if (v.UsagePage != 0x85 || (u != 0x44 && u != 0x45 && u != 0x46 && u != 0xD0)) continue;
                ULONG val = 0;
                if (HidP_GetUsageValue(type, 0x85, v.LinkCollection, u, &val, pp, buf, len) != HIDP_STATUS_SUCCESS || !val) continue;
                charging |= u == 0x44;
                discharging |= u == 0x45;
                full |= u == 0x46;
                ac |= u == 0xD0;
            }
        }
    }
    s.full = full;
    s.charging = charging || full || (ac && !discharging);
}

}  // namespace

void PollGenericHid(PollContext& ctx) {
    // Drawing tablets and pen displays (any collection on the Digitizers page 0D) are never read:
    // polling one for a battery report flipped the Y axis of an XP-Pen Deco Fun S (issue #232).
    std::vector<std::pair<USHORT, USHORT>> digitizers;
    for (const auto& c : ctx.colls)
        if (c.page() == 0x0D) digitizers.push_back({ c.vid, c.pid });
    for (const auto& c : ctx.colls) {
        if (ctx.IsClaimed(c.vid, c.pid)) continue;
        if (c.page() == 0x84 || c.page() == 0x85) continue;  // UPS / power supplies
        if (std::find(digitizers.begin(), digitizers.end(), std::make_pair(c.vid, c.pid)) != digitizers.end()) continue;
        if (!c.caps.NumberFeatureValueCaps && !c.caps.NumberInputValueCaps) continue;
        // Same physical device already shown with Windows' Bluetooth level (its HID field can read 0).
        if (!ctx.btContainers.empty() && ctx.btContainers.count(ContainerOf(c.path))) continue;
        HANDLE h = CreateFileW(c.path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        PHIDP_PREPARSED_DATA pp;
        if (!HidD_GetPreparsedData(h, &pp)) { CloseHandle(h); continue; }

        int pct = -1;
        DeviceStatus s;
        for (HIDP_REPORT_TYPE type : { HidP_Feature, HidP_Input }) {
            USHORT n = type == HidP_Feature ? c.caps.NumberFeatureValueCaps : c.caps.NumberInputValueCaps;
            USHORT len = type == HidP_Feature ? c.featLen() : c.inLen();
            if (!n || !len) continue;
            std::vector<HIDP_VALUE_CAPS> vc(n);
            if (HidP_GetValueCaps(type, vc.data(), &n, pp) != HIDP_STATUS_SUCCESS) continue;
            for (USHORT i = 0; i < n && pct < 0; i++) {
                const auto& v = vc[i];
                USAGE u = v.IsRange ? v.Range.UsageMin : v.NotRange.Usage;
                if (!IsBatteryUsage(v.UsagePage, u)) continue;
                std::vector<BYTE> buf(len, 0);
                buf[0] = v.ReportID;
                BOOL got = type == HidP_Feature ? HidD_GetFeature(h, buf.data(), len) : HidD_GetInputReport(h, buf.data(), len);
                if (!got) continue;
                ULONG val = 0;
                if (HidP_GetUsageValue(type, v.UsagePage, v.LinkCollection, u, &val, pp, (PCHAR)buf.data(), len) != HIDP_STATUS_SUCCESS)
                    continue;
                // Apple devices (Magic Trackpad / Mouse / Keyboard) report a plain percentage while
                // declaring a 0-255 range; Linux handles them with HID_BATTERY_QUIRK_PERCENT.
                bool percentQuirk = c.vid == 0x05AC && val <= 100;
                if (percentQuirk) pct = (int)val;
                else if (v.LogicalMax > v.LogicalMin) pct = Clamp100((int)(((LONG)val - v.LogicalMin) * 100 / (v.LogicalMax - v.LogicalMin)));
                else if (val <= 100) pct = (int)val;
                if (pct >= 0) ReadHidCharge(type, pp, buf, s);
            }
            if (pct >= 0) break;
        }
        HidD_FreePreparsedData(pp);
        CloseHandle(h);
        if (pct < 0) continue;
        s.name = HidProduct(c);
        if (s.name.empty()) s.name = L"Wireless device";
        s.key = L"hid:" + Hex4(c.vid) + L":" + Hex4(c.pid);
        s.via = L"HID";
        s.kind = KindFromCollections(ctx.colls, c.vid, c.pid);
        if (s.kind == DeviceKind::Other) s.kind = GuessKind(s.name);
        s.percent = battery_sanity::GenericLevel(pct, s.charging);  // a declared but unused field reads 0
        ctx.Add(s, c.vid, c.pid);
    }
}

void PollBluetooth(PollContext& ctx) {
    HDEVINFO di = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (di == INVALID_HANDLE_VALUE) return;

    struct Found { int pct; std::wstring name; bool connected; };
    std::map<std::wstring, std::wstring> containerName;  // container id -> name of the main BT device node
    std::map<std::wstring, UINT32> containerCod;         // container id -> class of device
    std::map<std::wstring, std::wstring> containerCat;   // container id -> device container category
    std::map<std::wstring, bool> containerConn;          // container id -> main BT device node connected
    std::map<std::wstring, UINT64> containerAddr;        // container id -> Bluetooth address
    std::map<std::wstring, UINT64> connectedClassicAddr; // connected BTHENUM Classic device only
    std::map<std::wstring, Found> battery;
    SP_DEVINFO_DATA dd{ sizeof(dd) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(di, i, &dd); i++) {
        wchar_t inst[512];
        if (!SetupDiGetDeviceInstanceIdW(di, &dd, inst, 512, nullptr)) continue;
        if (wcsncmp(inst, L"BTHENUM\\", 8) && wcsncmp(inst, L"BTHLE\\", 6) && wcsncmp(inst, L"BTHLEDEVICE\\", 12)) continue;

        GUID container{};
        DEVPROPTYPE t;
        std::wstring cid = inst;
        if (SetupDiGetDevicePropertyW(di, &dd, &DEVPKEY_Device_ContainerId, &t, (PBYTE)&container, sizeof(container), nullptr, 0)) {
            wchar_t g[64];
            StringFromGUID2(container, g, 64);
            cid = g;
        }
        std::wstring name = StrProp(di, &dd, DEVPKEY_Device_FriendlyName);
        if (name.empty()) name = StrProp(di, &dd, DEVPKEY_Device_DeviceDesc);
        if (!wcsncmp(inst, L"BTHENUM\\DEV_", 12) || !wcsncmp(inst, L"BTHLE\\DEV_", 10)) {
            containerName[cid] = name;
            if (UINT64 addr = BtAddress(inst)) containerAddr[cid] = addr;
            UINT32 cod = 0;
            if (SetupDiGetDevicePropertyW(di, &dd, &kClassOfDevice, &t, (PBYTE)&cod, sizeof(cod), nullptr, 0) && t == DEVPROP_TYPE_UINT32)
                containerCod[cid] = cod;
            std::wstring cat = FirstStringProp(di, &dd, DEVPKEY_DeviceContainer_Category);
            if (!cat.empty()) containerCat[cid] = cat;
            DEVPROP_BOOLEAN conn;
            if (SetupDiGetDevicePropertyW(di, &dd, &kIsConnected, &t, (PBYTE)&conn, sizeof(conn), nullptr, 0) &&
                t == DEVPROP_TYPE_BOOLEAN) {
                // Classic and LE nodes can share one container. Keep it connected when
                // either transport is active, regardless of device enumeration order.
                containerConn[cid] = MergeConnectedState(containerConn[cid], conn != DEVPROP_FALSE);
                if (conn != DEVPROP_FALSE && !wcsncmp(inst, L"BTHENUM\\DEV_", 12))
                    if (UINT64 classic = BtAddress(inst)) connectedClassicAddr[cid] = classic;
            }
        }

        BYTE pct = 0;
        if (!SetupDiGetDevicePropertyW(di, &dd, &kBtBattery, &t, &pct, sizeof(pct), nullptr, 0) || t != DEVPROP_TYPE_BYTE) continue;
        // The service node's own connected flag is only a fallback: headphones keep their level on the
        // Hands-Free node, which reads as disconnected while audio runs over A2DP. The main device node
        // decides below when there is one.
        DEVPROP_BOOLEAN conn = DEVPROP_TRUE;
        if (!SetupDiGetDevicePropertyW(di, &dd, &kIsConnected, &t, (PBYTE)&conn, sizeof(conn), nullptr, 0) ||
            t != DEVPROP_TYPE_BOOLEAN)
            conn = DEVPROP_TRUE;
        ULONG st = 0, prob = 0;
        if (CM_Get_DevNode_Status(&st, &prob, dd.DevInst, 0) == CR_SUCCESS && (st & DN_HAS_PROBLEM)) continue;
        if (pct > 100) continue;
        auto prev = battery.find(cid);
        if (prev != battery.end() && prev->second.connected && conn == DEVPROP_FALSE) continue;  // prefer a live node
        battery[cid] = { pct, StripServiceSuffix(name), conn != DEVPROP_FALSE };
    }
    SetupDiDestroyDeviceInfoList(di);

    // Physical devices a driver above already reported over a HID interface on the Bluetooth link
    // itself (e.g. Logitech HID++ names the LIFT "Logitech LIFT VERTICAL ERGONOMIC MOUSE" while
    // Bluetooth calls it "LIFT", so the name check below misses it).
    std::set<std::wstring> reported;
    std::map<std::wstring, std::pair<USHORT, USHORT>> hidIds;  // container id -> HID vid/pid on that device
    for (const auto& c : ctx.colls) {
        std::wstring cont = HidContainer(c.path);
        hidIds[cont] = { c.vid, c.pid };
        if (ctx.IsClaimed(c.vid, c.pid)) reported.insert(cont);
    }

    std::vector<std::uint64_t> connectedHuawei;
    for (const auto& [cid, classic] : connectedClassicAddr) {
        auto it = containerName.find(cid);
        if (it != containerName.end() && HuaweiFreeBudsName(it->second)) connectedHuawei.push_back(classic);
    }
    KeepHuaweiFreeBuds(connectedHuawei);

    bool watching = false, waited = false;
    for (auto& [cid, f] : battery) {
        if (reported.count(cid)) continue;
        auto mc = containerConn.find(cid);
        bool online = mc != containerConn.end() ? mc->second : f.connected;
        DeviceStatus s;
        s.key = L"bt:" + cid;
        auto it = containerName.find(cid);
        s.name = (it != containerName.end() && !it->second.empty()) ? it->second : f.name;
        if (s.name.empty()) s.name = L"Bluetooth device";
        // Bluetooth entries use the Windows container ID (s.key), never the display name.
        // Two Xbox controllers may both be named "Xbox Wireless Controller".
        // Preserve the name fallback for devices already reported by non-Bluetooth drivers.
        if (IsDuplicateBluetoothDevice(s, ctx.out)) continue;
        s.via = L"Bluetooth";
        s.connected = online;
        s.percent = battery_sanity::GenericLevel(f.pct, false);  // Windows reports 0 for a level it never got
        auto cod = containerCod.find(cid);
        s.kind = cod != containerCod.end() ? KindFromClassOfDevice(cod->second) : DeviceKind::Other;
        if (s.kind == DeviceKind::Other) {
            auto cat = containerCat.find(cid);
            if (cat != containerCat.end()) s.kind = KindFromCategory(cat->second);
        }
        // Bluetooth LE devices have no class of device; their HID collections tell a mouse from a keyboard.
        auto ids = hidIds.find(cid);
        if (ids != hidIds.end()) s.vid = ids->second.first;
        if (s.kind == DeviceKind::Other && ids != hidIds.end()) s.kind = KindFromBleIds(ids->second.first, ids->second.second);
        if (s.kind == DeviceKind::Other && ids != hidIds.end()) s.kind = KindFromCollections(ctx.colls, ids->second.first, ids->second.second);
        if (s.kind == DeviceKind::Mouse && ids != hidIds.end()) {
            // A mouse collection next to two keyboard collections is a keyboard, not a mouse.
            DeviceKind strong = KindFromDuplicateKeyboardCollections(ctx.colls, ids->second.first, ids->second.second);
            if (strong != DeviceKind::Other) s.kind = strong;
        }
        if (s.kind == DeviceKind::Other) s.kind = GuessKind(s.name);
        auto addr = containerAddr.find(cid);
        auto classic = connectedClassicAddr.find(cid);
        const bool huawei = online && classic != connectedClassicAddr.end() &&
                            ReadHuaweiFreeBuds(classic->second, s);
        if (!huawei && s.kind == DeviceKind::Headset && addr != containerAddr.end()) {
            // The passive BLE watcher starts with the first Bluetooth headset and keeps running. Right
            // after it starts, wait once (up to 3 s) for broadcasts, which come about every 1-2 s.
            bool justStarted = false;
            if (!watching) {
                watching = true;
                justStarted = EnsureBleWatcher();
            }
            FastPairBattery b;
            bool got = FastPairLookup(addr->second, b);
            for (int i = 0; !got && justStarted && !waited && i < 15; i++) {
                Sleep(200);
                got = FastPairLookup(addr->second, b);
            }
            waited |= justStarted;
            if (got) ApplyFastPair(s, b);
        }
        {
            // Marshall Major IV announces itself as "MAJOR IV" (PR #3297): a proper name and a headset icon.
            std::wstring n = s.name;
            for (auto& ch : n) ch = (wchar_t)towlower(ch);
            if (n == L"major iv" || n == L"marshall major iv" || n == L"major 4" || n == L"marshall major 4") {
                s.name = L"Marshall Major IV";
                s.kind = DeviceKind::Headset;
            }
        }
        s.btContainer = cid;
        ctx.out.push_back(s);
        ctx.btContainers.insert(cid);
    }
}

namespace {

bool IsBluetoothHid(const std::wstring& path) {
    std::wstring p = path;
    for (auto& ch : p) ch = (wchar_t)towlower(ch);
    return p.find(L"{00001124-0000-1000-8000-00805f9b34fb}") != std::wstring::npos ||
           p.find(L"{00001812-0000-1000-8000-00805f9b34fb}") != std::wstring::npos;
}

// The path hash the PlayStation and Switch Pro drivers put at the end of their keys.
std::wstring PathHash(const std::wstring& path) {
    UINT h = 2166136261u;
    for (wchar_t ch : path) { h ^= ch; h *= 16777619u; }
    return std::to_wstring(h);
}

bool NotBluetoothVia(const std::wstring& via) {
    std::wstring v = via;
    for (auto& ch : v) ch = (wchar_t)towlower(ch);
    for (const wchar_t* w : { L"2.4", L"usb", L"receiver", L"dongle", L"adapter" })
        if (v.find(w) != std::wstring::npos) return true;
    return false;
}

}  // namespace

// For "Disconnect idle Bluetooth controllers": links each listed game controller to the Bluetooth
// gamepad collection it is read from, by the HID path hash in its key (PlayStation, Switch Pro), else
// by vendor id when exactly one listed controller and one Bluetooth controller share it (Xbox pads via
// Windows.Gaming.Input, 8BitDo, ...). Anything ambiguous stays untagged and is never disconnected.
void TagBluetoothControllers(PollContext& ctx) {
    struct Pad { std::wstring container, hash; USHORT vid; };
    std::vector<Pad> pads;
    for (const auto& c : ctx.colls) {
        if (c.page() != 0x01 || (c.usage() != 0x04 && c.usage() != 0x05) || !IsBluetoothHid(c.path)) continue;
        std::wstring cont = ContainerOf(c.path);
        if (!cont.empty()) pads.push_back({ cont, PathHash(c.path), c.vid });
    }
    if (pads.empty()) return;
    std::set<std::wstring> used;
    for (const auto& s : ctx.out)
        if (!s.btContainer.empty()) used.insert(s.btContainer);
    auto untagged = [&](const DeviceStatus& s) {
        return s.kind == DeviceKind::Gamepad && s.connected && !s.unsupported && s.btContainer.empty() && !NotBluetoothVia(s.via);
    };
    for (auto& s : ctx.out) {
        if (!untagged(s)) continue;
        size_t colon = s.key.rfind(L':');
        if (colon == std::wstring::npos) continue;
        std::wstring tail = s.key.substr(colon + 1);
        for (const auto& p : pads)
            if (p.hash == tail && !used.count(p.container)) {
                s.btContainer = p.container;
                used.insert(p.container);
                break;
            }
    }
    for (auto& s : ctx.out) {
        if (!untagged(s) || !s.vid) continue;
        int listed = 0;
        for (const auto& o : ctx.out) listed += untagged(o) && o.vid == s.vid;
        std::set<std::wstring> conts;
        for (const auto& p : pads)
            if (p.vid == s.vid && !used.count(p.container)) conts.insert(p.container);
        if (listed != 1 || conts.size() != 1) continue;
        s.btContainer = *conts.begin();
        used.insert(s.btContainer);
    }
}
