#pragma once
// Plausibility rules for battery levels read through the generic paths (the HID battery usage and
// Windows' Bluetooth battery property), where the device itself is not known to any driver.

namespace battery_sanity {

// A device that answers at all is not at a true 0%: at an empty battery a mouse, keyboard or headset
// stops working long before it could report it. A 0 there comes from a battery field the device
// declares but never fills in (issue #9: a Promate SamoTri mouse always showed 0%). It is shown as
// "no reading" instead of a false empty battery. A device charging at 0% is plausible and kept.
inline int GenericLevel(int percent, bool charging) {
    if (percent < 0 || percent > 100) return -1;
    if (percent == 0 && !charging) return -1;
    return percent;
}

}  // namespace battery_sanity
