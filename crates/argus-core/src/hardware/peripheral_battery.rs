//! Wireless / USB / Bluetooth peripheral battery telemetry backed by the native
//! `argus-peripheral-battery` driver engine.
//!
//! Probing HID / Bluetooth receivers can take 1–2 seconds, so all I/O runs on a
//! single low-frequency background worker thread (`argus-peripheral-battery`).
//! `HardwareTracker::sample()` only reads the latest cached snapshot with zero
//! blocking on the main 1 Hz sampling loop.

use std::collections::HashMap;
use std::sync::Arc;
#[cfg(windows)]
use std::sync::atomic::{AtomicBool, Ordering};
#[cfg(windows)]
use std::sync::{Condvar, Mutex, OnceLock, RwLock};
#[cfg(windows)]
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use argus_peripheral_battery::RawPeripheralBattery;
use serde::{Deserialize, Serialize};

/// Background polling interval between automatic peripheral battery probes.
#[cfg(windows)]
const POLL_INTERVAL: Duration = Duration::from_secs(30);

/// One battery cell/component of a multi-battery peripheral (e.g. Left / Right / Case).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, rename_all = "camelCase")]
pub struct PeripheralBatteryComponent {
    pub name: String,
    pub percent: Option<u8>,
    pub charging: bool,
    pub full: bool,
}

/// Normalized telemetry for one wireless/USB/Bluetooth peripheral battery.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, rename_all = "camelCase")]
pub struct PeripheralBatteryStats {
    /// Stable driver identity (e.g. `"razer:00C1"`, `"blackshark:0577"`).
    pub key: String,
    /// Human-readable device name.
    pub name: String,
    /// Connection transport label (e.g. `"2.4 GHz receiver"`, `"Bluetooth"`).
    pub via: String,
    /// Machine-readable kind: `"mouse"` | `"headset"` | `"keyboard"` | `"gamepad"` |
    /// `"phone"` | `"microphone"` | `"speaker"` | `"other"`.
    pub kind: String,
    /// 0–100 when known (including last-known reading while asleep).
    pub percent: Option<u8>,
    /// Extra text breakdown (e.g. `"L 80%, R 75%, case 40%"`).
    pub detail: String,
    /// Coarse level text when the device does not report an exact percentage.
    pub level_text: String,
    /// Optional driver note.
    pub note: String,
    /// `"charging"` | `"full"` | `"asleep"` | `"discharging"`.
    pub state: String,
    pub charging: bool,
    pub full: bool,
    pub asleep: bool,
    pub connected: bool,
    /// Battery voltage in millivolts when reported by the device.
    pub millivolts: Option<u32>,
    /// USB / Bluetooth HID vendor ID when known.
    pub vid: u16,
    /// Design capacity in mWh when reported by the hardware.
    pub design_capacity_mwh: Option<u32>,
    /// Full-charge capacity in mWh when reported by the hardware.
    pub full_capacity_mwh: Option<u32>,
    /// Individual battery components for multi-battery devices.
    pub batteries: Vec<PeripheralBatteryComponent>,
    /// Unix timestamp in milliseconds when this reading was last observed.
    pub updated_at_ms: u64,
}

#[derive(Debug, Clone)]
struct CachedReading {
    percent: Option<u8>,
    millivolts: Option<u32>,
    detail: String,
    level_text: String,
    batteries: Vec<PeripheralBatteryComponent>,
    updated_at_ms: u64,
}

fn valid_percent(p: i32) -> Option<u8> {
    (0..=100).contains(&p).then_some(p as u8)
}

