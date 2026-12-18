#pragma once
// Rules of the auto-detect pass (autodetect.cpp) that need no hardware. Kept free of Win32 so a
// unit test can check them.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>

namespace autodetect {

// Products that never get a family query. Each one is known to misbehave when sent a frame it
// doesn't expect, or is a whole vendor whose devices other drivers already handle carefully:
//   0ECB:20D9         AKG N9 Hybrid Airoha dongle: a mismatched RACE frame locks its HID channel
//                     until a physical replug
//   03F0:0D93         HyperX Cloud Stinger 2 Wireless: bursts of queries knocked the receiver off
//   3554:FA09 / FB40  BY keyboard receivers (kysona.cpp:181): every request wakes the Redragon K673
//                     after it went to sleep (issue #191)
//   1915:AC0B         Sprime bootloader: a battery frame must never reach it
//   054C / 045E / 057E  Sony, Microsoft and Nintendo controllers: report-mode changes broke game input
inline bool NeverProbe(uint16_t vendorId, uint16_t productId) {
    if (vendorId == 0x054C || vendorId == 0x045E || vendorId == 0x057E) return true;
    struct Id { uint16_t vid, pid; };
    static const Id kIds[] = { { 0x0ECB, 0x20D9 }, { 0x03F0, 0x0D93 }, { 0x3554, 0xFA09 }, { 0x3554, 0xFB40 }, { 0x1915, 0xAC0B } };
    for (const Id& id : kIds)
        if (id.vid == vendorId && id.pid == productId) return true;
    return false;
}

// A bootloader or firmware updater must never get a battery query: a frame meant for the running
// firmware can mean "erase" or "jump" to a loader there. Product names that say so are skipped.
inline bool LooksLikeBootloader(const std::wstring& productName) {
    std::wstring lower;
    for (wchar_t character : productName) lower += (wchar_t)std::towlower(character);
    for (const wchar_t* part : { L"boot", L"dfu", L"firmware", L"upgrade", L"updater" })
        if (lower.find(part) != std::wstring::npos) return true;
    // Short words only as whole words: "isp" is also inside "display".
    for (const std::wstring word : { L"isp", L"ota" }) {
        for (size_t position = lower.find(word); position != std::wstring::npos; position = lower.find(word, position + 1)) {
            bool left = position == 0 || !std::iswalnum(lower[position - 1]);
            bool right = position + word.size() >= lower.size() || !std::iswalnum(lower[position + word.size()]);
            if (left && right) return true;
        }
    }
    return false;
}

// One family's query on one product, e.g. "compx:3738:00B0".
inline std::string Key(const char* family, uint16_t vendorId, uint16_t productId) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%s:%04X:%04X", family, vendorId, productId);
    return buffer;
}

// What the pass has learned. Confirmations are kept on disk so an app restart remembers a device's
// family; misses are session-only, so a restart gives a silent device a fresh ramp. A product that
// answered a family once is asked with that family only, on every poll. Others ramp the same way (the
// next two polls, then 5, 10 and 20 minutes); after that, one that never answered is asked once an hour
// and one that answered without a level every 20 minutes, for the rest of the session. A product that
// disappears and comes back (replug) keeps its misses and back-off; only its pacing resets.
class Memory {
public:
    bool ShouldTry(const std::string& key, uint64_t nowSeconds) const {
        auto found = entries_.find(key);
        return found == entries_.end() || found->second.confirmed || nowSeconds >= found->second.nextTrySeconds;
    }

    // True when this family was asked less than `intervalSeconds` ago (per-family pacing).
    bool AskedRecently(const std::string& key, uint64_t nowSeconds, uint64_t intervalSeconds) const {
        auto found = entries_.find(key);
        return found != entries_.end() && found->second.lastAskSeconds != 0 &&
               nowSeconds - found->second.lastAskSeconds < intervalSeconds;
    }

    bool Confirmed(const std::string& key) const {
        auto found = entries_.find(key);
        return found != entries_.end() && found->second.confirmed;
    }

    void Record(const std::string& key, bool answered, uint64_t nowSeconds, bool keepTrying = false) {
        Entry& entry = entries_[key];
        entry.lastAskSeconds = nowSeconds;
        if (entry.confirmed) return;  // known to speak this family, maybe only silent right now
        if (answered) {
            entry = Entry{ true, 0, 0, nowSeconds };
        } else {
            entry.misses++;
            // After the sixth miss an unpinned device is asked once an hour: every frame can wake it (issue
            // #191), and one that never answered is probably not this family's, but a device that was merely off at
            // start must still be found. A product that answered levellessly stays with its family and is
            // asked every 20 minutes.
            const int step = keepTrying ? std::min(entry.misses, 5) : entry.misses;
            entry.nextTrySeconds = nowSeconds + ((!keepTrying && entry.misses >= 6) ? 3600 : DelayAfterMisses(step));
        }
        if (answered) changed_ = true;  // only a confirmation changes the file
    }

    // An absent product keeps its misses and back-off, so a device that resets on a foreign frame cannot
    // restart the cycle; only its pacing (lastAskSeconds) resets.
    void ResetAskTimeForAbsent(const std::set<std::pair<uint16_t, uint16_t>>& present) {
        for (auto& [key, entry] : entries_) {
            const size_t pidColon = key.rfind(':');
            const size_t vidColon = pidColon == std::string::npos ? std::string::npos : key.rfind(':', pidColon - 1);
            if (vidColon == std::string::npos) continue;
            const uint16_t vid = (uint16_t)std::strtoul(key.substr(vidColon + 1, pidColon - vidColon - 1).c_str(), nullptr, 16);
            const uint16_t pid = (uint16_t)std::strtoul(key.substr(pidColon + 1).c_str(), nullptr, 16);
            if (!present.count({ vid, pid })) entry.lastAskSeconds = 0;  // replugged: ask again right away
        }
    }

    static uint64_t DelayAfterMisses(int misses) {
        if (misses <= 2) return 0;
        const int doublings = misses - 3;  // third miss: 5 minutes
        return (uint64_t)300 << doublings;  // 5, 10, 20 minutes
    }

    // Only confirmed families are written: a device asleep during its first tries gets a fresh ramp after
    // an app restart.
    std::string Serialize() const {
        std::string text;
        for (const auto& [key, entry] : entries_)
            if (entry.confirmed)
                text += key + "\t1\t0\t0\n";
        return text;
    }

    void Parse(const std::string& text) {
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            std::istringstream fields(line);
            std::string key;
            int confirmed = 0, misses = 0;
            uint64_t nextTrySeconds = 0;
            if (std::getline(fields, key, '\t') && !key.empty() && fields >> confirmed >> misses >> nextTrySeconds && confirmed)
                entries_[key] = Entry{ true, 0, 0, 0 };  // only confirmations are persisted
        }
    }

    bool Changed() const { return changed_; }
    void Saved() { changed_ = false; }

private:
    struct Entry {
        bool confirmed = false;
        int misses = 0;
        uint64_t nextTrySeconds = 0;
        uint64_t lastAskSeconds = 0;
    };
    std::map<std::string, Entry> entries_;
    bool changed_ = false;
};

}  // namespace autodetect
