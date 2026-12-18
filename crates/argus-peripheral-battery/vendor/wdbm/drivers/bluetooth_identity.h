#pragma once
// Bluetooth device identity is its Windows device-container ID, not its display name.
// Keep the legacy name-based fallback only for devices reported by other drivers
// (e.g. vendor drivers), while allowing two Bluetooth controllers with identical names.
#include "../devices.h"

#include <cwctype>
#include <string>
#include <vector>

inline bool SamePhysicalDevice(const DeviceStatus& a, const DeviceStatus& b) {
    return !a.btContainer.empty() && a.btContainer == b.btContainer;
}

// The Bluetooth name of a device a vendor driver already reports as `vendorName`. Windows lets the user
// rename a Bluetooth device, which often keeps the model and adds an owner after " - ":
// "Jabra Evolve3 85" over its USB cable is "Jabra Evolve3 85 - Office" over Bluetooth. Case is ignored.
inline bool IsSameDeviceName(const std::wstring& vendorName, const std::wstring& btName) {
    if (vendorName.empty() || btName.size() < vendorName.size()) return false;
    for (size_t i = 0; i < vendorName.size(); ++i)
        if (towlower(vendorName[i]) != towlower(btName[i])) return false;
    return btName.size() == vendorName.size() || btName.compare(vendorName.size(), 3, L" - ") == 0;
}

inline bool IsDuplicateBluetoothDevice(const DeviceStatus& candidate, const std::vector<DeviceStatus>& existing) {
    for (const auto& other : existing) {
        if (other.key == candidate.key || SamePhysicalDevice(other, candidate)) return true;
        // Vendor drivers (AirPods, Galaxy Buds, Rapoo) also say via "Bluetooth", so tell
        // PollBluetooth's own entries apart by their "bt:" key instead.
        if (other.key.rfind(L"bt:", 0) != 0 && IsSameDeviceName(other.name, candidate.name)) return true;
    }
    return false;
}
