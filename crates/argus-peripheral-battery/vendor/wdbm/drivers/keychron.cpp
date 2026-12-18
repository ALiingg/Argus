// Keychron wireless mice (VID 3434, e.g. M4), from Keychron's own web Launcher (launcher.keychron.com).
// 64-byte output report without report id: [01][00][81][01][0...][checksum], checksum (byte 63)
// = 0xA1 - sum(bytes 0..62). The reply [01][..][..][01][state][rate][vid lo][vid hi][pid lo][pid hi]
// [charging][battery %]... carries the mouse's own vendor id, which is checked so that only a
// genuine reply is accepted.
//
// Keychron keyboards on the Keychron Link receiver (3434:D030): the receiver's raw HID interface
// (usage page FF60, usage 61, 32-byte reports, no report id) answers B2 itself with its state:
// [B2][slots] then per slot [vid lo][vid hi][pid lo][pid hi][connected]. Stock keyboard firmware
// never answers a battery query through the receiver; firmware with the KC_GET_BATTERY patch
// (ldkv/qmk_firmware#1, needs WILRESS_RAW_ENABLE) answers A4 with
// [A4][percent][mV lo][mV hi][0 = on battery / 1 = charging / 2 = full][transport][model].
// Without that patch the query times out and nothing is reported (Bluetooth still works).
// The 8K mice (M5 8K, G6 HE 8K ... on the TurboLink 8K receiver, Launcher protocol "8k_nordic") use
// the same request, but on the receiver bit 6 of the first byte is set (41 00 81 01 ...). Their reply
// [41][..][..][01][..][max rate][..]..[state][battery %][profile] has no vendor id; state 1 =
// charging, 3 is treated as 0.
// The 4K mice (M4 4K, M3 4K, M3 mini 4K, M6 4K ... on the Keychron 4K Link receiver, e.g. 3434:D038)
// use the Launcher protocol "4k" on the FF0A:0001 collection. The Launcher tells it apart from
// "8k_nordic" by the reply to 01 00 81 01: bytes 6/7 are 34 34 or 2D 36 on 8k_nordic, anything else
// means "4k". The battery request is the same 41 00 81 01 (bit 6 = ask the mouse over the receiver),
// but the reply is [41][..][..][01][..][state][battery %][profile]..[max rate]; state != 0 is shown
// as charging. 40 00 81 00 returns the paired mouse's product id at bytes 4/5, used for its name.
// The Nape Pro trackball (ZMK firmware) on the Link-KM receiver (3434:D026) uses neither: it is read
// through the receiver's VIA-style raw HID collection FF60:0061 (unnumbered 32-byte reports). B2 asks
// the receiver for its three slots (at bytes 2/7/12: vid BE16, pid BE16, status, 1 = connected) and
// A7 31 is tunnelled to the trackball; the reply A7 31 [battery %][charging] echoes the request.
// Sources: github.com/nvalis/nape_pro (docs/protocol-reference.md, src/nape_cli/receiver.py, checked
// on a real D026), github.com/gtun/KeychronNapeBatteryWidget (src/nape_battery.py) and
// github.com/ky0209/NapeBar. The same request works on the Nape Pro's own USB cable PID (3434:0440).
// Mice on the Ultra-Link 8K receiver (3434:D028) use the Launcher's default "8k" protocol on the
// vendor collection FFC1:0001 (the Launcher's "mouse" collection; numbered 64-byte reports). Report
// B5 [03] asks the receiver for its slots ([03] then vid LE16, pid LE16, status x3, 1 = connected),
// as the Launcher's getKReciverState does; report B3 [06] returns the mouse's base info, whose byte 19
// is the power byte: bits 0-6 = battery %, bit 7 = charging (the Launcher's power.value/power.state,
// also used for its battery-life estimate). Read-only; from launcher.keychron.com main.js.
// The BM25 (3434:D062) uses the same Launcher protocol on its USB cable and through Link-KM
// (3434:D026). Verified on hardware: B6 03 lists the receiver slots; B4 06 reports battery/charging.
// Ultra 8K keyboards (ZMK firmware on a Realtek RTL8762G, e.g. the Q6 Ultra 8K, 3434:1260) sit behind
// the same Ultra-Link 8K receiver. Its raw HID collection FF60:0061 answers B2 with its three slots (at
// bytes 2/7/12: vid LE16, pid LE16 = the keyboard's USB product id, status, 1 = connected) and tunnels
// A7 xx to the keyboard, as the Link-KM does for the Nape Pro. Stock firmware has no battery
// sub-command (Keychron/zmk branch rtl8762g, kc_user_cmd in app/src/launcher/launcher.c) and echoes
// A7 31 with an empty payload; it answers A4 with VIA's "unhandled" FF. Firmware patched as described
// in docs/keychron_keyboard_firmware/q6_ultra_8k.md answers A7 31 [battery %][charging] like the
// Nape Pro, over the receiver and on the USB cable. Checked on a real Q6 Ultra 8K ANSI (v1.0.4).
#include "drivers.h"

