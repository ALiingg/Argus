#pragma once
// Percent shown for a device whose level is worked out from its battery voltage (percentFromVoltage), such as
// Logitech G headsets read over ADC_MEASUREMENT (G PRO X Wireless 046D:0ABA, G733, G533...). Their voltage ->
// percent tables are discharge curves. While a cable is in, the charger holds the terminal voltage well above
// the resting voltage, so on a discharge curve a headset at 20% (about 4.00 V on the charger) reads as 85%.
//
// Where G HUB's power model has a charging curve (pro_x_wireless_headset_battery.xml, <charging
// format="charging_topping">), that curve is used while charging, as G HUB does: voltage rises with the charge
// up to about 4.27 V (87%), then the charger tops the cell off at constant voltage and the voltage falls back to
// about 4.21 V as it reaches 100%. Which side of that peak the reading is on is told from the highest voltage
// seen during this charge. Without a charging curve, the level from before the cable went in is raised at a
// steady rate, never above what the voltage says.
//
// While charging the level never goes down, and it rises no faster than a battery charges (kMaxRisePerMin), so
// the jump in voltage when the cable goes in and the noise of single readings do not show. For a short time after
// unplugging, while the voltage settles, the reading is not allowed above the last value shown while charging.
// Plain C++ so it can be tested without Windows.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace voltage_charge {

enum class Curve : unsigned char { None, ProXWireless };

constexpr double kPctPerHour = 35.0;                             // fallback without a curve: ~2 h 50 min to full
constexpr double kMaxRisePerMin = 1.0;                           // the PRO X charges at ~0.6 % a minute
constexpr std::uint64_t kSettleMs = 20ull * 60 * 1000;           // voltage still high after unplugging
constexpr std::uint64_t kMaxIdleAgeMs = 12ull * 60 * 60 * 1000;  // older idle readings are not used
constexpr int kToppingPeakMv = 4255;  // a charge that reached this has entered the constant-voltage phase
constexpr int kToppingDropMv = 6;     // ...and is past the peak once the voltage is this far below it

// Linear interpolation over points sorted by mv (either direction); clamped at the ends.
inline int Lerp(int mv, const int* v, const int* p, int n) {
    bool rising = v[n - 1] > v[0];
    auto before = [&](int a, int b) { return rising ? a <= b : a >= b; };
    if (before(mv, v[0])) return p[0];
    if (before(v[n - 1], mv)) return p[n - 1];
    for (int i = 1; i < n; i++)
        if (before(mv, v[i])) {
            if (v[i] == v[i - 1]) return p[i];
            return p[i - 1] + (p[i] - p[i - 1]) * (mv - v[i - 1]) / (v[i] - v[i - 1]);
        }
    return p[n - 1];
}

