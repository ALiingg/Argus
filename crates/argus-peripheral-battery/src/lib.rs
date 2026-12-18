//! Native USB/2.4G/Bluetooth wireless peripheral battery probing engine.
//!
//! Powered by the headless driver core of
//! `krisgfx9/Wireless-Device-Battery-Monitor` (GPL-3.0).

use serde::{Deserialize, Serialize};

/// One battery cell/component of a multi-battery peripheral (e.g. Left / Right / Case).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, rename_all = "camelCase")]
pub struct RawBatteryComponent {
    pub name: String,
    pub percent: i32,
    pub charging: bool,
    pub full: bool,
}

/// Raw reading returned by `PollAllDevices()`.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, rename_all = "camelCase")]
pub struct RawPeripheralBattery {
    pub key: String,
    pub name: String,
    pub via: String,
    pub kind: String,
    pub percent: i32,
    pub detail: String,
    pub level_text: String,
    pub note: String,
    pub charging: bool,
    pub full: bool,
    pub asleep: bool,
    pub connected: bool,
    pub millivolts: i32,
    pub grace_sec: i32,
    pub vid: u16,
    pub unsupported: bool,
    pub show_last_battery_offline: bool,
    pub has_capacity: bool,
    pub design_capacity_mwh: u32,
    pub full_charge_capacity_mwh: u32,
    pub batteries: Vec<RawBatteryComponent>,
}

#[cfg(windows)]
mod ffi {
    use std::ffi::CStr;
    use std::os::raw::c_char;

    unsafe extern "C" {
        fn argus_pb_poll_json() -> *mut c_char;
        fn argus_pb_free(ptr: *mut c_char);
        fn argus_pb_shutdown();
    }

    pub fn poll_json() -> String {
        unsafe {
            let ptr = argus_pb_poll_json();
            if ptr.is_null() {
                return "[]".to_owned();
            }
            let text = CStr::from_ptr(ptr).to_string_lossy().into_owned();
            argus_pb_free(ptr);
            text
        }
    }

    pub fn shutdown() {
        unsafe {
            argus_pb_shutdown();
        }
    }
}

/// Parses the JSON emitted by the native bridge.
pub fn parse_poll_json(json: &str) -> Vec<RawPeripheralBattery> {
    serde_json::from_str(json).unwrap_or_default()
}

/// Queries every supported wireless/USB/Bluetooth peripheral once.
/// Blocking (~1–2 seconds); call from a dedicated background worker thread.
pub fn poll() -> Vec<RawPeripheralBattery> {
    #[cfg(windows)]
    {
        parse_poll_json(&ffi::poll_json())
    }
    #[cfg(not(windows))]
    {
        Vec::new()
    }
}

/// Cleanly releases background driver sessions (e.g. AirPods AAP channels) on exit.
pub fn shutdown() {
    #[cfg(windows)]
    {
        ffi::shutdown();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_device_json_with_components() {
        let sample = r#"[
            {
                "key": "razer:00C1",
                "name": "Razer Viper V3 Pro",
                "via": "Razer receiver",
                "kind": "mouse",
                "percent": 82,
                "detail": "",
                "levelText": "",
                "note": "",
                "charging": false,
                "full": false,
                "asleep": false,
                "connected": true,
                "millivolts": 4050,
                "graceSec": 0,
                "vid": 5426,
                "unsupported": false,
                "showLastBatteryOffline": false,
                "hasCapacity": false,
                "designCapacityMwh": 0,
                "fullChargeCapacityMwh": 0,
                "batteries": [
                    {"name": "Left", "percent": 80, "charging": false, "full": false},
                    {"name": "Case", "percent": 65, "charging": true, "full": false}
                ]
            }
        ]"#;
        let devices = parse_poll_json(sample);
        assert_eq!(devices.len(), 1);
        assert_eq!(devices[0].key, "razer:00C1");
        assert_eq!(devices[0].percent, 82);
        assert_eq!(devices[0].batteries.len(), 2);
        assert_eq!(devices[0].batteries[1].name, "Case");
        assert!(devices[0].batteries[1].charging);
    }

    #[cfg(windows)]
    #[test]
    fn live_poll_returns_valid_readings() {
        let devices = poll();
        for d in &devices {
            eprintln!(
                "LIVE peripheral: key={} name={} kind={} pct={} charging={} connected={} via={}",
                d.key, d.name, d.kind, d.percent, d.charging, d.connected, d.via
            );
            assert!(!d.key.is_empty());
            assert!(d.percent >= -1 && d.percent <= 100);
        }
        shutdown();
    }
}
