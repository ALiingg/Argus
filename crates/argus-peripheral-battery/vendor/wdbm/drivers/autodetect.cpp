// Auto-detect: reads devices no vendor driver knows when one of their HID collections has exactly
// the layout of a protocol family that several vendors share. It runs after every vendor driver and
// after the standard HID battery check, so a dedicated driver or a standard battery report always
// wins, and it uses the family's battery reader from the driver that owns it (family_readers.h).
//
// Families (exact collection layout -> query):
//   Compx          FF02:0002, 17-byte in/out   -> report 08 link + battery, checksummed (kysona.cpp)
//   Raigor         FFB5:0001, 8-byte in/out    -> report B5 status page (raigor.cpp)
//   Nordic status  FFA0:0001, feature only     -> feature 05 command 15 (sprime.cpp, Ninjutso)
//   BLK            FF90:0001, 64/65-byte in/out, no feature -> report 55 command 65 (mchose_v9pro.cpp,
//                  aula_headset.cpp)
//   Airoha RACE    FF13:0001, 62-byte in/out  -> RACE get battery (endorfy.cpp, AKG, Audeze, Turtle Beach)
//   EVision        FF1C:0092, 64-byte in/out  -> report 04 type 1A battery with echoed id (endorfy.cpp,
//                  ATK, VGN, Redragon, Ajazz, AULA keyboards)
//   XIBERIA        FF90/FF82:0001, 64-byte in/out, VID 36F9 only -> 55 65 00, then 55 10 01 (headset_chips.cpp)
//   NuPhy          0001:0000, 65-byte in/out, VID 19F5 only -> report 0 55 05 00 21 01 20 (nuphy.cpp)
//   Launcher       FF0A:0001, 65-byte in/out    -> Darmoshark frame 41 00 81 01, Keychron 4K fallback
//   CBMouse        FF02:0000, 33-byte in/out    -> report 0 30 00 01, then 0 10 (aula.cpp)
//   ATK Holtek     FF10:0001, 65/65, feature 9  -> feature 0 command 82 GetConfigData (atk_bitmouse.cpp)
//   ICARUS         FFB2:0001, 64-byte in/out    -> SetOutputAndRead 06 05 (pressplay_icarus.cpp)
//   Sinowealth     FF00:0001 iface 1, feature 8 only -> feature 05 commands 80/90 (sinowealth_receiver.cpp)
//   ATK BitMouse   FF05:0001, 64-byte in/out    -> report 08 command 07 level, 0F charging (atk_bitmouse.cpp)
//   Semico         FF02:0002 iface 0, 65-byte in/out -> report 0 AA 55 CC 33 0E status (semico.cpp)
//   Telink         008C:0001, 33/33 in/out, 1001-byte feature -> feature 51 command 06 (machenike.cpp,
//                  Keychron 1K, Darmoshark)
//   YJX mouse      FF01:0010, 65-byte in/out   -> report 0 55 30 A5 frame (mchose_g3.cpp, AJAZZ AJ139,
//                  VGN Yongjiaxin)
//   DriverCore     FFFF:0000, 65-byte feature only -> feature 0 command 83 (lamzu.cpp, Glorious, WLMouse,
//                  Arbiter, Hitscan, G-Wolves; Rongyuan's FFFF:0002 is a different protocol)
// Device requests that showed these layouts on ids no driver lists: 3738:00B0 (Compx), 32C2:0018
// (Raigor), 1915:AE8C (Nordic status).
//
// Every query is a read, but a device of another protocol could still take a foreign frame badly,
// so the pass is narrow on purpose:
//   * only products no driver claimed and no other entry shows (Bluetooth, a second id);
//   * only exact layouts, never "a vendor page of at least N bytes";
//   * never a product whose name says bootloader or firmware updater (autodetect_policy.h);
//   * never a product a driver already looked up this poll, even without an answer (PollContext::lookedUp);
//   * Compx and Semico skip products their vendor's software assigns to another protocol
//     (kysona_not_compx.h);
//   * a product that never answered is asked less and less often, and one that answered a family is
//     asked with that family only (autodetect::Memory, kept in %LOCALAPPDATA%\WirelessBattery\autodetect2.tsv).
#include "drivers.h"
#include "autodetect_policy.h"
#include "family_readers.h"
#include "headset_chips.h"
#include "kysona_not_compx.h"