namespace {

// Ultra 8K (ZMK) keyboards read with A7 31 by PollUltraKeyboard, by their USB product id.
const wchar_t* UltraKeyboardName(USHORT pid) {
    switch (pid) {
        case 0x1260: return L"Keychron Q6 Ultra 8K";
    }
    return nullptr;
}

// QMK wireless keyboards (KC_GET_BATTERY patch) by their USB product id (keyboard.json "pid" in
// Keychron/qmk_firmware): K5 Max 0A50-0A58; K8 Max 0A80-0A85 (ANSI/ISO/JIS, RGB then white).
const wchar_t* QmkKeyboardName(USHORT pid) {
    if (pid >= 0x0A50 && pid <= 0x0A58) return L"Keychron K5 Max";
    if (pid >= 0x0A80 && pid <= 0x0A85) return L"Keychron K8 Max";
    return L"Keychron keyboard";
}

// Sends a 32-byte request to the receiver's raw HID interface and waits for a reply starting with `cmd`.
bool LinkQuery(HidDev& d, BYTE cmd, std::vector<BYTE>& r, int timeoutMs) {
    std::vector<BYTE> req(33, 0);  // report id 0 (unnumbered) + 32 bytes
    req[1] = cmd;
    d.Flush();
    if (!d.Write(req)) return false;
    ULONGLONG end = GetTickCount64() + timeoutMs;
    for (;;) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (left <= 0 || d.Read(r, left) < 8) return false;
        if (r[0] == cmd) return true;
    }
}

// Keychron keyboards with the KC_GET_BATTERY patch, either behind a Keychron Link receiver or
// plugged in directly with the cable (then the keyboard itself owns the FF60 interface).
void PollKeychronLinkKeyboard(PollContext& ctx, USHORT vid, USHORT pid) {
    if (pid == 0xD026 || pid == 0x0440) return;  // Nape Pro receiver / cable: handled by PollNape
    if (UltraKeyboardName(pid)) return;          // Ultra 8K keyboard on its cable: handled by PollUltraKeyboard
    for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) { return c.page() == 0xFF60 && c.usage() == 0x61 && c.outLen() == 33; })) {
        HidDev d;
        if (!d.Open(*c)) continue;
        std::vector<BYTE> r;
        USHORT kbPid = 0;
        bool viaLink = LinkQuery(d, 0xB2, r, 300);
        if (viaLink) {
            int slots = r[1] < 5 ? r[1] : 5;
            for (int i = 0; i < slots && 2 + 5 * i + 4 < (int)r.size(); i++) {
                const BYTE* s = &r[2 + 5 * i];
                if ((s[0] | (s[1] << 8)) == 0x3434 && s[4]) { kbPid = (USHORT)(s[2] | (s[3] << 8)); break; }
            }
            if (!kbPid) return;  // keyboard off, asleep or on the cable: the app keeps its last value
            if (UltraKeyboardName(kbPid)) return;  // answers A4 with FF: handled by PollUltraKeyboard
            // After the link has been idle, the first request is lost while it wakes up (a stray
            // reply arrives instead); a second one is answered within ~60 ms. Worst case (stock firmware) ~1.1 s.
            if (!LinkQuery(d, 0xA4, r, 400) && !LinkQuery(d, 0xA4, r, 400)) return;  // stock firmware
        } else {
            // Not a receiver (a keyboard answers B2 with VIA's "unhandled" FF): ask it directly.
            kbPid = pid;
            if (!LinkQuery(d, 0xA4, r, 400)) continue;  // stock firmware answers FF, never A4
        }
        if (r[1] > 100) return;
        DeviceStatus s;
        s.key = L"keychron-kb:" + Hex4(kbPid);  // same key over the receiver and the cable
        s.name = QmkKeyboardName(kbPid);
        s.kind = DeviceKind::Keyboard;
        s.via = viaLink ? L"2.4 GHz receiver" : L"USB cable";
        s.percent = r[1];
        s.millivolts = r[2] | (r[3] << 8);
        s.charging = r[4] == 1;  // 0 on battery, 1 charging, 2 full
        ctx.Add(s, vid, pid);
        return;
    }
}

