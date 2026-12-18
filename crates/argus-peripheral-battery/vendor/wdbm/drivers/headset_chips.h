#pragma once
// Battery readers for cheap 2.4 GHz headset dongle chips that no existing driver speaks.
// Every reader is read-only and only sends the status/battery query documented by the chip's
// own vendor software or an open implementation. See headset_chips.cpp for the byte layout and
// the exact source lines.
#include "../hid.h"

// XIBERIA headsets on the 36F9 receiver (DeSheng/ActHID firmware family). The receiver is shared
// by the T7 (36F9:F008), K06S (36F9:F002), K03S (36F9:F016) and T10 (36F9:F001), and two
// documented query shapes exist. Tries the ActHID battery query (55 65 00 00) first, then the
// status handshake (55 10 01). Returns true only for a validated 64-byte reply with a percentage
// in range. Neither documented reply carries a charging flag, so `charging` is always false and
// means "unknown", not "on battery".
bool XiberiaQueryBattery(const HidColl& collection, int& percent, bool& charging);
