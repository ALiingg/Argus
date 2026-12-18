//! Battery and NPU performance detail views.
use super::super::super::*;
use super::{Device, HALF_MIN, MAIN_MIN, duration, missing, or_missing};
use charts::{ChartHeight, Line, Look, MetricFormat, Scale};

/// Whole-percent utilization of an NPU, or `None` when no reading is available.
pub(in crate::frontend::pages::performance) fn npu_percent(
    npu: &argus_core::hardware::NpuStats,
) -> Option<u64> {
    npu.util
        .map(f64::from)
        .filter(|v| v.is_finite())
        .map(|v| v.clamp(0., 100.).round() as u64)
}

pub(super) fn battery_state(state: &str) -> String {
    label(&format!("performance.battery.state.{state}"))
}

fn chemistry(code: &str) -> String {
    let id = match code.to_uppercase().as_str() {
        "LION" | "LI-I" => "liIon",
        "LIP" | "LIPO" => "liPoly",
        "PBAC" => "leadAcid",
        "NICD" => "niCd",
        "NIMH" => "niMh",
        "RAM" => "alkaline",
        _ if code.is_empty() => return missing(),
        _ => return code.into(),
    };
    label(&format!("performance.battery.chemistries.{id}"))
}

fn watt_hours(milliwatt_hours: Option<u32>) -> String {
    milliwatt_hours
        .map(f64::from)
        .filter(|v| *v > 0.)
        .map(|v| crate::regional::number!("{:.1} Wh", v / 1000.))
        .unwrap_or_else(missing)
}