#include <atomic>
#include <cstring>
#include <cwctype>
#include <ctime>
#include <set>
#include <vector>

namespace {

bool IsCompxLayout(const HidColl& c) {
    return c.page() == 0xFF02 && c.usage() == 0x0002 && c.inLen() == 17 && c.outLen() == 17;
}

bool IsRaigorLayout(const HidColl& c) {
    return c.page() == 0xFFB5 && c.usage() == 0x0001 && c.inLen() == 8 && c.outLen() == 8;
}

bool IsNordicStatusLayout(const HidColl& c) {
    return c.page() == 0xFFA0 && c.usage() == 0x0001 && c.inLen() == 0 && c.outLen() == 0 && c.featLen() == 74;
}

bool IsBlkLayout(const HidColl& c) {
    return c.page() == 0xFF90 && c.usage() == 0x0001 && c.inLen() == c.outLen() &&
           (c.inLen() == 64 || c.inLen() == 65) && c.featLen() == 0;
}

bool IsRaceLayout(const HidColl& c) {
    return c.page() == 0xFF13 && c.usage() == 0x0001 && c.inLen() == 62 && c.outLen() == 62;
}

// XIBERIA receivers expose FF90:0001 or FF82:0001 64/64. BLK skips vendor 36F9 (BlkSkipsOther), so BLK and
// XIBERIA never read each other's hardware when the XIBERIA dongle reports VID 36F9.
bool IsXiberiaLayout(const HidColl& c) {
    return c.vid == 0x36F9 && (c.page() == 0xFF90 || c.page() == 0xFF82) && c.usage() == 0x0001 &&
           c.inLen() == 64 && c.outLen() == 64;
}

bool IsNuphyLayout(const HidColl& c) {
    return c.vid == 0x19F5 && c.page() == 0x0001 && c.usage() == 0x0000 && c.inLen() == 65 && c.outLen() == 65 &&
           c.featLen() == 0;
}

bool IsLauncherLayout(const HidColl& c) {
    return c.page() == 0xFF0A && c.usage() == 0x0001 && c.inLen() == 65 && c.outLen() == 65;
}

bool IsCbmouseLayout(const HidColl& c) {
    return c.page() == 0xFF02 && c.usage() == 0x0000 && c.inLen() == 33 && c.outLen() == 33;
}

bool IsHoltekLayout(const HidColl& c) {
    return c.page() == 0xFF10 && c.usage() == 0x0001 && c.inLen() == 65 && c.outLen() == 65 && c.featLen() == 9;
}

bool IsIcarusLayout(const HidColl& c) {
    return c.page() == 0xFFB2 && c.usage() == 0x0001 && c.inLen() == 64 && c.outLen() == 64;
}

bool IsSinowealthLayout(const HidColl& c) {
    return c.iface == 1 && c.page() == 0xFF00 && c.usage() == 0x0001 && c.featLen() == 8 && c.inLen() == 0 &&
           c.outLen() == 0;
}

bool IsBitmouseLayout(const HidColl& c) {
    return c.page() == 0xFF05 && c.usage() == 0x0001 && c.inLen() == 64 && c.outLen() == 64;
}

bool IsSemicoLayout(const HidColl& c) {
    return c.iface == 0 && c.page() == 0xFF02 && c.usage() == 0x0002 && c.inLen() == 65 && c.outLen() == 65;
}

bool IsTelinkLayout(const HidColl& c) {
    return c.page() == 0x008C && c.usage() == 0x0001 && c.inLen() == 33 && c.outLen() == 33 && c.featLen() == 1001;
}

bool IsYjxLayout(const HidColl& c) {
    return c.page() == 0xFF01 && c.usage() == 0x0010 && c.inLen() == 65 && c.outLen() == 65;
}

bool IsEvisionLayout(const HidColl& c) {
    return c.page() == 0xFF1C && c.usage() == 0x0092 && c.inLen() == 64 && c.outLen() == 64;
}

bool IsDriverCoreLayout(const HidColl& c) {
    return c.page() == 0xFFFF && c.usage() == 0x0000 && c.inLen() == 0 && c.outLen() == 0 && c.featLen() == 65;
}

// Alienware and HyperX put their own protocols on the same Airoha layout (alienware.cpp, hyperx.cpp).
bool RaceIsOtherVendor(uint16_t vid, uint16_t) { return vid == 0x413C || vid == 0x03F0 || vid == 0x0951; }

bool ReadCompx(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    if (!device.Open(collection)) return false;
    std::vector<BYTE> reply;
    bool answered = false;
    if (KysonaQuery(device, 0x03, reply)) {
        answered = true;
        status.connected = reply[6] != 0;
    }
    if ((!answered || status.connected) && KysonaQuery(device, 0x04, reply)) {
        answered = true;
        status.connected = true;
        if (reply[6] <= 100) status.percent = reply[6];
        status.charging = reply[7] != 0;
        status.millivolts = (reply[8] << 8) | reply[9];
    } else if (answered && status.connected) {
        status.asleep = true;  // the receiver says online, the mouse did not answer: keep the last value
    }
    return answered;
}

bool ReadRaigor(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    int percent = -1;
    if (!device.Open(collection) || !RaigorQueryBattery(device, percent)) return false;
    status.percent = percent;
    return true;
}

bool ReadNordicStatus(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    return device.OpenFeatureOnly(collection) && NordicStatusRead(device, false, status);
}

bool ReadBlk(const HidColl& collection, DeviceStatus& status) {
    BlkReading reading = BlkQuery(collection);
    if (!reading.answered) return false;
    if (reading.off) {
        status.asleep = true;  // the dongle answered, the headset is off or asleep
    } else {
        status.percent = reading.percent;
        status.charging = reading.charging;
        status.full = reading.full;
    }
    return true;
}

bool ReadRace(const HidColl& collection, DeviceStatus& status) {
    const int level = RaceReadLevel(collection);
    if (level < 0) return false;
    status.percent = level;  // RACE carries no charging flag
    return true;
}

bool ReadXiberia(const HidColl& collection, DeviceStatus& status) {
    int percent = -1;
    bool charging = false;
    if (!XiberiaQueryBattery(collection, percent, charging)) return false;
    status.percent = percent;
    status.charging = charging;  // unknown for this protocol; reported as not charging
    return true;
}

bool ReadNuphy(const HidColl& collection, DeviceStatus& status) {
    int percent = -1;
    bool charging = false;
    if (!NuphyQueryBattery(collection, percent, charging)) return false;
    status.percent = percent;
    status.charging = charging;
    return true;
}

bool ReadLauncher(const HidColl& collection, DeviceStatus& status) {
    int percent = -1;
    bool charging = false;
    if (!LauncherReadBattery(collection, percent, charging)) return false;
    status.percent = percent;
    status.charging = charging;
    return true;
}

bool ReadCbmouse(const HidColl& collection, DeviceStatus& status) {
    int percent = -1;
    bool charging = false;
    if (!CbmouseReadBattery(collection, percent, charging)) return false;
    status.percent = percent;
    status.charging = charging;
    return true;
}

bool ReadHoltek(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    return device.Open(collection) && HoltekQueryBattery(device, status);
}

bool ReadIcarus(const HidColl& collection, DeviceStatus& status) {
    int percent = -1;
    if (!IcarusQueryBattery(collection, percent)) return false;
    status.percent = percent;
    return true;
}

bool ReadSinowealth(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    return device.OpenFeatureOnly(collection) && SinowealthQuery(device, status);
}

bool ReadBitmouse(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    if (!device.Open(collection)) return false;
    const int level = BitmouseQuery(device, 0x07);
    if (level < 1 || level > 100) return false;
    status.percent = level;
    status.charging = BitmouseQuery(device, 0x0F) == 1;
    return true;
}

bool ReadSemico(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    return device.Open(collection) && SemicoQuery(device, status);
}

bool ReadTelink(const HidColl& collection, DeviceStatus& status) {
    return TelinkStatusRead(collection, collection.vid, status);
}

bool ReadYjx(const HidColl& collection, DeviceStatus& status) {
    int percent = -1;
    bool charging = false;
    if (!MchoseG3Query(collection, percent, charging)) return false;
    status.percent = percent;
    status.charging = charging;
    return true;
}

bool ReadEvision(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    return device.Open(collection) && EvisionReadBattery(device, status);
}

bool ReadDriverCore(const HidColl& collection, DeviceStatus& status) {
    HidDev device;
    int percent = -1;
    bool charging = false;
    if (!device.OpenFeatureOnly(collection) || !DriverCoreRead(device, percent, charging)) return false;
    status.connected = percent > 0;  // 0 = a dongle without its mouse
    if (percent > 0) status.percent = percent;
    status.charging = charging;
    return true;
}

// Products the vendors assign to another protocol (kysona_not_compx.h): Compx and Semico skip them.
bool ExcludedFromAutoDetect(uint16_t vid, uint16_t pid) { return kysona::IsNotCompx(vid, pid); }

// XIBERIA headsets share FF90:0001 with BLK but answer the same 55 65 frame with the level in another
// byte, so BLK must never read them. 10D6 dongles either never answer 55 65 (4801/4802) or are already
// polled by hub_5565_headsets.cpp (0016/B011).
bool BlkSkipsOther(uint16_t vid, uint16_t pid) {
    return vid == 0x36F9 || (vid == 0x10D6 && (pid == 0x4801 || pid == 0x4802 || pid == 0x0016 || pid == 0xB011));
}

// CHERRY and Akko put a checksum in the EVision frame's id bytes, and the AULA X9 needs a START/END
// transaction, so the EVision reader never gets their ids.
bool EvisionSkipsOther(uint16_t vid, uint16_t pid) {
    return vid == 0x046A || vid == 0x38EE || (vid == 0x320F && pid == 0x22A0);
}

struct FamilySpec {
    const wchar_t* label;    // tooltip: "Auto-detected (<label> protocol)"
    const char* name;        // in the device key and in autodetect2.tsv
    DeviceKind defaultKind;  // when the collections do not tell
    bool (*matches)(const HidColl&);
    bool (*read)(const HidColl&, DeviceStatus&);
    bool (*vendorAssignsOther)(uint16_t, uint16_t);  // the vendor's own software names another protocol
};

// EVision receivers are asked at most every 10 minutes by atk_keyboard.cpp so a sleeping keyboard is not
// woken; the same pacing applies here.
int MinAskIntervalSeconds(const FamilySpec& spec) { return std::strcmp(spec.name, "evision") == 0 ? 600 : 0; }

// Order matters where two families share a page and usage; the VID gates keep them apart.
const std::vector<FamilySpec> kFamilies = {
    { L"Compx", "compx", DeviceKind::Mouse, IsCompxLayout, ReadCompx, ExcludedFromAutoDetect },
    { L"ATK BitMouse", "bitmouse", DeviceKind::Mouse, IsBitmouseLayout, ReadBitmouse, nullptr },
    { L"Semico", "semico", DeviceKind::Keyboard, IsSemicoLayout, ReadSemico, ExcludedFromAutoDetect },
    { L"Telink", "telink", DeviceKind::Mouse, IsTelinkLayout, ReadTelink, nullptr },
    { L"Sinowealth", "sinowealth", DeviceKind::Mouse, IsSinowealthLayout, ReadSinowealth, nullptr },
    { L"EVision", "evision", DeviceKind::Keyboard, IsEvisionLayout, ReadEvision, EvisionSkipsOther },
    { L"NuPhy", "nuphy", DeviceKind::Keyboard, IsNuphyLayout, ReadNuphy, nullptr },
    { L"Launcher", "launcher", DeviceKind::Mouse, IsLauncherLayout, ReadLauncher, nullptr },
    { L"ICARUS", "icarus", DeviceKind::Mouse, IsIcarusLayout, ReadIcarus, nullptr },
    { L"CBMouse", "cbmouse", DeviceKind::Mouse, IsCbmouseLayout, ReadCbmouse, nullptr },
    { L"BLK", "blk", DeviceKind::Headset, IsBlkLayout, ReadBlk, BlkSkipsOther },
    { L"XIBERIA", "xiberia", DeviceKind::Headset, IsXiberiaLayout, ReadXiberia, nullptr },
    { L"Airoha RACE", "race", DeviceKind::Headset, IsRaceLayout, ReadRace, RaceIsOtherVendor },
    { L"Raigor", "raigor", DeviceKind::Mouse, IsRaigorLayout, ReadRaigor, nullptr },
    { L"DriverCore", "drivercore", DeviceKind::Mouse, IsDriverCoreLayout, ReadDriverCore, nullptr },
    { L"Nordic status", "nordic", DeviceKind::Mouse, IsNordicStatusLayout, ReadNordicStatus, nullptr },
    { L"YJX", "yjx", DeviceKind::Mouse, IsYjxLayout, ReadYjx, nullptr },
    { L"ATK Holtek", "holtek", DeviceKind::Mouse, IsHoltekLayout, ReadHoltek, nullptr },
};

std::wstring MemoryPath() {
    wchar_t appdata[MAX_PATH] = {};
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", appdata, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    std::wstring folder = std::wstring(appdata) + L"\\WirelessBattery";
    CreateDirectoryW(folder.c_str(), nullptr);
    return folder + L"\\autodetect2.tsv";
}

void LoadMemory(autodetect::Memory& memory) {
    std::wstring path = MemoryPath();
    if (path.empty()) return;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    std::string text;
    char buffer[4096];
    DWORD bytesRead = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &bytesRead, nullptr) && bytesRead) text.append(buffer, bytesRead);
    CloseHandle(file);
    memory.Parse(text);
}

