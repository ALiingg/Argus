#pragma once
// When BatteryHub may talk to a Razer Barracuda X (2022) receiver (1532:054E / 0550 / 0552). A user reported the
// headset going completely mute after a while with the app running, until it was power-cycled and the receiver
// replugged. Every query round switches the receiver into remote mode and forwards commands to the headset's
// Airoha chip, and the app did that on every refresh, again 250 ms later when a reading was missing, and every
// few seconds after a USB arrival or resume, right while the receiver was pairing. The same rules as the HyperX
// Cloud Stinger 2 fix: at most one round a minute, a newly plugged receiver is left alone for kSettleMs, and failed
// rounds (headset off, out of range, in Bluetooth mode) back off from 2 to 30 minutes. Plain C++ for the tests.
#include <algorithm>
#include <cstdint>

namespace barracuda {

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

}  // namespace barracuda