impl Desktop {
    pub(super) fn npu_view(
        &self,
        device: &Device,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Vec<AnyElement> {
        let p = self.nav.palette;
        let Some(npu) = self
            .snapshot
            .as_deref()
            .and_then(|snap| snap.hardware.npus.get(device.index))
        else {
            return Vec::new();
        };
        let util = npu_percent(npu);
        let stats = vec![self.stat(
            label("performance.npu.utilization"),
            util.map(|v| v.to_string()).unwrap_or_else(missing),
            util.map(|_| "%".into()),
            None,
        )];
        vec![
            self.perf_head(device.title.clone(), Some(device.model.clone()), None),
            self.chart_view(
                "npu-utilization",
                &[Line::new(
                    format!("hardware.npus.{}.util", device.index),
                    p.npu,
                )],
                Some(Scale::Fixed(100.)),
                ChartHeight::Fill,
                Look::boxed(label("performance.npu.utilizationChart"))
                    .top("100%")
                    .format(MetricFormat::RoundPercent)
                    .min_height(px(MAIN_MIN)),
                cx,
            ),
            self.perf_stats(stats, Vec::new(), false, window),
        ]
    }

    pub(super) fn battery_view(
        &self,
        device: &Device,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Vec<AnyElement> {
        let p = self.nav.palette;
        let Some(battery) = self
            .snapshot
            .as_deref()
            .and_then(|snap| snap.hardware.batteries.get(device.index))
        else {
            return Vec::new();
        };
        let info = &battery.info;
        let prefix = format!("hardware.batteries.{}", device.index);
        let state = battery.state;
        let flow = label(if state == "charging" {
            "performance.battery.chargeRate"
        } else {
            "performance.battery.dischargeRate"
        });
        let health = info
            .full_capacity
            .map(f64::from)
            .zip(info.designed_capacity.map(f64::from))
            .filter(|(full, design)| *full > 0. && *design > 0.)
            .map(|(full, design)| full / design * 100.);
        let mut stats = vec![
            self.stat(
                label("performance.battery.level"),
                format!("{}", f64::from(battery.percent).round()),
                Some("%".into()),
                None,
            ),
            self.stat_element(
                label("common.status"),
                div()
                    .min_w_0()
                    .whitespace_normal()
                    .child(battery_state(state))
                    .into_any_element(),
                None,
            ),
        ];
        if let Some(rate) = battery.rate.map(f64::from) {
            stats.push(self.stat(
                flow.clone(),
                charts::watts(rate.abs() / 1000.),
                Some("W".into()),
                None,
            ));
        }
        if let Some(voltage) = battery.voltage.map(f64::from).filter(|v| *v > 0.) {
            stats.push(self.stat(
                label("performance.battery.voltage"),
                crate::regional::number!("{:.2}", voltage / 1000.),
                Some("V".into()),
                None,
            ));
        }
        if let Some(remaining) = battery.remaining.map(f64::from).filter(|v| *v > 0.) {
            stats.push(self.stat(
                label("performance.battery.remaining"),
                duration(remaining),
                None,
                None,
            ));
        }
        if let Some(health) = health {
            stats.push(self.stat(
                label("performance.battery.health"),
                format!("{}", health.round()),
                Some("%".into()),
                None,
            ));
        }
        if let Some(cycles) = info.cycle_count.filter(|v| *v > 0) {
            stats.push(self.stat(
                label("performance.battery.cycles"),
                format!("{cycles}"),
                None,
                None,
            ));
        }
        if let Some(celsius) = battery.temperature.map(f64::from).filter(|v| *v != 0.) {
            stats.push(self.stat(
                label("common.resource.temperature"),
                format!("{}", celsius.round()),
                Some("°C".into()),
                None,
            ));
        }
        let plain = |value: String| div().child(value).into_any_element();
        let mut rows = vec![
            (
                label("performance.battery.capacity"),
                plain(watt_hours(battery.capacity)),
            ),
            (
                label("performance.battery.fullCapacity"),
                plain(watt_hours(info.full_capacity)),
            ),
            (
                label("performance.battery.designCapacity"),
                plain(watt_hours(info.designed_capacity)),
            ),
            (
                label("performance.battery.chemistry"),
                plain(chemistry(&info.chemistry)),
            ),
            (
                label("performance.battery.manufacturer"),
                plain(or_missing(&info.manufacturer)),
            ),
            (
                label("performance.battery.model"),
                plain(or_missing(&info.name)),
            ),
            (
                label("performance.battery.serial"),
                plain(or_missing(&info.serial)),
            ),
        ];
        if let Some(date) = info.manufactured.as_deref().filter(|d| !d.is_empty()) {
            rows.push((
                label("performance.battery.manufactured"),
                plain(date.into()),
            ));
        }
        let model = [info.manufacturer.as_str(), info.name.as_str()]
            .into_iter()
            .filter(|part| !part.is_empty())
            .collect::<Vec<_>>()
            .join(" ");
        let mut out = vec![
            self.perf_head(label("performance.battery.title"), Some(model), None),
            self.chart_view(
                "battery-level",
                &[Line::new(format!("{prefix}.percent"), p.battery)],
                Some(Scale::Fixed(100.)),
                ChartHeight::Fill,
                Look::boxed(label("performance.battery.level"))
                    .top("100%")
                    .format(MetricFormat::RoundPercent)
                    .min_height(px(HALF_MIN)),
                cx,
            ),
        ];
        if battery.rate.is_some() {
            out.push(
                div()
                    .mt(px(18.))
                    .flex_1()
                    .flex()
                    .flex_col()
                    .child(
                        self.chart_view(
                            "battery-rate",
                            &[
                                Line::new(format!("{prefix}.rate"), p.battery)
                                    .magnitude(1. / 1000.),
                            ],
                            Some(Scale::Round {
                                floor: 5.,
                                unit: "W",
                            }),
                            ChartHeight::Fill,
                            Look::boxed(flow)
                                .format(MetricFormat::Watts)
                                .min_height(px(HALF_MIN)),
                            cx,
                        ),
                    )
                    .into_any_element(),
            );
        }
        out.push(self.perf_stats(stats, rows, false, window));
        if let Some(health) = health.filter(|h| *h < 80.) {
            out.push(self.perf_note(tr!(
                "performance.battery.wornNote",
                percent = health.round()
            )));
        }
        out
    }

    pub(super) fn peripheral_battery_view(
        &self,
        device: &Device,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Vec<AnyElement> {
        let p = self.nav.palette;
        let Some(dev) = self
            .snapshot
            .as_deref()
            .and_then(|snap| snap.hardware.peripheral_batteries.get(device.index))
        else {
            return Vec::new();
        };
        let prefix = format!("hardware.peripheralBatteries.{}", device.index);
        let state_label = label(&format!("performance.peripheral.state.{}", dev.state));
        let kind_label = match dev.kind.as_str() {
            "mouse" | "headset" | "keyboard" | "gamepad" | "phone" | "microphone" | "speaker" => {
                label(&format!("performance.peripheral.kind.{}", dev.kind))
            }
            _ => label("performance.peripheral.kind.other"),
        };

        let mut stats = vec![
            match dev.percent {
                Some(pct) => self.stat(
                    label("performance.battery.level"),
                    format!("{pct}"),
                    Some("%".into()),
                    None,
                ),
                None => self.stat(
                    label("performance.battery.level"),
                    or_missing(&dev.level_text),
                    None,
                    None,
                ),
            },
            self.stat_element(
                label("common.status"),
                div()
                    .min_w_0()
                    .whitespace_normal()
                    .child(state_label)
                    .into_any_element(),
                None,
            ),
        ];

        if let Some(mv) = dev.millivolts.filter(|v| *v > 0) {
            stats.push(self.stat(
                label("performance.battery.voltage"),
                crate::regional::number!("{:.2}", f64::from(mv) / 1000.),
                Some("V".into()),
                None,
            ));
        }

        let health = dev
            .full_capacity_mwh
            .map(f64::from)
            .zip(dev.design_capacity_mwh.map(f64::from))
            .filter(|(full, design)| *full > 0. && *design > 0.)
            .map(|(full, design)| full / design * 100.);
        if let Some(health) = health {
            stats.push(self.stat(
                label("performance.battery.health"),
                format!("{}", health.round()),
                Some("%".into()),
                None,
            ));
        }

        for part in &dev.batteries {
            let value = part
                .percent
                .map(|v| format!("{v}"))
                .unwrap_or_else(missing);
            let unit = part.percent.map(|_| "%".to_owned());
            let note = if part.full {
                Some(label("performance.peripheral.state.full"))
            } else if part.charging {
                Some(label("performance.peripheral.state.charging"))
            } else {
                None
            };
            stats.push(self.stat(part.name.clone(), value, unit, note));
        }

        let plain = |value: String| div().child(value).into_any_element();
        let mut rows = vec![
            (label("performance.peripheral.type"), plain(kind_label)),
            (
                label("performance.peripheral.connection"),
                plain(or_missing(&dev.via)),
            ),
            (
                label("performance.peripheral.deviceId"),
                plain(or_missing(&dev.key)),
            ),
        ];
        if dev.vid != 0 {
            rows.push((
                label("performance.peripheral.vendorId"),
                plain(format!("0x{:04X}", dev.vid)),
            ));
        }
        if !dev.detail.is_empty() {
            rows.push((
                label("performance.peripheral.detail"),
                plain(dev.detail.clone()),
            ));
        }
        if dev.design_capacity_mwh.is_some() || dev.full_capacity_mwh.is_some() {
            rows.push((
                label("performance.battery.fullCapacity"),
                plain(watt_hours(dev.full_capacity_mwh)),
            ));
            rows.push((
                label("performance.battery.designCapacity"),
                plain(watt_hours(dev.design_capacity_mwh)),
            ));
        }

        let refresh = self
            .btn_small(
                "peripheral-battery-refresh",
                label("performance.peripheral.refresh"),
                Some("RefreshIcon"),
                widgets::Tone::Ghost,
            )
            .accessibility_label(label("performance.peripheral.refresh"))
            .tooltip(|window, cx| {
                widgets::tooltip(label("performance.peripheral.refresh"), window, cx)
            })
            .on_click(cx.listener(|this, _, _, cx| {
                argus_core::hardware::request_peripheral_battery_refresh();
                this.notify_toast(
                    widgets::ToastKind::Info,
                    label("performance.peripheral.refreshing"),
                );
                cx.notify();
            }))
            .into_any_element();

        let mut out = vec![
            self.perf_head(
                dev.name.clone(),
                (!dev.via.is_empty()).then(|| dev.via.clone()),
                Some(refresh),
            ),
            self.chart_view(
                "peripheral-battery-level",
                &[Line::new(format!("{prefix}.percent"), p.battery)],
                Some(Scale::Fixed(100.)),
                ChartHeight::Fill,
                Look::boxed(label("performance.battery.level"))
                    .top("100%")
                    .format(MetricFormat::RoundPercent)
                    .min_height(px(HALF_MIN)),
                cx,
            ),
            self.perf_stats(stats, rows, false, window),
        ];

        if let Some(pct) = dev.percent.filter(|pct| *pct <= 20 && !dev.charging && !dev.full) {
            out.push(self.perf_note(tr!(
                "performance.peripheral.lowNote",
                percent = pct
            )));
        }
        if !dev.note.is_empty() {
            out.push(self.perf_note(dev.note.clone()));
        }
        out
    }
}