// G HUB pro_x_wireless_headset_battery.xml, <charging format="charging_topping">: every point, voltage
// in mV made monotonic (one point per voltage), charge in tenths of a percent. Generated from the XML.
inline int ProXChargingTenths(int mv, bool topping) {
    static const int av[] = {
        3444, 3532, 3590, 3635, 3670, 3700, 3726, 3749, 3770, 3789, 3806, 3822,
        3836, 3850, 3862, 3874, 3885, 3895, 3903, 3910, 3915, 3918, 3921, 3923,
        3925, 3926, 3928, 3929, 3931, 3932, 3934, 3935, 3937, 3939, 3940, 3942,
        3944, 3946, 3948, 3949, 3951, 3953, 3955, 3957, 3959, 3961, 3963, 3965,
        3967, 3969, 3971, 3973, 3975, 3976, 3978, 3980, 3982, 3983, 3985, 3987,
        3989, 3990, 3992, 3993, 3995, 3996, 3998, 4000, 4001, 4002, 4004, 4005,
        4006, 4008, 4009, 4010, 4011, 4012, 4013, 4014, 4015, 4016, 4017, 4018,
        4019, 4020, 4021, 4022, 4023, 4024, 4025, 4026, 4027, 4028, 4029, 4030,
        4031, 4032, 4033, 4034, 4035, 4036, 4037, 4038, 4039, 4040, 4041, 4042,
        4043, 4044, 4045, 4046, 4047, 4048, 4049, 4050, 4051, 4052, 4053, 4054,
        4055, 4056, 4057, 4058, 4059, 4060, 4061, 4062, 4063, 4064, 4065, 4066,
        4067, 4068, 4069, 4070, 4071, 4072, 4073, 4074, 4075, 4076, 4077, 4078,
        4079, 4080, 4081, 4082, 4083, 4084, 4085, 4086, 4087, 4089, 4090, 4091,
        4092, 4093, 4094, 4096, 4097, 4098, 4099, 4100, 4102, 4103, 4104, 4105,
        4106, 4108, 4109, 4110, 4112, 4113, 4114, 4115, 4117, 4118, 4119, 4121,
        4122, 4123, 4125, 4126, 4128, 4129, 4130, 4132, 4133, 4135, 4136, 4138,
        4139, 4141, 4142, 4144, 4145, 4147, 4148, 4150, 4151, 4153, 4154, 4156,
        4158, 4159, 4161, 4163, 4164, 4166, 4168, 4169, 4171, 4173, 4175, 4176,
        4178, 4180, 4182, 4184, 4185, 4187, 4189, 4191, 4193, 4195, 4197, 4199,
        4201, 4202, 4204, 4206, 4208, 4210, 4212, 4214, 4216, 4218, 4220, 4222,
        4224, 4226, 4228, 4230, 4232, 4234, 4236, 4238, 4241, 4243, 4245, 4248,
        4250, 4253, 4255, 4258, 4261, 4263, 4266, 4269, 4272, 4275,
    };
    static const int ap[] = {
        2, 5, 7, 10, 13, 15, 18, 21, 24, 27, 29, 32,
        35, 38, 41, 44, 47, 50, 53, 55, 58, 61, 64, 67,
        70, 73, 76, 79, 82, 85, 88, 91, 94, 97, 100, 103,
        106, 108, 111, 114, 117, 120, 123, 126, 129, 132, 135, 138,
        141, 144, 147, 150, 153, 156, 159, 162, 165, 168, 171, 174,
        177, 180, 183, 186, 189, 192, 195, 198, 201, 204, 207, 210,
        213, 216, 219, 222, 225, 228, 231, 234, 237, 240, 246, 249,
        252, 258, 261, 267, 270, 276, 282, 285, 291, 297, 303, 309,
        315, 318, 324, 331, 337, 340, 346, 352, 358, 361, 367, 370,
        376, 382, 385, 388, 394, 397, 403, 406, 409, 415, 418, 422,
        428, 431, 434, 437, 440, 443, 449, 452, 455, 458, 461, 464,
        467, 470, 473, 476, 479, 482, 485, 489, 492, 495, 498, 501,
        504, 507, 510, 513, 516, 519, 522, 525, 528, 531, 534, 538,
        541, 544, 547, 550, 553, 556, 559, 562, 565, 568, 571, 574,
        577, 580, 584, 587, 590, 593, 596, 599, 602, 605, 608, 611,
        614, 617, 621, 624, 627, 630, 633, 636, 639, 642, 645, 648,
        651, 655, 658, 661, 664, 667, 670, 673, 676, 679, 682, 686,
        689, 692, 695, 698, 701, 704, 707, 711, 714, 717, 720, 723,
        726, 729, 732, 736, 739, 742, 745, 748, 751, 754, 758, 761,
        764, 767, 770, 773, 777, 780, 783, 786, 789, 792, 795, 799,
        802, 805, 808, 811, 814, 818, 821, 824, 827, 830, 834, 837,
        840, 843, 846, 849, 853, 856, 859, 862, 865, 869,
    };
    static const int dv[] = {
        4273, 4271, 4264, 4263, 4262, 4257, 4254, 4250, 4249, 4247, 4242, 4241,
        4238, 4234, 4232, 4227, 4225, 4224, 4223, 4222, 4219, 4218, 4214, 4212,
        4211, 4210, 4209, 4207, 4206,
    };
    static const int dp[] = {
        872, 878, 886, 889, 892, 902, 905, 909, 914, 918, 925, 933,
        935, 943, 950, 958, 959, 965, 966, 968, 976, 981, 982, 986,
        990, 993, 997, 998, 1000,
    };
    return topping ? Lerp(mv, dv, dp, 29) : Lerp(mv, av, ap, 262);
}

