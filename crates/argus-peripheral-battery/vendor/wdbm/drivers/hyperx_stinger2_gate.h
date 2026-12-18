#pragma once
// When BatteryHub may talk to a HyperX Cloud Stinger 2 Wireless receiver (03F0:0D93). Users reported the headset
// dropping its link, sometimes until the receiver was replugged, while the app ran. The app had queried this
// receiver whenever the poll loop asked: on every refresh, again 250 ms later when a reading was missing, and
// every few seconds after a USB arrival or resume, right while the receiver was pairing. This gate keeps
// every query round at least kMinGapMs apart, gives a newly plugged receiver kSettleMs before the first
// query, and backs off after failed rounds. Plain C++ so it can be tested without Windows.
#include <algorithm>
#include <cstdint>

namespace stinger2 {

constexpr std::uint64_t kMinGapMs = 60 * 1000;          // at most one query round a minute
constexpr std::uint64_t kSettleMs = 15 * 1000;          // a receiver that just appeared is left alone this long
constexpr std::uint64_t kBackoffBaseMs = 2 * 60 * 1000;  // after a failed round: 2, 4, 8, 16, 30 min
constexpr std::uint64_t kBackoffMaxMs = 30 * 60 * 1000;

class Gate {
public:
    // Call on every poll that sees the receiver. appRunning is false on the app's first poll, when the receiver
    // has presumably been plugged in for a while and need not settle.
    void Seen(std::uint64_t now, bool appRunning) {
        if (seen_) return;
        seen_ = true;
        notBefore_ = appRunning ? now + kSettleMs : now;
    }
    bool MayQuery(std::uint64_t now) const {
        return seen_ && now >= notBefore_ && now >= retryAt_ && (!queried_ || now - lastQuery_ >= kMinGapMs);
    }
    bool BackingOff(std::uint64_t now) const { return failures_ > 0 && now < retryAt_; }
    void Begin(std::uint64_t now) {
        queried_ = true;
        lastQuery_ = now;
    }
    void Succeeded() {
        failures_ = 0;
        retryAt_ = 0;
    }
    void Failed(std::uint64_t now) {
        int shift = std::min(failures_, 4);
        ++failures_;
        retryAt_ = now + std::min(kBackoffBaseMs << shift, kBackoffMaxMs);
    }
    int Failures() const { return failures_; }

private:
    bool seen_ = false, queried_ = false;
    std::uint64_t notBefore_ = 0, lastQuery_ = 0, retryAt_ = 0;
    int failures_ = 0;
};

}  // namespace stinger2
