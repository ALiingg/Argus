#pragma once
// Products on the vendor ids PollKysona scans that their own vendor software assigns to another
// protocol. PollKysona sends them no frames: an unclaimed device of another protocol (asleep, or
// held by its vendor app) must not get Compx mouse frames, which can keep it awake (issue #191).
// Most entries come from the vendor's own device list, which names a protocol per product id:
//   33E4: G-Wolves HUB, mouse.xyz/Config/env-models.json (XVI models = DriverCore, see glorious.cpp)
//   3710: Pulsar HUB, bbb.pulsar.gg/cfg.json (keyboards)
//   373B: ATK HUB 3.2.33, v3-hub.atkgear.com (solutionProvider BITMOUSE, HECHI, HOLTEK, TTGK,
//         BOLUTEK, KTMICRO) and VGN HUB, drive.vgnlab.com.cn (customDeviceType weisheng)
//   3770: Hitscan Control, control.hitscan.com (XVI SDK = DriverCore)
// PollKysona's own skips are listed here too (373B serial headsets and the 8K Nano dongle, 3554:FA09),
// so the Compx and Semico families skip them as well. Kept free of Win32 so a unit test can check the
// table.
#include <algorithm>
#include <cstdint>
#include <iterator>

namespace kysona {

// vendorId << 16 | productId, sorted ascending for the binary search in IsNotCompx.
inline constexpr uint32_t kNotCompx[] = {
    0x33E40017,  // G-Wolves HUB: DriverCore, dongle shared by 13 models (VUK, HT-S2, Fenrir, HSK, HTX, ...)
    0x33E42708,  // G-Wolves HUB: DriverCore, HTX Mini
    0x33E42717,  // G-Wolves HUB: DriverCore, HTX Mini
    0x33E43508,  // G-Wolves HUB: DriverCore, Fenrir
    0x33E43517,  // G-Wolves HUB: DriverCore, Fenrir
    0x33E43608,  // G-Wolves HUB: DriverCore, Fenrir Pro
    0x33E43617,  // G-Wolves HUB: DriverCore, Fenrir Pro
    0x33E43708,  // G-Wolves HUB: DriverCore, Fenir Max
    0x33E43717,  // G-Wolves HUB: DriverCore, Fenir Max
    0x33E43808,  // G-Wolves HUB: DriverCore, HTM Plus
    0x33E43817,  // G-Wolves HUB: DriverCore, HTM Plus / HSK Pro 2.0 / HTXU / Fenrir Pro
    0x33E43908,  // G-Wolves HUB: DriverCore, VUK
    0x33E43917,  // G-Wolves HUB: DriverCore, VUK
    0x33E45308,  // G-Wolves HUB: DriverCore, HTS Ultra
    0x33E45317,  // G-Wolves HUB: DriverCore, HTS Ultra
    0x33E45403,  // G-Wolves HUB: DriverCore, HTS Plus ACE
    0x33E45404,  // G-Wolves HUB: DriverCore, HTS Plus ACE
    0x33E45407,  // G-Wolves HUB: DriverCore, HTS Plus
    0x33E45408,  // G-Wolves HUB: DriverCore, HTS Plus
    0x33E45417,  // G-Wolves HUB: DriverCore, HTS Plus
    0x33E45608,  // G-Wolves HUB: DriverCore, HTXU
    0x33E45617,  // G-Wolves HUB: DriverCore, HTXU
    0x33E45703,  // G-Wolves HUB: DriverCore, HTX ACE
    0x33E45704,  // G-Wolves HUB: DriverCore, HTX ACE
    0x33E45707,  // G-Wolves HUB: DriverCore, HTX
    0x33E45708,  // G-Wolves HUB: DriverCore, HTX
    0x33E45717,  // G-Wolves HUB: DriverCore, HTX
    0x33E45803,  // G-Wolves HUB: DriverCore, HSK Pro ACE
    0x33E45804,  // G-Wolves HUB: DriverCore, HSK Pro ACE
    0x33E45807,  // G-Wolves HUB: DriverCore, HSK Pro
    0x33E45808,  // G-Wolves HUB: DriverCore, HSK Pro
    0x33E45817,  // G-Wolves HUB: DriverCore, HSK Pro
    0x33E45903,  // G-Wolves HUB: DriverCore, HSK Plus ACE
    0x33E45904,  // G-Wolves HUB: DriverCore, HSK Plus ACE
    0x33E45907,  // G-Wolves HUB: DriverCore, HSK Plus
    0x33E45908,  // G-Wolves HUB: DriverCore, HSK Plus
    0x33E45917,  // G-Wolves HUB: DriverCore, HSK Plus
    0x33E46808,  // G-Wolves HUB: DriverCore, HSK Pro 2.0
    0x33E46817,  // G-Wolves HUB: DriverCore, HSK Pro 2.0
    0x33E47203,  // G-Wolves HUB: DriverCore, HSK Lite
    0x33E47204,  // G-Wolves HUB: DriverCore, HSK Lite
    0x33E47704,  // G-Wolves HUB: DriverCore, HTR
    0x33E47708,  // G-Wolves HUB: DriverCore, HTR Pro
    0x33E47713,  // G-Wolves HUB: DriverCore, HTR
    0x33E47717,  // G-Wolves HUB: DriverCore, HTR Pro
    0x33E47904,  // G-Wolves HUB: DriverCore, HT-S2
    0x33E47908,  // G-Wolves HUB: DriverCore, HT-S2 Pro
    0x33E47913,  // G-Wolves HUB: DriverCore, HT-S2
    0x33E47917,  // G-Wolves HUB: DriverCore, HT-S2 Pro
    0x33E4FFFF,  // G-Wolves HUB: DriverCore, HSK Lite
    0x3554FA09,  // aula.cpp: BY keyboard receiver (Redragon K673 shares it, issue #191)
    0x35BBA009,  // kysona.cpp: HECATE G2 headset, its 64-byte FF02:0002 speaks something else (#1358)
    0x35BBA209,  // kysona.cpp: HECATE G2 headset, same
    0x37102402,  // Pulsar HUB: keyboard
    0x37102403,  // Pulsar HUB: keyboard
    0x37102404,  // Pulsar HUB: keyboard
    0x37102407,  // Pulsar HUB: keyboard
    0x37102408,  // Pulsar HUB: keyboard
    0x37102502,  // Pulsar HUB: keyboard
    0x37102503,  // Pulsar HUB: keyboard
    0x37102504,  // Pulsar HUB: keyboard
    0x37102506,  // Pulsar HUB: keyboard
    0x37102507,  // Pulsar HUB: keyboard
    0x37108601,  // Pulsar HUB: keyboard
    0x3710F003,  // Pulsar HUB: keyboard
    0x373B1028,  // VGN HUB: Evision keyboard, VGN S87
    0x373B1029,  // VGN HUB: Evision keyboard, VGN S87 Dongle
    0x373B10D8,  // ATK HUB: Holtek, ATK X1
    0x373B10EC,  // ATK HUB: Holtek, ATK U2 Pro
    0x373B10F0,  // ATK HUB: Holtek, ATK Mouse 1K Dongle
    0x373B10F1,  // ATK HUB: Holtek, ATK Mouse 8K Dongle
    0x373B112D,  // ATK HUB: Holtek, ATK A9 Pro
    0x373B1147,  // ATK HUB: Hechi, ATK A9 PRO MAX
    0x373B1148,  // ATK HUB: Hechi, Mouse 1K Dongle
    0x373B1154,  // ATK HUB: BitMouse, ATK ZERO
    0x373B1155,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-L1
    0x373B1178,  // kysona.cpp: ATK 8K Nano dongle (Holtek, atk_bitmouse.cpp)
    0x373B1196,  // ATK HUB: Hechi, Mouse 8K Dongle
    0x373B11CA,  // kysona.cpp: ATK N9 Pro / Ultra serial headset (atk_serial.cpp)
    0x373B11CB,  // kysona.cpp: ATK N9 Pro / Ultra serial headset
    0x373B11DB,  // ATK HUB: BitMouse, ATK A9 Pro Max 2.0 NK
    0x373B11DC,  // ATK HUB: BitMouse, NK mouse 8K NANO dongle
    0x373B1203,  // kysona.cpp: ATK N9 Pro / Ultra serial headset
    0x373B1204,  // kysona.cpp: ATK N9 Pro / Ultra serial headset
    0x373B120C,  // ATK HUB: TTGK headset
    0x373B1211,  // ATK HUB: BitMouse, ATK A9 Ultimate 3.0
    0x373B1213,  // ATK HUB: BitMouse, VXE V3 NK
    0x373B1214,  // ATK HUB: BitMouse, VXE V3 PRO NK
    0x373B1215,  // ATK HUB: BitMouse, VXE V3 Plus
    0x373B1216,  // ATK HUB: BitMouse, NK mouse NANO dongle
    0x373B1222,  // ATK HUB: BitMouse, ATK A9 SE NK
    0x373B1223,  // ATK HUB: BitMouse, ATK A9 2.0 NK
    0x373B1224,  // ATK HUB: BitMouse, ATK A9 Plus NK
    0x373B123A,  // ATK HUB: BitMouse, ATK Ghost Ultimate
    0x373B124C,  // ATK HUB: BitMouse, VXE R1 NK
    0x373B124D,  // ATK HUB: BitMouse, VXE R1 S NK
    0x373B124F,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-L0
    0x373B1251,  // ATK HUB: BitMouse, ATK A9 Mini +
    0x373B1261,  // ATK HUB: Bolutek headset
    0x373B1262,  // ATK HUB: Bolutek headset
    0x373B1263,  // ATK HUB: BitMouse, ATK A9 Plus NK
    0x373B1264,  // ATK HUB: BitMouse, ATK A9 Pro Max 2.0 NK
    0x373B1268,  // ATK HUB: BitMouse, ATK A9 Mini
    0x373B127B,  // ATK HUB: BitMouse, VXE V3 PRO Max
    0x373B1287,  // ATK HUB: BitMouse, ATK A9 Ultimate +
    0x373B1288,  // ATK HUB: BitMouse, ATK A9 Air +
    0x373B128F,  // ATK HUB: BitMouse, ATK A9 Ultra Max 2.0 +
    0x373B1290,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-M1
    0x373B1291,  // ATK HUB: BitMouse, Wireless mouse 8k NANO dongle-M1
    0x373B1299,  // ATK HUB: BitMouse, ATK X1 SE Nearlink
    0x373B129A,  // ATK HUB: BitMouse, VXE R1 PRO MAX 2.0 NK
    0x373B129E,  // ATK HUB: BitMouse, ATK ZERO +
    0x373B129F,  // ATK HUB: KTMicro headset
    0x373B12A3,  // ATK HUB: BitMouse, Mouse
    0x373B12B1,  // ATK HUB: BitMouse, VXE R2 SE NK
    0x373B12CD,  // ATK HUB: BitMouse, Wireless mouse 8k NANO dongle-M1
    0x373B12CE,  // ATK HUB: BitMouse, ATK PHANTOM ULTIMATE
    0x373B12D0,  // ATK HUB: BitMouse, ATK A9 NB ULTRA
    0x373B12D1,  // ATK HUB: BitMouse, Wireless mouse -8K TOWER dongle
    0x373B12D2,  // ATK HUB: BitMouse, VXE V3 NK
    0x373B12D3,  // ATK HUB: Bolutek headset
    0x373B12D4,  // ATK HUB: Bolutek headset
    0x373B12D5,  // ATK HUB: Bolutek headset
    0x373B12D6,  // ATK HUB: Bolutek headset
    0x373B12D8,  // ATK HUB: BitMouse, Mouse
    0x373B12D9,  // ATK HUB: BitMouse, ATK X1 ULTIMATE 2.0+
    0x373B12DC,  // ATK HUB: BitMouse, VXE R1 SE+
    0x373B12DE,  // ATK HUB: BitMouse, ATK X1 Ultra Max 2.0 + Tri-Mode
    0x373B12E1,  // ATK HUB: BitMouse, Mouse
    0x373B12E3,  // ATK HUB: BitMouse, ATK U2 Plus NK
    0x373B12EA,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-G
    0x373B12EC,  // ATK HUB: BitMouse, ATK X1 Air+
    0x373B12F1,  // ATK HUB: BitMouse, ATK A9 Ultimate +
    0x373B12F5,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-M1
    0x373B1300,  // ATK HUB: BitMouse, ATK A9 Plus NK
    0x373B1301,  // ATK HUB: BitMouse, ATK A9 Pro Max 2.0 NK
    0x373B1302,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-O
    0x373B1304,  // ATK HUB: BitMouse, ATK F1 V3 ULTIMATE+
    0x373B1305,  // ATK HUB: BitMouse, ATK A9 3.0 NK
    0x373B1306,  // ATK HUB: BitMouse, VXE V3 PRO NK
    0x373B1307,  // ATK HUB: BitMouse, ATK F1 V3 ULTRA MAX
    0x373B1308,  // ATK HUB: BitMouse, ATK F1 V3 ULTIMATE+
    0x373B130B,  // ATK HUB: BitMouse, Mouse
    0x373B130E,  // ATK HUB: BitMouse, ATK X1 SE NK
    0x373B130F,  // ATK HUB: BitMouse, ATK A9 SE 3.0 NK
    0x373B1310,  // ATK HUB: BitMouse, VXE R1 S NK
    0x373B1311,  // ATK HUB: BitMouse, VXE R1 NK
    0x373B1312,  // ATK HUB: BitMouse, ATK PHANTOM ULTIMATE
    0x373B1314,  // ATK HUB: BitMouse, ATK A9 Ultimate
    0x373B1315,  // ATK HUB: BitMouse, Wireless mouse 8k NANO dongle-M1
    0x373B1324,  // ATK HUB: BitMouse, Mouse
    0x373B1331,  // ATK HUB: BitMouse, ATK ZERO + GENGAR EDITION
    0x373B1332,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-G
    0x373B1337,  // ATK HUB: BitMouse, ATK A9 Plus 3.0 NK
    0x373B1338,  // ATK HUB: BitMouse, ATK A9 Pro Max 3.0 NK
    0x373B133C,  // ATK HUB: BitMouse, Mouse
    0x373B133D,  // ATK HUB: BitMouse, Mouse
    0x373B133E,  // ATK HUB: BitMouse, Wireless mouse 8k NANO dongle-A1
    0x373B133F,  // ATK HUB: BitMouse, NK mouse NANO dongle
    0x373B1343,  // ATK HUB: BitMouse, ATK A9 Air
    0x373B1344,  // ATK HUB: BitMouse, ATK F1 V3 ULTIMATE
    0x373B1345,  // ATK HUB: BitMouse, ATK F1 V3 ULTIMATE+
    0x373B1346,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-M1
    0x373B1347,  // ATK HUB: BitMouse, Wireless mouse 8k NANO dongle-M1
    0x373B1348,  // ATK HUB: BitMouse, Wireless mouse 8k NANO dongle-M1
    0x373B134B,  // ATK HUB: BitMouse, Wireless mouse 8k dongle
    0x373B134C,  // ATK HUB: BitMouse, Mouse
    0x373B134D,  // ATK HUB: BitMouse, ATK A9 SE 3.0 NK
    0x373B134E,  // ATK HUB: BitMouse, ATK A9 3.0 NK
    0x373B134F,  // ATK HUB: BitMouse, ATK A9 Plus 3.0 NK
    0x373B1350,  // ATK HUB: BitMouse, ATK A9 Pro Max 3.0 NK
    0x373B1357,  // ATK HUB: BitMouse, Mouse
    0x373B135B,  // ATK HUB: BitMouse, VXE R1 S NK
    0x373B135C,  // ATK HUB: BitMouse, VXE R1 NK
    0x373B135D,  // ATK HUB: BitMouse, VXE V3 NK
    0x373B135E,  // ATK HUB: BitMouse, Mouse
    0x373B1366,  // ATK HUB: BitMouse, VXE V3 Silent NK
    0x373B1367,  // ATK HUB: BitMouse, VXE V3 Pro Silent NK
    0x373B1368,  // ATK HUB: BitMouse, VXE R1 SE+
    0x373B1369,  // ATK HUB: BitMouse, Mouse
    0x373B1371,  // ATK HUB: BitMouse, Mouse
    0x373B1374,  // ATK HUB: BitMouse, Mouse
    0x373B1375,  // ATK HUB: BitMouse, Wireless mouse 8k dongle-O
    0x373B2151,  // ATK HUB: Hechi
    0x373B2152,  // ATK HUB: Hechi
    0x373B215E,  // ATK HUB: Hechi
    0x37700136,  // Hitscan Control: DriverCore, Hyperlight X
    0x37700194,  // Hitscan Control: DriverCore, Hyperlight N
    0x37700300,  // Hitscan Control: DriverCore, Hitscan Hitscan136/Hitscan194
    0x3770F101,  // Hitscan Control: DriverCore, Hitscan Hitscan
    0x3770F301,  // Hitscan Control: DriverCore, Hitscan Hitscan
};

inline bool IsNotCompx(uint16_t vendorId, uint16_t productId) {
    const uint32_t key = (uint32_t)vendorId << 16 | productId;
    return std::binary_search(std::begin(kNotCompx), std::end(kNotCompx), key);
}

}  // namespace kysona