inline int ProXChargingPercent(int mv, bool topping) { return (ProXChargingTenths(mv, topping) + 5) / 10; }

struct State {
    int idlePct = -1;               // last settled reading while not charging
    std::uint64_t idleAt = 0;
    std::uint64_t chargeStart = 0;  // 0: not charging
    int peakMv = 0;                 // highest voltage seen during this charge
    double chargeExact = -1;        // level shown while charging, unrounded (-1: none yet)
    std::uint64_t chargeAt = 0;     // when it was last set
    int chargeShown = -1;           // last value shown while charging
    std::uint64_t unpluggedAt = 0;  // 0: not settling
};

// `reading` is the percent from the discharge curve (0..100), `mv` the voltage it came from.
// Returns the percent to show.
inline int Adjust(State& st, bool charging, bool full, int reading, int mv, Curve curve, std::uint64_t nowMs) {
    if (reading < 0 || reading > 100) return reading;
    if (charging) {
        st.unpluggedAt = 0;
        bool idleOk = st.idlePct >= 0 && nowMs - st.idleAt <= kMaxIdleAgeMs;
        if (!st.chargeStart) {
            st.chargeStart = nowMs;
            st.peakMv = 0;
            st.chargeExact = idleOk ? st.idlePct : -1;  // the rise is counted from the level before the cable,
            st.chargeAt = idleOk ? st.idleAt : nowMs;   // since it was read
        }
        double target;
        if (full) {
            target = 100;
        } else if (curve == Curve::ProXWireless && mv > 0) {
            st.peakMv = std::max(st.peakMv, mv);
            bool topping = st.peakMv >= kToppingPeakMv && mv <= st.peakMv - kToppingDropMv;
            target = ProXChargingTenths(mv, topping) / 10.0;
        } else if (idleOk) {
            double hours = (double)(nowMs - st.chargeStart) / 3600000.0;
            target = std::min(st.idlePct + hours * kPctPerHour, (double)reading);
        } else {
            target = reading;  // no reference: as read
        }
        double exact = target;
        if (st.chargeExact >= 0) {
            exact = std::max(exact, st.chargeExact);  // a battery does not drop on the charger
            if (!full) exact = std::min(exact, st.chargeExact + (double)(nowMs - st.chargeAt) / 60000.0 * kMaxRisePerMin);
        }
        st.chargeExact = std::clamp(exact, 0.0, 100.0);
        st.chargeAt = nowMs;
        st.chargeShown = (int)std::lround(st.chargeExact);
        return st.chargeShown;
    }
    if (st.chargeStart) {  // cable just came out
        st.chargeStart = 0;
        st.chargeExact = -1;
        if (st.chargeShown >= 0) st.unpluggedAt = nowMs;
    }
    if (st.unpluggedAt && nowMs - st.unpluggedAt < kSettleMs) {
        int shown = std::min(reading, st.chargeShown);
        st.idlePct = shown;  // the inflated reading is not kept as the reference
        st.idleAt = nowMs;
        return shown;
    }
    st.unpluggedAt = 0;
    st.chargeShown = -1;
    st.idlePct = reading;
    st.idleAt = nowMs;
    return reading;
}

}  // namespace voltage_charge
