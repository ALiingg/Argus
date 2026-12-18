#pragma once
// Pure (I/O-free) parts of the Logitech G435 protocol on the older 046D:0ACB LIGHTSPEED dongle: the
// report-6 bridge messages, the "PA" replies, the poll gate and the charging inference. Kept independent
// of Win32 so they can be tested without the headset. See logitech_g435_0acb.cpp for the session.
// Protocol: github.com/deddroid/logitech-g435-battery (MIT, docs/PROTOCOL.md, src/protocol.rs), building
// on endes' write-up; charging inference after github.com/minchiki/g435-hub (MIT, docs/battery.md).
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace G435Acb {

inline constexpr wchar_t kDeviceKey[] = L"g435:0ACB";
constexpr std::uint8_t kReportId = 0x06;
constexpr std::uint8_t kCatOta = 0x06;
constexpr std::uint8_t kCatWireless = 0x0E;
constexpr std::uint8_t kGetConnect = 0xE3;
constexpr std::uint8_t kSetMode = 0xE1;
constexpr std::uint8_t kAckOk = 0x5A, kAckAlready = 0xFE;

// Bridge messages, sent as output report 6 (zero-padded to 515 bytes by the HID layer).
inline std::vector<std::uint8_t> Enter() { return { kReportId, 0x01, 0x03 }; }
inline std::vector<std::uint8_t> Leave() { return { kReportId, 0x08, 0x03 }; }

// "PA" command for the radio SoC: 50 41 <category> <seq> <length field> <payload...>.
inline std::vector<std::uint8_t> Pa(std::uint8_t category, std::uint8_t seq, std::uint8_t len,
                                    std::initializer_list<std::uint8_t> payload) {
    std::vector<std::uint8_t> cmd = { 0x50, 0x41, category, seq, len };
    cmd.insert(cmd.end(), payload);
    return cmd;
}

// 06 04 03 <len lo> <len hi> <PA command>: pass a command to the SoC (output-report format, 16-bit length).
inline std::vector<std::uint8_t> Send(const std::vector<std::uint8_t>& pa) {
    std::vector<std::uint8_t> r = { kReportId, 0x04, 0x03, (std::uint8_t)(pa.size() & 0xFF), (std::uint8_t)(pa.size() >> 8) };
    r.insert(r.end(), pa.begin(), pa.end());
    return r;
}

// Sequence numbers run 1..127.
inline std::uint8_t NextSeq(std::uint8_t seq) { return (std::uint8_t)(seq % 127 + 1); }

// Bridge ACK on the input endpoint: 06 5A (ok) or 06 FE (already in the bootloader). Volume-key reports
// (other report IDs) are not ACKs. Returns the ACK byte, or -1.
inline int ParseAck(const std::uint8_t* data, std::size_t size) {
    return size >= 2 && data[0] == kReportId ? data[1] : -1;
}

// A feature-report read with nothing in it: 06 FF FF ...
inline bool IsEmpty(const std::uint8_t* data, std::size_t size) { return size < 2 || data[1] == 0xFF; }

// Value of a wireless-category "get" reply: 02 00 <cmd> <value>. Returns -1 when absent.
inline int ParseRemoteValue(const std::uint8_t* data, std::size_t size, std::uint8_t cmd) {
    for (std::size_t i = 0; i + 4 <= size; i++)
        if (data[i] == 0x02 && data[i + 1] == 0x00 && data[i + 2] == cmd) return data[i + 3];
    return -1;
}

// GET_BATTERY reply, whatever value it carries: 07 00 06 <seq|80> 00 <mV lo> <mV hi>. Returns -1 when absent.
inline int ParseBatteryRaw(const std::uint8_t* data, std::size_t size) {
    for (std::size_t i = 0; i + 7 <= size; i++)
        if (data[i] == 0x07 && data[i + 1] == 0x00 && data[i + 2] == kCatOta && (data[i + 3] & 0x80) && data[i + 4] == 0x00)
            return data[i + 5] | (data[i + 6] << 8);
    return -1;
}

// In remote mode 0 the dongle answers GET_BATTERY itself with a small meaningless value (105, 210 seen).
inline bool IsBatteryMv(int mv) { return mv >= 2500 && mv <= 4600; }

// When a read may run. Each read stops the dongle's audio and microphone for about 0.6 s, so reads are
// rare, a newly plugged dongle settles first, and a failed read is retried only after kRetryMs.
constexpr std::uint64_t kIntervalMs = 15 * 60 * 1000;  // deddroid's default
constexpr std::uint64_t kRetryMs = 5 * 60 * 1000;      // after a failed read; never sooner
constexpr std::uint64_t kSettleMs = 15 * 1000;         // a dongle that just appeared is left alone this long
constexpr std::uint64_t kBusyRecheckMs = 30 * 1000;    // between checks for a pause in the audio

class Gate {
public:
    // appRunning is false on the app's first poll, when the dongle was presumably plugged in long ago.
    void Seen(std::uint64_t now, bool appRunning) {
        if (seen_) return;
        seen_ = true;
        next_ = appRunning ? now + kSettleMs : now;
    }
    bool Due(std::uint64_t now, bool readDuringAudio = false) const {
        return seen_ && now >= next_ && (readDuringAudio || !WaitingForAudio(now));
    }
    bool WaitingForAudio(std::uint64_t now) const { return now < busyUntil_; }
    template <class AudioInUse>
    bool DeferForAudio(std::uint64_t now, bool readDuringAudio, AudioInUse audioInUse) {
        if (readDuringAudio || !audioInUse()) return false;
        busyUntil_ = now + kBusyRecheckMs;
        return true;
    }
    void Done(std::uint64_t now, bool ok) {
        next_ = now + (ok ? kIntervalMs : kRetryMs);
        busyUntil_ = 0;
    }

private:
    bool seen_ = false;
    std::uint64_t next_ = 0;
    std::uint64_t busyUntil_ = 0;
};

// The dongle has no charging signal (neither project found one), so charging is inferred from the voltage,
// after minchiki's rules: a rise of at least 30 mV between neighbouring readings (at most 2 h apart) starts
// it, and it holds until the voltage falls more than 15 mV below the highest reading since.
struct ChargeInference {
    int lastMv = -1;
    std::uint64_t lastAt = 0;
    bool charging = false;
    int peakMv = 0;

    bool Observe(int mv, std::uint64_t nowMs) {
        bool neighbour = lastMv >= 0 && nowMs - lastAt <= 2ull * 60 * 60 * 1000;
        if (!neighbour) charging = false;
        else if (charging) charging = mv >= peakMv - 15;
        else if (mv - lastMv >= 30) charging = true, peakMv = mv;
        if (!charging) peakMv = 0;
        else if (mv > peakMv) peakMv = mv;
        lastMv = mv;
        lastAt = nowMs;
        return charging;
    }
};

}  // namespace G435Acb