/// Reconciles one raw driver poll against the last-known cache so sleeping
/// wireless peripherals keep showing their last valid battery level while their
/// receiver remains attached.
fn reconcile_readings(
    raw: Vec<RawPeripheralBattery>,
    cache: &mut HashMap<String, CachedReading>,
    now_ms: u64,
) -> Vec<PeripheralBatteryStats> {
    let mut out = Vec::with_capacity(raw.len());
    let mut present_keys = HashMap::with_capacity(raw.len());

    for d in raw {
        if d.unsupported || d.key.is_empty() {
            continue;
        }
        present_keys.insert(d.key.clone(), ());

        let live_percent = valid_percent(d.percent);
        let live_mv = (d.millivolts > 0).then_some(d.millivolts as u32);
        let live_batteries: Vec<PeripheralBatteryComponent> = d
            .batteries
            .into_iter()
            .map(|b| PeripheralBatteryComponent {
                name: b.name,
                percent: valid_percent(b.percent),
                charging: b.charging,
                full: b.full,
            })
            .collect();

        let has_live_level = live_percent.is_some()
            || !d.level_text.is_empty()
            || live_batteries.iter().any(|b| b.percent.is_some());

        let (percent, millivolts, detail, level_text, batteries, updated_at_ms, asleep, connected) =
            if d.connected && !d.asleep && has_live_level {
                let entry = CachedReading {
                    percent: live_percent,
                    millivolts: live_mv,
                    detail: d.detail.clone(),
                    level_text: d.level_text.clone(),
                    batteries: live_batteries.clone(),
                    updated_at_ms: now_ms,
                };
                cache.insert(d.key.clone(), entry);
                (
                    live_percent,
                    live_mv,
                    d.detail,
                    d.level_text,
                    live_batteries,
                    now_ms,
                    false,
                    true,
                )
            } else if let Some(prev) = cache.get(&d.key) {
                // Device went to sleep or receiver momentarily lost link: preserve
                // last known battery level and mark as asleep instead of vanishing.
                (
                    live_percent.or(prev.percent),
                    live_mv.or(prev.millivolts),
                    if d.detail.is_empty() {
                        prev.detail.clone()
                    } else {
                        d.detail
                    },
                    if d.level_text.is_empty() {
                        prev.level_text.clone()
                    } else {
                        d.level_text
                    },
                    if live_batteries.is_empty() {
                        prev.batteries.clone()
                    } else {
                        live_batteries
                    },
                    prev.updated_at_ms,
                    true,
                    d.connected,
                )
            } else if d.connected && has_live_level {
                // Connected + asleep with a valid reading on first sight.
                let entry = CachedReading {
                    percent: live_percent,
                    millivolts: live_mv,
                    detail: d.detail.clone(),
                    level_text: d.level_text.clone(),
                    batteries: live_batteries.clone(),
                    updated_at_ms: now_ms,
                };
                cache.insert(d.key.clone(), entry);
                (
                    live_percent,
                    live_mv,
                    d.detail,
                    d.level_text,
                    live_batteries,
                    now_ms,
                    d.asleep,
                    true,
                )
            } else {
                // Receiver plugged in for a switched-off/sleeping device with no reading yet.
                continue;
            };

        let full = d.full || (d.charging && percent == Some(100));
        let state = if asleep {
            "asleep"
        } else if full {
            "full"
        } else if d.charging {
            "charging"
        } else {
            "discharging"
        };

        out.push(PeripheralBatteryStats {
            key: d.key,
            name: if d.name.is_empty() {
                "Wireless Device".to_owned()
            } else {
                d.name
            },
            via: d.via,
            kind: if d.kind.is_empty() {
                "other".to_owned()
            } else {
                d.kind
            },
            percent,
            detail,
            level_text,
            note: d.note,
            state: state.to_owned(),
            charging: d.charging && !asleep,
            full: full && !asleep,
            asleep,
            connected,
            millivolts,
            vid: d.vid,
            design_capacity_mwh: (d.has_capacity && d.design_capacity_mwh > 0)
                .then_some(d.design_capacity_mwh),
            full_capacity_mwh: (d.has_capacity && d.full_charge_capacity_mwh > 0)
                .then_some(d.full_charge_capacity_mwh),
            batteries,
            updated_at_ms,
        });
    }

    // Forget cache entries whose hardware/receiver was physically unplugged.
    cache.retain(|k, _| present_keys.contains_key(k));

    out.sort_by(|a, b| a.name.cmp(&b.name).then_with(|| a.key.cmp(&b.key)));
    out
}

#[cfg(windows)]
struct PeripheralBatteryHub {
    latest: RwLock<Arc<Vec<PeripheralBatteryStats>>>,
    wake: (Mutex<u64>, Condvar),
    stopped: AtomicBool,
}

#[cfg(windows)]
static HUB: OnceLock<Arc<PeripheralBatteryHub>> = OnceLock::new();

#[cfg(windows)]
fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

#[cfg(windows)]
fn hub() -> &'static Arc<PeripheralBatteryHub> {
    HUB.get_or_init(|| {
        let hub = Arc::new(PeripheralBatteryHub {
            latest: RwLock::new(Arc::new(Vec::new())),
            wake: (Mutex::new(0), Condvar::new()),
            stopped: AtomicBool::new(false),
        });
        let worker_hub = Arc::clone(&hub);
        let _ = std::thread::Builder::new()
            .name("argus-peripheral-battery".into())
            .spawn(move || {
                crate::privilege::lower_current_thread_priority();
                let mut cache: HashMap<String, CachedReading> = HashMap::new();
                let mut seen_gen = 0u64;
                loop {
                    if worker_hub.stopped.load(Ordering::Acquire) {
                        break;
                    }
                    let raw = argus_peripheral_battery::poll();
                    if worker_hub.stopped.load(Ordering::Acquire) {
                        break;
                    }
                    let next = reconcile_readings(raw, &mut cache, now_unix_ms());
                    if let Ok(mut guard) = worker_hub.latest.write() {
                        *guard = Arc::new(next);
                    }
                    let (lock, cv) = &worker_hub.wake;
                    let mut guard = lock.lock().unwrap();
                    if *guard == seen_gen && !worker_hub.stopped.load(Ordering::Acquire) {
                        let (g, _) = cv.wait_timeout(guard, POLL_INTERVAL).unwrap();
                        guard = g;
                    }
                    seen_gen = *guard;
                }
                argus_peripheral_battery::shutdown();
            });
        hub
    })
}

