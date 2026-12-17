//! Rules: the priority, efficiency mode, and CPU Set given to processes
//! by name, smart CPU scheduling for X3D / hybrid CPUs, and how often each
//! rule was applied, denied or failed.
use argus_core::actions::Priority;
use argus_core::hardware::CpuSetPreset;
use argus_core::rules::{CpuSchedulingPolicy, ProcessRule, RuleStats};

use super::super::section_rail::SectionCard;
use super::*;
use crate::frontend::backend::settings_edit;
use crate::frontend::widgets::{ButtonExt, Field, ToastKind, Tone};

/// The priorities a rule can give, highest first, each with the text that
/// names it.
const RULE_PRIORITIES: [(Priority, &str); 6] = [
    (Priority::Realtime, "processes.priority.realtime"),
    (Priority::High, "processes.priority.high"),
    (Priority::AboveNormal, "processes.priority.aboveNormal"),
    (Priority::Normal, "processes.priority.normal"),
    (Priority::BelowNormal, "processes.priority.belowNormal"),
    (Priority::Idle, "processes.priority.idle"),
];

impl Desktop {
    // ---- Rules ------------------------------------------------------------------

    fn add_rule(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(input) = self.overlay.inputs.get("ruleDraft").cloned() else {
            return;
        };
        let name = input.read(cx).value().trim().to_owned();
        if name.is_empty() {
            return;
        }
        let in_flight = self.awaits(&Answer::Settings);
        if settings_edit::rule_shown_now(&self.held.settings.rules, &name, in_flight).is_some() {
            self.overlay.errors.insert(
                "ruleDraft".into(),
                tr!("settings.rules.exists", name = name).into(),
            );
            cx.notify();
            return;
        }
        let id = format!(
            "native-{}",
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap_or_default()
                .as_nanos()
        );
        let default_game_preset = self
            .snapshot
            .as_ref()
            .and_then(|s| s.hardware.cpu.default_game_preset());
        let rule = ProcessRule {
            id: id.clone(),
            name,
            enabled: true,
            priority: None,
            efficiency: if default_game_preset.is_some() {
                None
            } else {
                Some(true)
            },
            cpu_set: default_game_preset,
        };
        // Shown once saved; a rule the program has already is shown instead.
        self.nav.focus_rule = Some((id, Instant::now()));
        self.edit_settings(settings_edit::add_rule(rule), window, cx);
        input.update(cx, |state, cx| state.set_value("", window, cx));
        self.overlay.errors.remove("ruleDraft");
        cx.notify();
    }

    pub(in crate::frontend) fn add_game_folders(
        &mut self,
        folders: Vec<String>,
        from_scan: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let mut additions = Vec::new();
        let existing: Vec<String> = self
            .held
            .settings
            .cpu_scheduling
            .game_folders
            .iter()
            .map(|f| argus_core::rules::normalize_game_folder_display(f).to_lowercase())
            .collect();
        for raw in folders {
            let clean = argus_core::rules::normalize_game_folder_display(&raw);
            if clean.is_empty() {
                continue;
            }
            let lower = clean.to_lowercase();
            if existing.contains(&lower)
                || additions
                    .iter()
                    .any(|added: &String| added.to_lowercase() == lower)
            {
                continue;
            }
            additions.push(clean);
        }
        if additions.is_empty() {
            self.notify_toast(
                ToastKind::Info,
                label(if from_scan {
                    "settings.rules.gameFolders.scanNone"
                } else {
                    "settings.rules.gameFolders.exists"
                }),
            );
            return;
        }
        let added_count = additions.len();
        let first = additions[0].clone();
        self.update_cpu_scheduling(
            move |policy| {
                for folder in &additions {
                    let lower = folder.to_lowercase();
                    if !policy
                        .game_folders
                        .iter()
                        .any(|f| argus_core::rules::normalize_game_folder_display(f).to_lowercase() == lower)
                    {
                        policy.game_folders.push(folder.clone());
                    }
                }
            },
            window,
            cx,
        );
        let toast = if from_scan {
            tr!("settings.rules.gameFolders.scanAdded", count = added_count)
        } else {
            tr!("settings.rules.gameFolders.added", path = first)
        };
        self.notify_toast(ToastKind::Success, toast);
    }

