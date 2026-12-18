// Battery readers for cheap 2.4 GHz headset dongle chips that no existing driver speaks.
// Every function here is read-only. A chip is only added when its query and reply are documented
// in source code that can be read, not from a blog post or a guess.
//
// XIBERIA 36F9 receiver (DeSheng / ActHID firmware family)
// -------------------------------------------------------
// The receiver is shared by the XIBERIA T7 (36F9:F008), K06S (36F9:F002), K03S (36F9:F016) and
// T10 (36F9:F001). Two documented query shapes exist. Both use report id 0x55 on a vendor
// collection with 64-byte input and output reports. Observed collections are FF90:0001 and
// FF82:0001; the K06S answered on FF90:0001 while a write to FF82 failed (myfinder-device-battery,
// engine/families/builtin/xiberia.json:21-28 and :13). BrimDeck accepts any vendor page whose
// reports are at least 64 bytes (src/BrimDeck.Core/Brands/Xiberia.cs:17), and Voltide's fallback
// checks FF00 (src/Providers/XiberiaT7Provider.cs:34, :171-177), so all three pages are accepted.
//
// Shape A, ActHID battery query (T7, K06S):
//   request, 64 bytes (src/Providers/XiberiaT7Provider.cs:145-149; BrimDeck Xiberia.cs:14):
//     [0] 0x55  report id
//     [1] 0x65  battery command
//     [2] 0x00  device index
//     [3] 0x00
//     [4..63] 0x00
//   reply, 64 bytes (XiberiaT7Provider.cs:160-164, :117; BrimDeck Xiberia.cs:15;
//   xiberia.json:36-44):
//     [0] 0x55  report id
//     [1] 0x65  command echo
//     [2] 0x00  device index echo
//     [3]       battery percent, 1..100
//     [4..63]   not used
//   There is no charging flag (XiberiaT7Provider.cs:130 sets ChargingKnown = false; BrimDeck
//   Xiberia.cs:6 says "no charging state"). A reply of 55 65 00 00 is the request read back and is
//   not a reading (BrimDeck Xiberia.cs:8); the 1..100 check rejects it.
//
// Shape B, status handshake (T10, K03S):
//   request, 64 bytes (sumyunq/CMAKE_K03, src/LoadLib.cpp:252-261):
//     [0] 0x55  report id
//     [1] 0x10  status command
//     [2] 0x01  sub-command
//     [3..63] 0x00
//   reply, 64 bytes (CMAKE_K03 src/LoadLib.cpp:265-289; xiberia.json:46-69):
//     [0] 0x55  report id
//     [1] 0x10  command echo
//     [2] 0x01  sub-command echo
//     [3]       not used
//     [4]       link state: 0 = 2.4 GHz not connected, 1 = 2.4 GHz connected, 2 = wired
//     [5]       volume level, [6] volume value (not used here)
//     [7]       battery percent, bit 7 masked off (0..100)
//     [8]       EQ mode, [9..11] microphone states (not used here)
//     [12..63]  not used
//   Only link state 1 is read: 0 is offline and 2 is wired mode, both treated as no 2.4 GHz
//   reading by myfinder's family spec (xiberia.json:59-62). No charging flag is documented, so
//   the caller gets charging = false (xiberia.json:13: "charge unknown").
#include "headset_chips.h"

namespace {

constexpr int kReportLength = 64;
// BrimDeck allows 800 ms per query (Xiberia.cs:23) and myfinder's spec uses 800 ms
// (xiberia.json:34, :50). Two queries are tried, so 500 ms each keeps a silent collection within
// the app's one-second poll budget.
constexpr int kQueryBudgetMs = 500;

bool IsXiberiaCollection(const HidColl& collection) {
    const USHORT page = collection.page();
    return (page == 0xFF90 || page == 0xFF82 || page == 0xFF00) &&
           collection.usage() == 0x0001 &&
           collection.inLen() == kReportLength &&
           collection.outLen() == kReportLength;
}

// Shape A. True when a 64-byte ActHID battery reply with a plausible level arrived.
bool ReadActHidBattery(HidDev& device, int& percent) {
    device.Flush();
    if (!device.Write({0x55, 0x65, 0x00, 0x00}, 200)) return false;

    const ULONGLONG deadline = GetTickCount64() + kQueryBudgetMs;
    std::vector<BYTE> reply;
    for (;;) {
        const LONGLONG remainingMilliseconds = (LONGLONG)deadline - (LONGLONG)GetTickCount64();
        if (remainingMilliseconds <= 0) return false;
        if (device.Read(reply, (int)remainingMilliseconds) < 0) return false;
        if (reply.size() != kReportLength) continue;
        if (reply[0] != 0x55 || reply[1] != 0x65 || reply[2] != 0x00) continue;
        // 0 is the echo/offline value, so only 1..100 is a reading.
        if (reply[3] < 1 || reply[3] > 100) continue;
        percent = reply[3];
        return true;
    }
}

// Shape B. True when a 64-byte status reply says the headset is on its 2.4 GHz link and carries a
// plausible level.
bool ReadStatusBattery(HidDev& device, int& percent) {
    device.Flush();
    if (!device.Write({0x55, 0x10, 0x01}, 200)) return false;

    const ULONGLONG deadline = GetTickCount64() + kQueryBudgetMs;
    std::vector<BYTE> reply;
    for (;;) {
        const LONGLONG remainingMilliseconds = (LONGLONG)deadline - (LONGLONG)GetTickCount64();
        if (remainingMilliseconds <= 0) return false;
        if (device.Read(reply, (int)remainingMilliseconds) < 0) return false;
        if (reply.size() != kReportLength) continue;
        if (reply[0] != 0x55 || reply[1] != 0x10 || reply[2] != 0x01) continue;
        // 0 is offline and 2 is wired mode; neither is a 2.4 GHz battery reading here.
        if (reply[4] != 0x01) continue;
        const int level = reply[7] & 0x7F;
        if (level > 100) continue;
        percent = level;
        return true;
    }
}

}  // namespace

bool XiberiaQueryBattery(const HidColl& collection, int& percent, bool& charging) {
    percent = -1;
    charging = false;
    if (!IsXiberiaCollection(collection)) return false;

    HidDev device;
    if (!device.Open(collection)) return false;
    if (ReadActHidBattery(device, percent)) return true;
    if (ReadStatusBattery(device, percent)) return true;

    percent = -1;
    return false;
}