void SaveMemory(autodetect::Memory& memory) {
    std::wstring path = MemoryPath();
    if (path.empty()) return;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    const std::string text = memory.Serialize();
    DWORD written = 0;
    WriteFile(file, text.data(), (DWORD)text.size(), &written, nullptr);
    CloseHandle(file);
    memory.Saved();
}

std::atomic<bool> g_autoDetectEnabled{ false };

}  // namespace

// Off by default: the pass sends family queries to devices no driver knows, so the user turns it on
// in the menu ("Try to read unknown devices").
void SetAutoDetectEnabled(bool on) { g_autoDetectEnabled = on; }

void PollAutoDetect(PollContext& ctx) {
    if (!g_autoDetectEnabled) return;
    static autodetect::Memory memory;
    // Last reading per product, so a paced family (EVision) keeps showing it between asks.
    static std::map<std::pair<USHORT, USHORT>, DeviceStatus> lastStatus;
    // A product that answered levellessly belongs to that family; no other family may probe it.
    static std::map<std::pair<USHORT, USHORT>, const FamilySpec*> pinned;
    static bool loaded = false;
    if (!loaded) {
        LoadMemory(memory);
        loaded = true;
    }
    const uint64_t now = (uint64_t)std::time(nullptr);
    // Products a driver already queried this poll (even without an answer) are left alone.
    const std::set<std::pair<USHORT, USHORT>> vendorLookedUp = ctx.lookedUp;

    // A product that vanished and came back (replug): its pacing restarts; misses, back-off and its pinned
    // family stay.
    std::set<std::pair<USHORT, USHORT>> present;
    for (const auto& c : ctx.colls) present.insert({ c.vid, c.pid });
    memory.ResetAskTimeForAbsent(present);
    for (auto entry = lastStatus.begin(); entry != lastStatus.end();)
        entry = present.count(entry->first) ? std::next(entry) : lastStatus.erase(entry);

    // In-memory checks first: most polls have no unclaimed product with a family layout, and then the
    // pass costs no device or container lookup at all.
    std::vector<const HidColl*> candidates;  // first collection of each such product
    std::set<std::pair<USHORT, USHORT>> seen;
    for (const auto& c : ctx.colls) {
        if (ctx.IsClaimed(c.vid, c.pid) || autodetect::NeverProbe(c.vid, c.pid) || vendorLookedUp.count({ c.vid, c.pid }) ||
            !seen.insert({ c.vid, c.pid }).second)
            continue;
        for (const FamilySpec& spec : kFamilies) {
            if (spec.vendorAssignsOther && spec.vendorAssignsOther(c.vid, c.pid)) continue;
            if (!memory.ShouldTry(autodetect::Key(spec.name, c.vid, c.pid), now)) continue;
            if (!ctx.Find(c.vid, c.pid, spec.matches).empty()) {
                candidates.push_back(&c);
                break;
            }
        }
    }
    if (candidates.empty()) return;

    std::set<std::wstring> reported;  // physical devices another entry already shows
    for (const auto& c : ctx.colls)
        if (ctx.IsClaimed(c.vid, c.pid)) reported.insert(HidContainer(c.path));

    for (const HidColl* first : candidates) {
        const USHORT vid = first->vid, pid = first->pid;
        const std::wstring container = HidContainer(first->path);
        if (ctx.btContainers.count(container) || reported.count(container)) continue;
        std::wstring name;  // not every collection carries the product string
        for (const auto& other : ctx.colls)
            if (name.empty() && other.vid == vid && other.pid == pid) name = HidProduct(other);
        if (autodetect::LooksLikeBootloader(name)) continue;

        const FamilySpec* known = nullptr;  // the family this product answered before
        for (const FamilySpec& spec : kFamilies)
            if (memory.Confirmed(autodetect::Key(spec.name, vid, pid)) &&
                (!spec.vendorAssignsOther || !spec.vendorAssignsOther(vid, pid)))
                known = &spec;
        const FamilySpec* pinnedFamily = nullptr;  // a levelless answer keeps other families out
        auto pin = pinned.find({ vid, pid });
        if (pin != pinned.end()) pinnedFamily = pin->second;

        // Exact layout only: a vendor page with other report lengths may belong to another protocol, and a
        // wrong frame can keep a device awake (issue #191).
        const FamilySpec* used = nullptr;
        DeviceStatus answeredStatus;  // one per family: a reader may leave fields set when it fails
        for (const FamilySpec& spec : kFamilies) {
            if (known && known != &spec) continue;
            if (pinnedFamily && pinnedFamily != &spec) continue;
            if (spec.vendorAssignsOther && spec.vendorAssignsOther(vid, pid)) continue;
            auto matching = ctx.Find(vid, pid, spec.matches);
            if (matching.empty()) continue;
            const std::string key = autodetect::Key(spec.name, vid, pid);
            if (!memory.ShouldTry(key, now)) continue;
            const int interval = MinAskIntervalSeconds(spec);
            if (interval > 0 && memory.AskedRecently(key, now, (uint64_t)interval)) {
                auto cached = lastStatus.find({ vid, pid });
                if (cached != lastStatus.end()) ctx.Add(cached->second, vid, pid);  // no dimming between asks
                else if (known) ctx.Claim(vid, pid);  // keep the dimmed entry out of the unsupported list
                break;
            }

            DeviceStatus status;
            bool answered = false;
            for (const HidColl* collection : matching)
                if ((answered = spec.read(*collection, status))) break;
            // Only a real level confirms an unconfirmed family. An echo, a 55 0A and a state-0 reply are
            // levelless; something answered, so no other family's frame goes out this poll.
            const bool levelless = !status.connected || status.asleep || status.percent < 1 || status.percent > 100;
            if (answered && !known && levelless) {
                lastStatus.erase({ vid, pid });
                pinned[{ vid, pid }] = &spec;  // only this family may talk to the product from now on
                memory.Record(key, false, now, true);  // a real device that is off must not be lost
                break;
            }
            memory.Record(key, answered, now, pinnedFamily != nullptr);
            if (!answered) {
                lastStatus.erase({ vid, pid });  // a dead device must not show its last level
                if (known) ctx.Claim(vid, pid);  // keep the dimmed entry, keep it out of the unsupported list
            }
            if (answered && !status.connected) {
                lastStatus.erase({ vid, pid });
                ctx.Claim(vid, pid);  // receiver present, device off: the entry dims for graceSec (kysona.cpp, PR #145)
                answered = false;
            }
            if (answered) {
                used = &spec;
                answeredStatus = status;
                break;
            }
        }
        if (!used) continue;
        DeviceStatus status = answeredStatus;

        status.key = L"auto:" + std::wstring(used->name, used->name + std::strlen(used->name)) + L":" + Hex4(vid) + L":" + Hex4(pid);
        std::wstring generic = name;
        for (auto& ch : generic) ch = (wchar_t)std::towlower(ch);
        const bool genericName = name.empty() || generic.find(L"receiver") != std::wstring::npos ||
                                 generic.find(L"dongle") != std::wstring::npos;
        status.name = genericName ? (name.empty() ? L"Wireless device" : name) + L" (" + Hex4(vid) + L":" + Hex4(pid) + L")"
                                  : name;
        status.kind = used->defaultKind == DeviceKind::Mouse ? KindFromCollections(ctx.colls, vid, pid)
                                                             : used->defaultKind;
        if (status.kind == DeviceKind::Other) status.kind = used->defaultKind;
        status.via = L"2.4 GHz receiver";
        status.detail = L"Auto-detected (" + std::wstring(used->label) + L" protocol)";
        status.graceSec = 1800;
        lastStatus[{ vid, pid }] = status;
        ctx.Add(status, vid, pid);
    }
    if (memory.Changed()) SaveMemory(memory);
}