    /// Saves the rules with `change` made to the rule `id`.
    fn update_rule(
        &mut self,
        id: &str,
        change: impl Fn(&mut ProcessRule) + 'static,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let id = id.to_owned();
        let edit = settings_edit::rules(move |rules| {
            for rule in rules.iter_mut().filter(|rule| rule.id == id) {
                change(rule);
            }
        });
        self.edit_settings(edit, window, cx);
    }

    /// Saves the CPU scheduling policy with `change` applied.
    fn update_cpu_scheduling(
        &mut self,
        change: impl Fn(&mut CpuSchedulingPolicy) + 'static,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.edit_settings(settings_edit::cpu_scheduling(change), window, cx);
    }

    pub(super) fn rule_cards(
        &mut self,
        cards: &mut Vec<SectionCard>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let p = self.nav.palette;
        let cpu_presets = self
            .snapshot
            .as_ref()
            .map(|s| s.hardware.cpu.available_presets())
            .unwrap_or_default();
        let policy = self.held.settings.cpu_scheduling.clone();
        let status = self.held.scheduling_status.get().cloned();
        let status_line = if let Some(status) = status.as_ref() {
            if !status.active_games.is_empty() {
                tr!(
                    "settings.rules.scheduling.statusActive",
                    games = status.active_games.join(", "),
                    count = status.offloaded_count
                )
            } else if policy.offload_high_cpu && policy.only_when_game_running {
                label("settings.rules.scheduling.statusStandby")
            } else if policy.offload_high_cpu {
                tr!(
                    "settings.rules.scheduling.statusAlways",
                    count = status.offloaded_count
                )
            } else {
                label("settings.rules.scheduling.desc")
            }
        } else {
            label("settings.rules.scheduling.desc")
        };
        let offload_toggle = self.toggle(
            "cpu-scheduling-offload",
            label("settings.rules.scheduling.title"),
            policy.offload_high_cpu,
            false,
            |this, on, window, cx| {
                this.update_cpu_scheduling(move |policy| policy.offload_high_cpu = on, window, cx);
            },
            window,
            cx,
        );
        let body = {
            let mut rows = Vec::new();
            let sub_row = |title_key: &str, control: AnyElement| {
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .gap(px(12.))
                    .child(
                        div()
                            .text_size(theme::font(12.))
                            .text_color(p.muted)
                            .child(label(title_key)),
                    )
                    .child(control)
                    .into_any_element()
            };
            rows.push(sub_row(
                "settings.rules.scheduling.onlyWhenGame",
                self.toggle(
                    "cpu-scheduling-game-only",
                    label("settings.rules.scheduling.onlyWhenGame"),
                    policy.only_when_game_running,
                    !policy.offload_high_cpu,
                    |this, on, window, cx| {
                        this.update_cpu_scheduling(
                            move |policy| policy.only_when_game_running = on,
                            window,
                            cx,
                        );
                    },
                    window,
                    cx,
                ),
            ));
            let thresholds = {
                let mut opts = vec![2.0_f32, 5.0, 10.0, 15.0, 25.0];
                if !opts.iter().any(|&v| (v - policy.high_cpu_threshold).abs() < 0.01) {
                    opts.push(policy.high_cpu_threshold);
                    opts.sort_by(f32::total_cmp);
                }
                let labels = opts
                    .iter()
                    .map(|v| tr!("settings.rules.scheduling.thresholdOption", percent = format!("{v:.0}")))
                    .collect();
                let current = opts
                    .iter()
                    .position(|&v| (v - policy.high_cpu_threshold).abs() < 0.01);
                self.select(
                    "cpu-scheduling-threshold",
                    label("settings.rules.scheduling.threshold"),
                    labels,
                    current,
                    !policy.offload_high_cpu,
                    move |this, index, window, cx| {
                        if let Some(&value) = opts.get(index) {
                            this.update_cpu_scheduling(
                                move |policy| policy.high_cpu_threshold = value,
                                window,
                                cx,
                            );
                        }
                    },
                    cx,
                )
            };
            rows.push(sub_row("settings.rules.scheduling.threshold", thresholds));
            let target_select = {
                let mut opts: Vec<Option<CpuSetPreset>> = vec![None];
                for preset in &cpu_presets {
                    opts.push(Some(preset.clone()));
                }
                if let Some(current_target) = &policy.offload_preset
                    && !opts.iter().any(|o| o.as_ref() == Some(current_target))
                {
                    opts.push(Some(current_target.clone()));
                }
                let labels = opts
                    .iter()
                    .map(|opt| match opt {
                        None => label("settings.rules.scheduling.targetAuto"),
                        Some(preset) => Self::cpu_set_label(preset),
                    })
                    .collect();
                let current = opts
                    .iter()
                    .position(|o| o.as_ref() == policy.offload_preset.as_ref());
                self.select(
                    "cpu-scheduling-target",
                    label("settings.rules.scheduling.target"),
                    labels,
                    current,
                    !policy.offload_high_cpu,
                    move |this, index, window, cx| {
                        if let Some(choice) = opts.get(index).cloned() {
                            this.update_cpu_scheduling(
                                move |policy| policy.offload_preset = choice.clone(),
                                window,
                                cx,
                            );
                        }
                    },
                    cx,
                )
            };
            rows.push(sub_row("settings.rules.scheduling.target", target_select));
            rows.push(sub_row(
                "settings.rules.scheduling.restore",
                self.toggle(
                    "cpu-scheduling-restore",
                    label("settings.rules.scheduling.restore"),
                    policy.restore_after_game,
                    !policy.offload_high_cpu,
                    |this, on, window, cx| {
                        this.update_cpu_scheduling(
                            move |policy| policy.restore_after_game = on,
                            window,
                            cx,
                        );
                    },
                    window,
                    cx,
                ),
            ));
            let default_select = {
                let mut opts: Vec<Option<CpuSetPreset>> = vec![None];
                for preset in &cpu_presets {
                    opts.push(Some(preset.clone()));
                }
                if let Some(current_default) = &policy.default_preset
                    && !opts.iter().any(|o| o.as_ref() == Some(current_default))
                {
                    opts.push(Some(current_default.clone()));
                }
                let labels = opts
                    .iter()
                    .map(|opt| match opt {
                        None => label("settings.rules.scheduling.defaultPresetNone"),
                        Some(preset) => Self::cpu_set_label(preset),
                    })
                    .collect();
                let current = opts
                    .iter()
                    .position(|o| o.as_ref() == policy.default_preset.as_ref());
                self.select(
                    "cpu-scheduling-default",
                    label("settings.rules.scheduling.defaultPreset"),
                    labels,
                    current,
                    false,
                    move |this, index, window, cx| {
                        if let Some(choice) = opts.get(index).cloned() {
                            this.update_cpu_scheduling(
                                move |policy| policy.default_preset = choice.clone(),
                                window,
                                cx,
                            );
                        }
                    },
                    cx,
                )
            };
            rows.push(sub_row("settings.rules.scheduling.defaultPreset", default_select));
            div().flex().flex_col().gap(px(8.)).children(rows).into_any_element()
        };
        cards.push(SectionCard::new(
            self.setting_card(
                "cpuScheduling",
                self.glyph("CpuIcon"),
                label("settings.rules.scheduling.title"),
                Some(status_line.into_any_element()),
                None,
                vec![offload_toggle],
                Some(body),
            ),
            [
                label("settings.rules.scheduling.title"),
                label("settings.rules.scheduling.desc"),
                label("settings.rules.scheduling.onlyWhenGame"),
                label("settings.rules.scheduling.threshold"),
                label("settings.rules.scheduling.target"),
                label("settings.rules.scheduling.restore"),
                label("settings.rules.scheduling.defaultPreset"),
                "CCD".to_owned(),
            ],
        ));
        let game_folders_card = {
            let scanning = self.overlay.busy.contains("scanGameFolders");
            let picking = self.overlay.busy.contains("pickGameFolder");
            let scan_btn = self
                .btn(
                    "game-folders-scan",
                    label("settings.rules.gameFolders.scan"),
                    None,
                    Tone::Plain,
                )
                .inert(scanning)
                .on_click(cx.listener(|this, _, window, cx| {
                    this.overlay.busy.insert("scanGameFolders".into());
                    this.request(
                        crate::app_command::AppCommand::DetectGameFolders,
                        None,
                        crate::app_command::RequestMeta::default(),
                        window,
                        cx,
                    );
                }))
                .into_any_element();
            let add_btn = self
                .btn(
                    "game-folders-add",
                    label("settings.rules.gameFolders.add"),
                    None,
                    Tone::Plain,
                )
                .inert(picking)
                .on_click(cx.listener(|this, _, window, cx| {
                    this.overlay.busy.insert("pickGameFolder".into());
                    this.request(
                        crate::app_command::AppCommand::PickPath {
                            folder: true,
                            task: None,
                        },
                        None,
                        crate::app_command::RequestMeta::default(),
                        window,
                        cx,
                    );
                }))
                .into_any_element();
            let game_preset_select = {
                let mut opts: Vec<Option<CpuSetPreset>> = vec![None];
                for preset in &cpu_presets {
                    opts.push(Some(preset.clone()));
                }
                if let Some(current_game) = &policy.game_preset
                    && !opts.iter().any(|o| o.as_ref() == Some(current_game))
                {
                    opts.push(Some(current_game.clone()));
                }
                let labels = opts
                    .iter()
                    .map(|opt| match opt {
                        None => label("settings.rules.gameFolders.presetAuto"),
                        Some(preset) => Self::cpu_set_label(preset),
                    })
                    .collect();
                let current = opts
                    .iter()
                    .position(|o| o.as_ref() == policy.game_preset.as_ref());
                self.select(
                    "game-folders-preset",
                    label("settings.rules.gameFolders.preset"),
                    labels,
                    current,
                    false,
                    move |this, index, window, cx| {
                        if let Some(choice) = opts.get(index).cloned() {
                            this.update_cpu_scheduling(
                                move |policy| policy.game_preset = choice.clone(),
                                window,
                                cx,
                            );
                        }
                    },
                    cx,
                )
            };
            let mut folder_rows: Vec<AnyElement> = vec![
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .gap(px(12.))
                    .child(
                        div()
                            .text_size(theme::font(12.))
                            .text_color(p.muted)
                            .child(label("settings.rules.gameFolders.preset")),
                    )
                    .child(game_preset_select)
                    .into_any_element(),
            ];
            if policy.game_folders.is_empty() {
                folder_rows.push(
                    div()
                        .text_size(theme::font(12.))
                        .text_color(p.muted)
                        .child(label("settings.rules.gameFolders.empty"))
                        .into_any_element(),
                );
            } else {
                for (idx, folder) in policy.game_folders.iter().enumerate() {
                    let remove_target = folder.clone();
                    let display_path = folder.clone();
                    let remove_btn = self
                        .btn_small(
                            format!("game-folder-remove-{idx}"),
                            "",
                            Some("DismissIcon"),
                            Tone::Ghost,
                        )
                        .accessibility_label(tr!(
                            "settings.rules.gameFolders.removeLabel",
                            path = display_path
                        ))
                        .tooltip(|window, cx| {
                            widgets::tooltip(
                                label("settings.rules.gameFolders.remove"),
                                window,
                                cx,
                            )
                        })
                        .on_click(cx.listener(move |this, _, window, cx| {
                            let target = remove_target.clone();
                            this.update_cpu_scheduling(
                                move |policy| {
                                    policy.game_folders.retain(|f| !f.eq_ignore_ascii_case(&target));
                                },
                                window,
                                cx,
                            );
                        }))
                        .into_any_element();
                    folder_rows.push(
                        div()
                            .flex()
                            .items_center()
                            .justify_between()
                            .gap(px(8.))
                            .px(px(8.))
                            .py(px(4.))
                            .rounded(px(4.))
                            .bg(p.layer)
                            .border_1()
                            .border_color(p.stroke)
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .overflow_hidden()
                                    .whitespace_nowrap()
                                    .text_ellipsis()
                                    .text_size(theme::font(12.))
                                    .text_color(p.ink)
                                    .child(display_path),
                            )
                            .child(remove_btn)
                            .into_any_element(),
                    );
                }
            }
            let subtitle = if policy.game_folders.is_empty() {
                label("settings.rules.gameFolders.desc")
            } else {
                tr!(
                    "settings.rules.gameFolders.configured",
                    count = policy.game_folders.len()
                )
            };
            SectionCard::new(
                self.setting_card(
                    "gameFolders",
                    self.glyph("FolderIcon"),
                    label("settings.rules.gameFolders.title"),
                    Some(subtitle.into_any_element()),
                    None,
                    vec![scan_btn, add_btn],
                    Some(
                        div()
                            .flex()
                            .flex_col()
                            .gap(px(6.))
                            .children(folder_rows)
                            .into_any_element(),
                    ),
                ),
                [
                    label("settings.rules.gameFolders.title"),
                    label("settings.rules.gameFolders.desc"),
                    label("settings.rules.gameFolders.preset"),
                    "CCD".to_owned(),
                    "Steam".to_owned(),
                ],
            )
        };
        cards.push(game_folders_card);
        let input = self.inline_input(
            "ruleDraft",
            "",
            |this, window, cx| this.add_rule(window, cx),
            window,
            cx,
        );
        let draft = input.read(cx).value().trim().to_owned();
        let add = div()
            .flex()
            .items_center()
            .gap(px(8.))
            .child(div().w(px(220.)).child(self.text_field(
                &input,
                widgets::input(&input),
                Field::Boxed,
                label("settings.rules.placeholder").into(),
                true,
                window,
                cx,
            )))
            .child(
                self.btn("rule-add", label("settings.rules.add"), None, Tone::Plain)
                    .inert(draft.is_empty())
                    .on_click(cx.listener(|this, _, window, cx| this.add_rule(window, cx))),
            )
            .into_any_element();
        cards.push(SectionCard::new(
            self.setting(
                "rules",
                self.glyph("BoltIcon"),
                label("settings.rules.title"),
                Some(label("settings.rules.desc").into_any_element()),
                self.overlay
                    .errors
                    .get("ruleDraft")
                    .map(|error| error.text.clone().into_any_element()),
                vec![add],
            ),
            [
                label("settings.rules.title"),
                label("settings.rules.desc"),
                label("settings.rules.placeholder"),
            ],
        ));
        let stats = self.held.rule_stats.get();
        for rule in &self.held.settings.rules {
            let id = rule.id.clone();
            let name = rule.name.as_str();
            let enabled = rule.enabled;
            let process = self.snapshot.as_ref().and_then(|s| {
                s.processes
                    .iter()
                    .find(|q| model::same_executable_name(&q.name, name))
            });
            let summary = if rule.priority.is_none()
                && rule.efficiency.is_none()
                && rule.cpu_set.is_none()
            {
                label("settings.rules.summary.noAction")
            } else if !enabled {
                label("settings.rules.summary.disabled")
            } else {
                let RuleStats {
                    applied,
                    denied,
                    failed,
                } = stats
                    .and_then(|stats| stats.get(&rule.id))
                    .copied()
                    .unwrap_or_default();
                if applied == 0 && denied == 0 && failed == 0 {
                    label("settings.rules.summary.notSeen")
                } else {
                    let mut parts = vec![];
                    if applied > 0 {
                        parts.push(tr!("settings.rules.summary.applied", count = applied));
                    }
                    if denied > 0 {
                        parts.push(tr!("settings.rules.summary.denied", count = denied));
                    }
                    if failed > 0 {
                        parts.push(tr!("settings.rules.summary.failed", count = failed));
                    }
                    tr!(
                        "settings.rules.summary.sentence",
                        parts = parts.join(&label("settings.rules.summary.separator"))
                    )
                }
            };
            let cpu_set = {
                let id = id.clone();
                let mut choices: Vec<Option<CpuSetPreset>> = vec![None];
                for preset in &cpu_presets {
                    choices.push(Some(preset.clone()));
                }
                if let Some(current_preset) = &rule.cpu_set
                    && !choices.iter().any(|c| c.as_ref() == Some(current_preset))
                {
                    choices.push(Some(current_preset.clone()));
                }
                let options = choices
                    .iter()
                    .map(|choice| match choice {
                        None => label("settings.rules.cpuSet.keep"),
                        Some(preset) => tr!(
                            "settings.rules.cpuSet.option",
                            target = Self::cpu_set_label(preset)
                        ),
                    })
                    .collect();
                let current = choices
                    .iter()
                    .position(|choice| choice.as_ref() == rule.cpu_set.as_ref());
                self.select(
                    format!("rule-cpuset-{id}"),
                    tr!("settings.rules.cpuSet.label", name = name),
                    options,
                    current,
                    false,
                    move |this, index, window, cx| {
                        if let Some(preset) = choices.get(index).cloned() {
                            this.update_rule(
                                &id,
                                move |rule| rule.cpu_set = preset.clone(),
                                window,
                                cx,
                            );
                        }
                    },
                    cx,
                )
            };
            // Keeping the priority comes first, then the priorities.
            let priority = {
                let id = id.clone();
                let options = std::iter::once(label("settings.rules.priority.keep"))
                    .chain(RULE_PRIORITIES.iter().map(|(_, key)| {
                        tr!("settings.rules.priority.option", priority = label(key))
                    }))
                    .collect();
                let current = match rule.priority {
                    None => Some(0),
                    Some(priority) => RULE_PRIORITIES
                        .iter()
                        .position(|(known, _)| *known == priority)
                        .map(|index| index + 1),
                };
                self.select(
                    format!("rule-priority-{id}"),
                    tr!("settings.rules.priority.label", name = name),
                    options,
                    current,
                    false,
                    move |this, index, window, cx| {
                        let priority = index.checked_sub(1).map(|index| RULE_PRIORITIES[index].0);
                        this.update_rule(&id, move |rule| rule.priority = priority, window, cx);
                    },
                    cx,
                )
            };
            let efficiency = {
                let id = id.clone();
                let current = match rule.efficiency {
                    None => 0,
                    Some(true) => 1,
                    Some(false) => 2,
                };
                self.select(
                    format!("rule-efficiency-{id}"),
                    tr!("settings.rules.efficiency.label", name = name),
                    vec![
                        label("settings.rules.efficiency.keep"),
                        label("settings.rules.efficiency.on"),
                        label("settings.rules.efficiency.off"),
                    ],
                    Some(current),
                    false,
                    move |this, index, window, cx| {
                        let efficiency = match index {
                            1 => Some(true),
                            2 => Some(false),
                            _ => None,
                        };
                        this.update_rule(&id, move |rule| rule.efficiency = efficiency, window, cx);
                    },
                    cx,
                )
            };
            let toggle = {
                let id = id.clone();
                self.toggle(
                    format!("rule-toggle-{id}"),
                    tr!("settings.rules.toggle", name = name),
                    enabled,
                    false,
                    move |this, on, window, cx| {
                        this.update_rule(&id, move |rule| rule.enabled = on, window, cx)
                    },
                    window,
                    cx,
                )
            };
            let delete = {
                let id = id.clone();
                self.btn_small(
                    format!("rule-delete-{id}"),
                    "",
                    Some("DismissIcon"),
                    Tone::Ghost,
                )
                .accessibility_label(tr!("settings.rules.deleteLabel", name = name))
                .tooltip(|window, cx| widgets::tooltip(label("settings.rules.delete"), window, cx))
                .on_click(cx.listener(move |this, _, window, cx| {
                    let id = id.clone();
                    let edit =
                        settings_edit::rules(move |rules| rules.retain(|rule| rule.id != id));
                    this.edit_settings(edit, window, cx);
                }))
                .into_any_element()
            };
            let focused = self
                .nav
                .focus_rule
                .as_ref()
                .is_some_and(|(rule, _)| *rule == id);
            let card = self.setting(
                &format!("rule-{id}"),
                self.process_icon(process, 20., cx),
                div()
                    .font_weight(theme::LABEL_WEIGHT)
                    .child(name.to_owned()),
                Some(summary.clone().into_any_element()),
                None,
                vec![cpu_set, priority, efficiency, toggle, delete],
            );
            let element = if focused {
                div()
                    .rounded(px(6.))
                    .border_1()
                    .border_color(p.accent)
                    .child(card)
                    .into_any_element()
            } else {
                card
            };
            cards.push(SectionCard::new(element, [name.to_owned(), summary]));
        }
    }
}
