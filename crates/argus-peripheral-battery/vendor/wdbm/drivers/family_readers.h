#pragma once
// Battery readers of protocol families that several vendors share. The drivers that own them export
// them for the auto-detect pass (autodetect.cpp), which uses them on devices no vendor driver knows.
#include "drivers.h"

// Compx 17-byte report 08 (kysona.cpp): command 03 = link, 04 = battery. True when a reply with the
// command echoed and a valid checksum arrived.
bool KysonaQuery(HidDev& device, BYTE command, std::vector<BYTE>& reply);

// Raigor FFB5 status page (raigor.cpp): true with the level from chunk 94 or a wake announcement.
bool RaigorQueryBattery(HidDev& device, int& percent);

// Nordic FFA0 feature report 05, command 15 status (sprime.cpp; Ninjutso Sora V2 speaks it too).
// Fills connected / percent / charging / full; true when the device answered.
bool NordicStatusRead(HidDev& device, bool cable, DeviceStatus& status);

// Launcher on FF0A:0001, 65-byte reports: Darmoshark frame 41 00 81 01 (whole-frame sum 0xA1, reply
// 41 00 8C 01, level byte 6), then Keychron's 4K variant 01 probe / 41 (darmoshark.cpp, keychron.cpp).
// Read-only. Charging stays false for the Darmoshark layout, which has no verified flag.
bool LauncherReadBattery(const HidColl& collection, int& percent, bool& charging);

// NuPhyIO getBatteryState on usage 0001:0000, 65-byte reports: report 0 55 05 00 21 01 20 00, reply
// AA 05 00 <sum> 01 20 00 00 <level bit7=charging> (nuphy.cpp; the Kick75 IO dongle 19F5:2620 speaks it).
bool NuphyQueryBattery(const HidColl& collection, int& percent, bool& charging);

// CBMouse 33-byte summed frame on FF02:0000, 33-byte reports (aula.cpp; AULA SC580 command 30, AJAZZ
// AJ179 command 10). Level and charging flag, false when neither command got a valid reply.
bool CbmouseReadBattery(const HidColl& collection, int& percent, bool& charging);

// ATK Holtek GetConfigData (feature report 0, command 82) on FF10:0001, 65/65, 9-byte feature
// (atk_bitmouse.cpp). Battery bits 0..6, charging bit 7; the link byte decides asleep.
bool HoltekQueryBattery(HidDev& device, DeviceStatus& status);

// Press Play ICARUS V2 on FFB2:0001, 64-byte reports: SetOutputAndRead 06 05, reply 06 05 26 with the
// level at byte 13 (pressplay_icarus.cpp; the AJAZZ NearLink devices share the layout).
bool IcarusQueryBattery(const HidColl& collection, int& percent);

// Sinowealth receiver short status reports: feature 05, command 80 link then 90 battery, 8-byte feature
// report (sinowealth_receiver.cpp). Percent from the 90 reply; true when both replies validate.
bool SinowealthQuery(HidDev& device, DeviceStatus& status);

// ATK BITMOUSE on FF05:0001, 64-byte reports: output 08 <checksum> 72 02 00 01 <cmd> 01 (atk_bitmouse.cpp).
// Command 07 is the level, 0F the charging flag; the one-byte payload, or -1 without a valid reply.
int BitmouseQuery(HidDev& device, BYTE command);

// Semico AA 55 CC 33 0E status on FF02:0002, 65-byte reports (semico.cpp). Fills connected / percent and
// marks the device asleep when the keyboard behind the receiver is switched off.
bool SemicoQuery(HidDev& device, DeviceStatus& status);

// Telink status, feature report 51 command 06, 21-byte request on the 33/33/1001 collection (machenike.cpp;
// Keychron 1K receivers and Darmoshark speak it too). The reply must carry `vendorId`.
bool TelinkStatusRead(const HidColl& collection, USHORT vendorId, DeviceStatus& status);

// MCHOSE G3 / AJAZZ AJ139 / VGN Yongjiaxin frame 00 55 30 A5 0B 2E 01 01 01 on FF01:0010, 65/65
// (mchose_g3.cpp). Reply AA 30 with the level at byte 8 and the charging flag at byte 9.
bool MchoseG3Query(const HidColl& collection, int& percent, bool& charging);

// EVision keyboard battery request on FF1C:0092, 64-byte reports: output 04 <id lo> <id hi> 1A, reply echoes
// the id and 1A with level and charge state at 8 and 9 (endorfy.cpp Celeris; ATK, VGN, Redragon, Ajazz and
// AULA keyboards use it too). Fills percent and charging; true when a matching reply arrived.
bool EvisionReadBattery(HidDev& device, DeviceStatus& status);

// DriverCore ("XVI") feature report 0: SET 00 00 00 02 02 00 83, GET [A1 .. 02 .. 83 charging percent]
// (lamzu.cpp; Glorious, WLMouse, Arbiter, Hitscan, G-Wolves and MCHOSE A5 use it too). Percent 0 means a
// dongle without its mouse.
bool DriverCoreRead(HidDev& device, int& percent, bool& charging);

// Airoha RACE "get battery" on the stock Airoha dongle layout FF13:0001, 62-byte reports (endorfy.cpp;
// AKG, Audeze, Turtle Beach and Skullcandy dongles answer it too). The level, or -1 without an answer.
int RaceReadLevel(const HidColl& collection);

// BLK headset dongles, FF90:0001 report 55 command 65 (mchose_v9pro.cpp; AULA A7Pro speaks it too).
struct BlkReading {
    bool answered = false;  // the dongle sent a battery frame
    bool off = false;       // the headset is off or asleep behind the dongle
    int percent = -1;
    bool charging = false;
    bool full = false;
};
BlkReading BlkQuery(const HidColl& collection);
