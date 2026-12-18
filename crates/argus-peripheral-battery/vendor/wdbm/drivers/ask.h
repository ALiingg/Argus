#pragma once
// One request / reply exchange for drivers: writes `req` (report ID first) and hands each input report
// that arrives before the deadline to `accept` until it returns true. False on a failed write or when
// nothing was accepted in time.
#include <vector>

#include "../hid.h"

template <class Accept>
bool AskHid(HidDev& d, const std::vector<BYTE>& req, int timeoutMs, Accept accept, bool flush = true) {
    if (flush) d.Flush();
    if (!d.Write(req)) return false;
    ULONGLONG end = GetTickCount64() + (ULONGLONG)timeoutMs;
    std::vector<BYTE> r;
    for (;;) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (left <= 0) return false;
        if (d.Read(r, left) < 0) return false;
        if (accept(r)) return true;
    }
}

// A request of `len` bytes: `head` followed by zeros.
inline std::vector<BYTE> HidFrame(std::initializer_list<BYTE> head, size_t len) {
    std::vector<BYTE> f(head);
    if (f.size() < len) f.resize(len, 0);
    return f;
}