void SetChecksum(std::vector<BYTE>& payload) {  // payload = 64 bytes without the report id
    unsigned sum = 0;
    for (int i = 0; i < 63; i++) sum += payload[i];
    payload[63] = (BYTE)(0xA1 - sum);
}

std::wstring CleanName(std::wstring n) {
    if (n.empty() || n.find(L"Link") != std::wstring::npos || n.find(L"Receiver") != std::wstring::npos) return L"Keychron mouse";
    return n;
}

}  // namespace

namespace {

// Sends [cmd][00][81][sub] and waits up to 600 ms for a reply starting with cmd whose byte 3 is sub.
bool Query(HidDev& d, BYTE cmd, std::vector<BYTE>& r, BYTE sub = 0x01) {
    std::vector<BYTE> payload(64, 0);
    payload[0] = cmd;
    payload[2] = 0x81;
    payload[3] = sub;
    SetChecksum(payload);
    std::vector<BYTE> req(1, 0x00);  // report id 0 (unnumbered)
    req.insert(req.end(), payload.begin(), payload.end());
    d.Flush();
    if (!d.Write(req)) return false;
    ULONGLONG end = GetTickCount64() + 600;
    while ((LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (d.Read(r, left) < 13) return false;
        if (r[0] == cmd && r[3] == sub) return true;
    }
    return false;
}

constexpr USHORT kLinkKm = 0xD026;     // Keychron Link-KM 2.4 GHz receiver
constexpr USHORT kNapeUsb = 0x0440;    // Nape Pro on its USB cable
constexpr USHORT kNapeInSlot = 0x4004; // product id the Link-KM reports for a paired Nape Pro

// Raw HID (FF60:61) request: report id 0 + 32 bytes. Waits up to 600 ms for a reply that starts with
// the request bytes; the channel also carries unsolicited notifications, which are skipped.
bool RawQuery(HidDev& d, std::initializer_list<BYTE> cmd, std::vector<BYTE>& r) {
    std::vector<BYTE> req(1, 0x00);
    req.insert(req.end(), cmd.begin(), cmd.end());
    req.resize(33, 0);
    d.Flush();
    if (!d.Write(req)) return false;
    ULONGLONG end = GetTickCount64() + 600;
    while ((LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        int n = d.Read(r, left);
        if (n < 0) return false;
        if (n < (int)cmd.size() + 2) continue;
        bool match = true;
        size_t i = 0;
        for (BYTE b : cmd) match = match && r[i++] == b;
        if (match) return true;
    }
    return false;
}

// Nape Pro trackball, on the Link-KM receiver or on its USB cable.
void PollNape(PollContext& ctx) {
    for (USHORT pid : {kLinkKm, kNapeUsb}) {
        for (const HidColl* c : ctx.Find(0x3434, pid, [](const HidColl& c) { return c.page() == 0xFF60 && c.usage() == 0x61 && c.outLen() == 33; })) {
            HidDev d;
            if (!d.Open(*c)) continue;
            std::vector<BYTE> r;
            if (pid == kLinkKm) {
                // Only ask when a Nape Pro sits in a receiver slot and is connected.
                if (!RawQuery(d, {0xB2}, r) || r.size() < 17) continue;
                bool connected = false;
                for (int off : {2, 7, 12})
                    if (((r[off + 2] << 8) | r[off + 3]) == kNapeInSlot) connected = r[off + 4] == 1;
                if (!connected) continue;
            }
            if (!RawQuery(d, {0xA7, 0x31}, r) || r[2] > 100) continue;
            DeviceStatus s;
            s.key = L"keychron:nape";
            s.name = L"Keychron Nape Pro";
            s.kind = DeviceKind::Mouse;
            s.via = pid == kLinkKm ? L"2.4 GHz receiver" : L"USB cable";
            s.percent = r[2];
            s.charging = r[3] != 0;
            ctx.Add(s, 0x3434, pid);
            return;
        }
    }
}

// Product ids the 4K Link reports for its paired mouse (Launcher's productFirmware table).
const wchar_t* Name4k(USHORT productId) {
    switch (productId) {
        case 0x0620: return L"Keychron M3 mini 4K";
        case 0x0621: return L"Keychron M4 4K";
        case 0x0622: return L"Keychron M3 mini 4K";
        case 0x0624: return L"Keychron M6 4K";
        case 0x07A0: return L"Keychron M3 4K";
    }
    return nullptr;
}

// Older Keychron mice (M1, M2, M3, M3 mini, M6, M7 ...) on the 1K 2.4 GHz receiver (3434:D030
// Type-A, D031 Type-C), as read by the "Keychron" desktop app (DeviceDriver.exe). The receiver
// exposes a vendor collection on usage page 0x8C (MI_01) with a 1001-byte feature report 0x51.
// SetFeature [51][cmd] queues a command, GetFeature 51 returns the reply [51][cmd][01 = ok]...
// Command 06 (device status) answers [51][06][01][00][vid lo][vid hi][pid lo][pid hi][..][..][..]
// [battery %][charging: 01]; the vid/pid are the mouse's own (e.g. 3434:D033 for an M3).
// Read-only; checked on a real M3 on the D030 receiver.
constexpr USHORT kLegacyA = 0xD030;    // 1K receiver, Type-A
constexpr USHORT kLegacyC = 0xD031;    // 1K receiver, Type-C
constexpr BYTE kLegacyReport = 0x51;
constexpr BYTE kLegacyStatus = 0x06;

std::wstring LegacyName(USHORT pid) {
    switch (pid) {
        case 0xD032: case 0xD033: return L"Keychron M3";
        case 0xD035: return L"Keychron M1";
        case 0xD036: case 0xD03E: return L"Keychron M3 mini";
        case 0xD03B: return L"Keychron M2";
        case 0xD03D: return L"Keychron M2 mini";
        case 0xD03F: return L"Keychron M6";
        case 0xD044: return L"Keychron M7";
        default: return L"Keychron mouse";
    }
}

// Reads the 51 06 status from the page-0x8C collection of `pid`. A mouse on its USB cable enumerates as
// its own pid (e.g. 3434:D033 for an M3) with the same page-0x8C collection and 1001-byte feature report
// as the receiver (issue #4255), so the same status request is sent to it; its key matches the receiver
// reading, so the history continues while it charges. The wired reply is untested on hardware: it is
// only accepted with the ok byte, Keychron's vendor id and a level of 0-100.
bool PollLegacyDevice(PollContext& ctx, USHORT pid, bool wired) {
    for (const HidColl* c : ctx.Find(0x3434, pid, [](const HidColl& c) { return c.page() == 0x8C && c.featLen() >= 16; })) {
        HidDev d;
        if (!d.Open(*c) && !d.OpenFeatureOnly(*c)) continue;
        if (!d.SetFeature({kLegacyReport, kLegacyStatus})) continue;
        std::vector<BYTE> r;
        bool got = false;
        for (int i = 0; i < 5 && !got; i++) {  // the reply is usually there at once; give the mouse up to ~200 ms
            Sleep(40);
            got = d.GetFeature(kLegacyReport, r) && r.size() >= 13 && r[0] == kLegacyReport && r[1] == kLegacyStatus;
        }
        if (!got || r[2] != 0x01 || (USHORT)(r[4] | (r[5] << 8)) != 0x3434 || r[11] > 100) continue;
        USHORT mpid = wired ? pid : (USHORT)(r[6] | (r[7] << 8));
        DeviceStatus s;
        s.key = L"keychron:" + Hex4(mpid);
        // The mouse moved to its cable: the receiver may still answer for it, but the cable reading wins.
        bool listed = false;
        for (const auto& o : ctx.out) listed = listed || o.key == s.key;
        if (listed) { ctx.Claim(0x3434, pid); return true; }
        s.name = LegacyName(mpid);
        s.kind = DeviceKind::Mouse;
        s.via = wired ? L"USB cable" : L"2.4 GHz receiver";
        s.percent = r[11];
        s.charging = r[12] == 0x01;
        ctx.Add(s, 0x3434, pid);
        return true;
    }
    return false;
}

void PollLegacy(PollContext& ctx) {
    // Wired first: the mouse pids the 1K receiver reports, as they enumerate on their own USB cable.
    for (USHORT mpid : std::initializer_list<USHORT>{0xD032, 0xD033, 0xD035, 0xD036, 0xD03B, 0xD03D, 0xD03E, 0xD03F, 0xD044})
        PollLegacyDevice(ctx, mpid, true);
    for (USHORT rpid : {kLegacyA, kLegacyC}) PollLegacyDevice(ctx, rpid, false);
}

constexpr USHORT kUltraLink8k = 0xD028;  // Keychron Ultra-Link 8K receiver
// Link-KM receivers that pair a mouse (e.g. the M6, slot pid 3434:D064) answer the same "8k" B5/B3
// queries on FFC1:0001. Checked on a real M6 on a 3434:D029 Link-KM receiver.
constexpr USHORT kLinkKmMouse = 0xD029;
// The M5 on its own USB cable (D048) answers the same B3 06 on FFC1:0001, with no receiver slots to ask (HaloBattery,
// providers/keychron.py, after keychron-battery-dkms). Untested here.
constexpr USHORT kM5Cable = 0xD048;
// The TurboLink 8K receiver (D05A) and the G6 HE 8K on its USB cable (D09D) expose the same FFC1:0001
// collection with numbered 64-byte reports (plus 008C:0001), not the 65-byte "8k_nordic" one, so they are
// read the same way: slots then B3 06 on the receiver, B3 06 directly on the cable. Collections from user
// reports; untested here.
constexpr USHORT kTurboLink8k = 0xD05A;
constexpr USHORT kG6He8kCable = 0xD09D;
constexpr BYTE kUltraReceiverReport = 0xB5;
constexpr BYTE kUltraMouseReport = 0xB3;

// Sends report `id` [cmd] on the FFC1 collection and waits up to 600 ms for an input report whose
// first payload byte (after the report id) is cmd; other reports on the channel are skipped.
bool UltraQuery(HidDev& d, BYTE id, BYTE cmd, std::vector<BYTE>& r, BYTE replyId = 0) {
    d.Flush();
    if (!d.Write({id, cmd})) return false;
    ULONGLONG end = GetTickCount64() + 600;
    while ((LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        int n = d.Read(r, left);
        if (n < 0) return false;
        if (n >= 21 && r[1] == cmd && (!replyId || r[0] == replyId)) return true;
    }
    return false;
}

// 8K mouse on the Ultra-Link 8K receiver, or a mouse on the Link-KM (D029), via the Launcher protocol "8k" on FFC1:0001.
void PollUltraLink(PollContext& ctx) {
    for (USHORT rpid : {kUltraLink8k, kLinkKmMouse, kTurboLink8k, kM5Cable, kG6He8kCable}) {
        for (const HidColl* c : ctx.Find(0x3434, rpid, [](const HidColl& c) { return c.page() == 0xFFC1 && c.usage() == 0x01 && c.outLen() >= 21 && c.inLen() >= 21; })) {
            HidDev d;
            if (!d.Open(*c)) continue;
            std::vector<BYTE> r;
            // Only ask when a mouse sits in a receiver slot and is connected (on its cable the mouse is there).
            bool cable = rpid == kM5Cable || rpid == kG6He8kCable;
            if (!cable && !UltraQuery(d, kUltraReceiverReport, 0x03, r)) continue;
            bool connected = cable;
            USHORT mousePid = 0;
            for (int off : {3, 8, 13}) {  // payload offsets 2/7/12 (+1 for the report id): vid LE16, pid LE16, status
                if (cable) break;
                // A keyboard in the slot never answers B3 06 (checked on a Q6 Ultra 8K): it is not a mouse to wait for.
                USHORT slotPid = (USHORT)(r[off + 2] | (r[off + 3] << 8));
                bool keyboard = UltraKeyboardName(slotPid) != nullptr;
                bool here = !keyboard && (r[off] | r[off + 1]) != 0 && r[off + 4] != 0;
                if (here && !mousePid) mousePid = slotPid;
                connected = connected || here;
            }
            if (!connected) continue;
            if (!UltraQuery(d, kUltraMouseReport, 0x06, r)) continue;
            BYTE power = r[20];  // payload byte 19
            int percent = power & 0x7F;
            if (percent < 1 || percent > 100) continue;
            DeviceStatus s;
            s.key = L"keychron:" + Hex4(rpid);
            if (rpid == kLinkKmMouse) s.name = mousePid == 0xD064 ? L"Keychron M6" : L"Keychron mouse";
            else if (rpid == kM5Cable) s.name = L"Keychron M5";
            else if (rpid == kG6He8kCable) s.name = L"Keychron G6 HE 8K";
            else s.name = CleanName(HidProduct(*c));
            s.kind = DeviceKind::Mouse;
            s.via = cable ? L"USB cable" : L"2.4 GHz receiver";
            s.percent = percent;
            s.charging = (power & 0x80) != 0;
            ctx.Add(s, 0x3434, rpid);
            break;
        }
    }
}

constexpr USHORT kBm25 = 0xD062;
constexpr USHORT kM6InSlot = 0xD064;  // slot pid of the Keychron M6 / M6S

// BM25 on its cable or the Link-KM (D026), or an M6 / M6S on the Link-KM (D026). The M6S sits in a D026
// slot as 3434:D064 (issue #298), the same pid the M6 reports on the D029 Link-KM, so it gets the same
// B5 03 / B3 06 queries the BM25 answers through this receiver.
void PollBm25(PollContext& ctx) {
    // Prefer the cable while charging. Use the same key across both transports.
    for (USHORT pid : {kBm25, kLinkKm}) {
        const bool wired = pid == kBm25;
        for (const HidColl* c : ctx.Find(0x3434, pid, [](const HidColl& c) {
            return c.page() == 0xFFC1 && c.usage() == 1 && c.inLen() == 64 && c.outLen() == 64;
        })) {
            HidDev d;
            if (!d.Open(*c)) continue;
            std::vector<BYTE> r;
            USHORT mouse = kBm25;
            if (!wired) {
                if (!UltraQuery(d, kUltraReceiverReport, 0x03, r, 0xB6)) continue;
                mouse = 0;
                for (int off : {3, 8, 13}) {
                    const USHORT vid = (USHORT)(r[off] | (r[off + 1] << 8));
                    const USHORT model = (USHORT)(r[off + 2] | (r[off + 3] << 8));
                    if (vid == 0x3434 && (model == kBm25 || model == kM6InSlot) && r[off + 4] == 1 && !mouse) mouse = model;
                }
                if (!mouse) continue;
            }
            if (!UltraQuery(d, kUltraMouseReport, 0x06, r, 0xB4)) continue;
            const BYTE power = r[20];  // payload byte 19
            const int percent = power & 0x7F;
            if (power == 0 || percent > 100) continue;
            DeviceStatus s;
            s.key = L"keychron:" + Hex4(mouse);
            s.name = mouse == kBm25 ? L"Keychron BM25" : L"Keychron M6";
            s.kind = DeviceKind::Mouse;
            s.via = wired ? L"USB cable" : L"2.4 GHz receiver";
            s.percent = percent;
            s.charging = (power & 0x80) != 0;
            ctx.Add(s, 0x3434, pid);
            return;
        }
    }
}

bool IsRawHid(const HidColl& c) { return c.page() == 0xFF60 && c.usage() == 0x61 && c.outLen() == 33; }

// A7 31 -> [A7][31][battery %][charging]. Stock firmware echoes the request with zeros: rejected.
bool QueryUltraBattery(HidDev& d, DeviceStatus& s) {
    std::vector<BYTE> r;
    if (!RawQuery(d, {0xA7, 0x31}, r) || r[2] < 1 || r[2] > 100 || r[3] > 1) return false;
    s.kind = DeviceKind::Keyboard;
    s.percent = r[2];
    s.charging = r[3] != 0;
    return true;
}

// Ultra 8K keyboard with firmware that answers A7 31, behind the Ultra-Link 8K receiver or on its cable.
void PollUltraKeyboard(PollContext& ctx) {
    for (const HidColl* c : ctx.Find(0x3434, kUltraLink8k, IsRawHid)) {
        HidDev d;
        if (!d.Open(*c)) continue;
        std::vector<BYTE> r;
        if (!RawQuery(d, {0xB2}, r) || r.size() < 17) continue;
        for (int off : {2, 7, 12}) {
            USHORT kbPid = (USHORT)(r[off + 2] | (r[off + 3] << 8));
            const wchar_t* name = UltraKeyboardName(kbPid);
            // Only ask when a known keyboard sits in the slot and is connected (not asleep or switched off).
            if ((r[off] | (r[off + 1] << 8)) != 0x3434 || !name || r[off + 4] != 1) continue;
            DeviceStatus s;
            if (!QueryUltraBattery(d, s)) break;
            s.key = L"keychron-kb:" + Hex4(kbPid);  // same key over the receiver and the cable
            s.name = name;
            s.via = L"2.4 GHz receiver";
            s.graceSec = 1800;     // the slot reads "not connected" while the keyboard sleeps: keep the last value
            ctx.out.push_back(s);  // the receiver is not claimed: a mouse can sit in another slot
            return;
        }
    }
    for (auto [vid, pid] : ctx.Products(0x3434)) {
        const wchar_t* name = UltraKeyboardName(pid);
        if (!name) continue;
        for (const HidColl* c : ctx.Find(vid, pid, IsRawHid)) {
            HidDev d;
            DeviceStatus s;
            if (!d.Open(*c) || !QueryUltraBattery(d, s)) continue;
            s.key = L"keychron-kb:" + Hex4(pid);
            s.name = name;
            s.via = L"USB cable";
            ctx.Add(s, vid, pid);
            break;
        }
    }
}

}  // namespace

void PollKeychron(PollContext& ctx) {
    PollNape(ctx);
    PollLegacy(ctx);
    PollUltraLink(ctx);
    PollBm25(ctx);
    PollUltraKeyboard(ctx);
    for (auto [vid, pid] : ctx.Products(0x3434)) {
        for (const HidColl* c : ctx.Find(vid, pid, [](const HidColl& c) { return c.page() >= 0xFF00 && c.outLen() == 65 && c.inLen() == 65; })) {
            HidDev d;
            if (!d.Open(*c)) continue;
            std::vector<BYTE> r, r1;
            int percent = -1;
            bool charging = false, wireless = true;
            bool got1 = Query(d, 0x01, r1);
            USHORT tag = got1 ? (USHORT)(r1[6] | (r1[7] << 8)) : 0;
            if (got1 && c->page() == 0xFF0A && c->usage() == 0x01 && tag != 0x3434 && tag != 0x362D) {
                // 4K mouse on the 4K Link receiver (Launcher protocol "4k"); the 8K layout does not apply.
                if (!Query(d, 0x41, r) || r[6] < 1 || r[6] > 100) continue;
                DeviceStatus s;
                s.key = L"keychron:" + Hex4(pid);
                s.name = CleanName(HidProduct(*c));
                std::vector<BYTE> st;
                if (Query(d, 0x40, st, 0x00)) {
                    const wchar_t* n = Name4k((USHORT)(st[4] | (st[5] << 8)));
                    if (n) s.name = n;
                }
                s.kind = DeviceKind::Mouse;
                s.via = L"2.4 GHz receiver";
                s.percent = r[6];
                s.charging = r[5] != 0;
                ctx.Add(s, vid, pid);
                break;
            }
            if (got1 && tag == 0x3434 && r1[11] <= 100) {
                percent = r1[11];  // M4 and other mice on the classic protocol: the reply carries the vendor id
                charging = r1[10] != 0;
            } else if (Query(d, 0x41, r) && r[10] <= 3 && r[11] <= 100) {
                percent = r[11];  // 8K mouse on its receiver
                charging = r[10] == 1;
            } else if (got1 && r1[10] <= 3 && r1[11] >= 1 && r1[11] <= 100 && r1[5] >= 1 && r1[5] <= 8) {
                percent = r1[11];  // 8K mouse on the USB cable (no bit 6); byte 5 = highest polling rate level
                charging = r1[10] == 1;
                wireless = false;
            }
            if (percent < 0) continue;
            DeviceStatus s;
            s.key = L"keychron:" + Hex4(pid);
            s.name = CleanName(HidProduct(*c));
            s.kind = DeviceKind::Mouse;
            s.via = wireless ? L"2.4 GHz receiver" : L"USB cable";
            s.percent = percent;
            s.charging = charging;
            ctx.Add(s, vid, pid);
            break;
        }
        PollKeychronLinkKeyboard(ctx, vid, pid);
    }
}
