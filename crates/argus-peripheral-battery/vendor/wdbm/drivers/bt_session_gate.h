#pragma once
// How often BatteryHub may open an RFCOMM session to a pair of Bluetooth headphones or earbuds (Sony, Galaxy Buds,
// Soundcore, Nothing, Moto). These drivers used to open a session on every poll, including the extra polls after
// device events, while the headphones were playing. A user reported videos in Chrome pausing every few seconds
// with 1.1.1, which added most of these drivers; the cause is not confirmed, but a session is real traffic on the
// audio link and the level of a headset changes slowly. So: at most one session per device every kMinGapMs, the
// last reading is reused in between, and a device that does not answer is left alone for 5, 10, 20, then 30 min.
// A device that disconnects is forgotten (Keep), so it is asked again as soon as it reconnects.
// Plain C++ so it can be tested without Windows.
#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

namespace bt_session {

constexpr std::uint64_t kMinGapMs = 5 * 60 * 1000;
constexpr std::uint64_t kBackoffBaseMs = 5 * 60 * 1000;
constexpr std::uint64_t kBackoffMaxMs = 30 * 60 * 1000;

template <class Status>
class Gate {
public:
    // True when a session to `addr` may be opened now; report Succeeded or Failed afterwards.
    bool MayOpen(std::uint64_t addr, std::uint64_t now) const {
        auto it = devices_.find(addr);
        return it == devices_.end() || now >= it->second.next;
    }
    void Succeeded(std::uint64_t addr, std::uint64_t now, const Status& s) {
        Entry& e = devices_[addr];
        e.failures = 0;
        e.next = now + kMinGapMs;
        e.have = true;
        e.last = s;
    }
    void Failed(std::uint64_t addr, std::uint64_t now) {
        Entry& e = devices_[addr];
        int shift = std::min(e.failures, 3);
        ++e.failures;
        e.next = now + std::min(kBackoffBaseMs << shift, kBackoffMaxMs);
        e.have = false;
    }
    // The reading to report while no session may be opened, or nullptr.
    const Status* Last(std::uint64_t addr) const {
        auto it = devices_.find(addr);
        return it != devices_.end() && it->second.have ? &it->second.last : nullptr;
    }
    // Forgets every device that is no longer connected.
    void Keep(const std::vector<std::uint64_t>& connected) {
        for (auto it = devices_.begin(); it != devices_.end();)
            it = std::find(connected.begin(), connected.end(), it->first) != connected.end() ? std::next(it) : devices_.erase(it);
    }

private:
    struct Entry {
        std::uint64_t next = 0;
        int failures = 0;
        bool have = false;
        Status last{};
    };
    std::map<std::uint64_t, Entry> devices_;
};

}  // namespace bt_session