/// Wakes the background peripheral battery worker to re-probe immediately.
pub fn request_peripheral_battery_refresh() {
    #[cfg(windows)]
    if let Some(hub) = HUB.get() {
        let (lock, cv) = &hub.wake;
        let mut guard = lock.lock().unwrap();
        *guard = guard.wrapping_add(1);
        cv.notify_all();
    }
}

/// Signals the background peripheral battery worker to stop cleanly on exit.
pub fn shutdown_peripheral_battery() {
    #[cfg(windows)]
    if let Some(hub) = HUB.get() {
        hub.stopped.store(true, Ordering::Release);
        let (lock, cv) = &hub.wake;
        let mut guard = lock.lock().unwrap();
        *guard = guard.wrapping_add(1);
        cv.notify_all();
    }
}

#[cfg(windows)]
pub(crate) struct PeripheralBatteryTracker;

#[cfg(windows)]
impl PeripheralBatteryTracker {
    pub fn new() -> Self {
        let _ = hub();
        Self
    }

    pub fn sample(&mut self) -> Vec<PeripheralBatteryStats> {
        hub()
            .latest
            .read()
            .map(|guard| (**guard).clone())
            .unwrap_or_default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use argus_peripheral_battery::RawBatteryComponent;

    fn sample_raw(key: &str, name: &str, percent: i32, connected: bool) -> RawPeripheralBattery {
        RawPeripheralBattery {
            key: key.to_owned(),
            name: name.to_owned(),
            via: "2.4 GHz receiver".to_owned(),
            kind: "mouse".to_owned(),
            percent,
            connected,
            vid: 0x1532,
            ..Default::default()
        }
    }

    #[test]
    fn preserves_last_known_percent_when_mouse_sleeps() {
        let mut cache = HashMap::new();
        let first = reconcile_readings(
            vec![sample_raw("razer:00C1", "Razer Viper V3 Pro", 42, true)],
            &mut cache,
            1000,
        );
        assert_eq!(first.len(), 1);
        assert_eq!(first[0].percent, Some(42));
        assert_eq!(first[0].state, "discharging");
        assert!(!first[0].asleep);

        // Mouse enters sleep: receiver still present, percent = -1, connected = false
        let second = reconcile_readings(
            vec![sample_raw("razer:00C1", "Razer Viper V3 Pro", -1, false)],
            &mut cache,
            31_000,
        );
        assert_eq!(second.len(), 1);
        assert_eq!(second[0].percent, Some(42));
        assert_eq!(second[0].state, "asleep");
        assert!(second[0].asleep);
        assert_eq!(second[0].updated_at_ms, 1000);

        // Receiver unplugged: removed from list and cache
        let third = reconcile_readings(vec![], &mut cache, 61_000);
        assert!(third.is_empty());
        assert!(cache.is_empty());
    }

    #[test]
    fn filters_unsupported_and_keeps_multi_battery_components() {
        let mut cache = HashMap::new();
        let mut earbuds = sample_raw("airpods:1", "AirPods Pro", 80, true);
        earbuds.kind = "headset".to_owned();
        earbuds.charging = true;
        earbuds.batteries = vec![
            RawBatteryComponent {
                name: "Left".to_owned(),
                percent: 80,
                charging: false,
                full: false,
            },
            RawBatteryComponent {
                name: "Case".to_owned(),
                percent: 100,
                charging: true,
                full: true,
            },
        ];
        let mut unsupported = sample_raw("unsup:1", "Wired Keyboard", -1, true);
        unsupported.unsupported = true;

        let out = reconcile_readings(vec![earbuds, unsupported], &mut cache, 5000);
        assert_eq!(out.len(), 1);
        assert_eq!(out[0].state, "charging");
        assert_eq!(out[0].batteries.len(), 2);
        assert_eq!(out[0].batteries[0].percent, Some(80));
        assert!(out[0].batteries[1].full);
    }
}
