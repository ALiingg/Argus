//! Rules that give programs a priority, efficiency mode, or CPU Set as they
//! start, plus dynamic high-CPU background offloading for multi-CCD / hybrid CPUs.

use std::collections::{HashMap, HashSet};

use serde::{Deserialize, Serialize};

#[cfg(windows)]
use crate::actions;
use crate::actions::{ActionError, Priority};
use crate::hardware::{CpuInfo, CpuSetPreset};
use crate::identity::ProcessBirthMs;
#[cfg(windows)]
use crate::process::ProcessRow;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ProcessRule {
    pub id: String,
    /// Executable file name, matched case-insensitively (`chrome.exe`).
    pub name: String,
    pub enabled: bool,
    pub priority: Option<Priority>,
    /// `Some(true)` turns efficiency mode on, `Some(false)` off.
    pub efficiency: Option<bool>,
    /// Optional CPU Set preset applied to matching processes.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cpu_set: Option<CpuSetPreset>,
}

impl ProcessRule {
    pub fn has_actions(&self) -> bool {
        self.priority.is_some() || self.efficiency.is_some() || self.cpu_set.is_some()
    }

    pub fn is_foreground_boost(&self) -> bool {
        matches!(
            self.cpu_set,
            Some(
                CpuSetPreset::X3dCcd
                    | CpuSetPreset::X3dCcdNoSmt
                    | CpuSetPreset::Ccd { index: 0 }
                    | CpuSetPreset::CcdNoSmt { index: 0 }
                    | CpuSetPreset::PerformanceCores
            )
        )
    }
}

/// Global CPU Set scheduling policy for unmatched / high-CPU background processes.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
pub struct CpuSchedulingPolicy {
    /// Move high-CPU unmatched background processes onto `offload_preset` (e.g. CCD 1 / E-cores).
    pub offload_high_cpu: bool,
    /// Only offload while at least one running process matches a foreground-boost rule (e.g. X3D CCD).
    pub only_when_game_running: bool,
    /// Total machine CPU % threshold above which a background process is offloaded.
    pub high_cpu_threshold: f32,
    /// Explicit offload target (`None` uses the CPU's natural offload target: CCD 1 or E-cores).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub offload_preset: Option<CpuSetPreset>,
    /// Optional default CPU Set applied to all newly started unmatched normal processes.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub default_preset: Option<CpuSetPreset>,
    /// Restore temporarily offloaded processes back to default once active game rules exit.
    pub restore_after_game: bool,
}

impl Default for CpuSchedulingPolicy {
    fn default() -> Self {
        Self {
            offload_high_cpu: false,
            only_when_game_running: true,
            high_cpu_threshold: 2.0,
            offload_preset: None,
            default_preset: None,
            restore_after_game: true,
        }
    }
}

impl CpuSchedulingPolicy {
    pub fn is_active(&self) -> bool {
        self.offload_high_cpu || self.default_preset.is_some()
    }
}

/// Live scheduling state reported back to the UI by [`RuleRunner`].
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
pub struct SchedulingStatus {
    pub game_active: bool,
    pub active_games: Vec<String>,
    pub offloaded_count: u32,
}

/// What a rule has done since Argus started (or since it was last edited).
#[derive(Debug, Clone, Copy, Default, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
pub struct RuleStats {
    pub applied: u32,
    /// Processes it could not change without administrator rights.
    pub denied: u32,
    /// Transport or other unexpected errors; never silently replayed.
    pub failed: u32,
}

/// Lightweight per-process input for [`RuleEngine::apply_scheduling_with`].
#[derive(Clone, Copy)]
pub struct RuleProcess<'a> {
    pub pid: u32,
    pub create_time: ProcessBirthMs,
    pub name: &'a str,
    pub cpu: f32,
    pub windows_core: bool,
}

/// Operation dispatched by [`RuleEngine::apply_scheduling_with`].
pub enum RuleAction<'a> {
    ApplyRule {
        rule: &'a ProcessRule,
        cpu_sets: Option<&'a [u32]>,
    },
    SetCpuSets {
        cpu_sets: &'a [u32],
    },
}

#[derive(Default)]
pub struct RuleEngine {
    rules: Vec<ProcessRule>,
    /// Active rule (index into `rules`) by lowercase executable name.
    by_name: HashMap<String, usize>,
    cpu_info: CpuInfo,
    policy: CpuSchedulingPolicy,
    /// Process instances already checked against explicit rules / default preset.
    seen: HashSet<(u32, ProcessBirthMs)>,
    scratch_seen: HashSet<(u32, ProcessBirthMs)>,
    /// Processes currently offloaded due to high CPU during game / background mode.
    offloaded: HashSet<(u32, ProcessBirthMs)>,
    /// Processes that already received `policy.default_preset`.
    default_applied: HashSet<(u32, ProcessBirthMs)>,
    stats: HashMap<String, RuleStats>,
    status: SchedulingStatus,
    /// Check every process on the next call, not just new ones.
    recheck: bool,
}

fn normalize_name(process_name: &str, buf: &mut String) -> String {
    buf.clear();
    if process_name.is_ascii() {
        buf.push_str(process_name);
        buf.make_ascii_lowercase();
        buf.clone()
    } else {
        process_name.to_lowercase()
    }
}

fn protected_from_offload(lower_name: &str) -> bool {
    lower_name == "dwm.exe"
        || lower_name == "audiodg.exe"
        || lower_name == "argus.exe"
        || lower_name == "argus-service.exe"
        || (lower_name.starts_with("argus-service-") && lower_name.ends_with(".exe"))
}

impl RuleEngine {
    pub fn set_cpu_info(&mut self, info: CpuInfo) {
        if self.cpu_info != info {
            self.cpu_info = info;
            self.recheck = true;
        }
    }

    pub fn set_policy(&mut self, policy: CpuSchedulingPolicy) {
        if self.policy != policy {
            self.policy = policy;
            self.default_applied.clear();
            self.recheck = true;
        }
    }

    pub fn set_rules(&mut self, rules: Vec<ProcessRule>) {
        self.by_name.clear();
        for (i, r) in rules.iter().enumerate() {
            if r.enabled && r.has_actions() {
                // The first rule for a name wins.
                self.by_name
                    .entry(r.name.trim().to_lowercase())
                    .or_insert(i);
            }
        }
        // An edited rule starts counting again.
        let old: HashMap<&str, &ProcessRule> =
            self.rules.iter().map(|r| (r.id.as_str(), r)).collect();
        self.stats.retain(|id, _| {
            rules.iter().any(|r| {
                &r.id == id
                    && old.get(id.as_str()).is_some_and(|o| {
                        o.name == r.name
                            && o.enabled == r.enabled
                            && o.priority == r.priority
                            && o.efficiency == r.efficiency
                            && o.cpu_set == r.cpu_set
                    })
            })
        });
        self.rules = rules;
        self.recheck = true;
    }

    pub fn resolve_rule_cpu_sets(&self, rule: &ProcessRule) -> Option<Vec<u32>> {
        let preset = rule.cpu_set.as_ref()?;
        let ids = self.cpu_info.resolve_cpu_set_ids(preset);
        (!ids.is_empty()).then_some(ids)
    }

    /// Applies the rules to processes that started since the last call (to all
    /// of them right after the rules changed).
    #[cfg(windows)]
    pub fn apply(&mut self, processes: &[ProcessRow]) {
        self.apply_scheduling_with(
            processes.iter().map(|p| RuleProcess {
                pid: p.pid,
                create_time: p.create_time,
                name: p.name.as_ref(),
                cpu: p.cpu,
                windows_core: p.windows_core,
            }),
            |action, pid, created| match action {
                RuleAction::ApplyRule { rule, cpu_sets } => apply_rule(rule, pid, created, cpu_sets),
                RuleAction::SetCpuSets { cpu_sets } => actions::set_cpu_sets(pid, created, cpu_sets),
            },
        );
    }

    /// Simple rule-only execution hook retained for unit tests.
    pub fn apply_with<'a>(
        &mut self,
        processes: impl IntoIterator<Item = (u32, ProcessBirthMs, &'a str)>,
        mut execute: impl FnMut(&ProcessRule, u32, ProcessBirthMs) -> Result<(), ActionError>,
    ) {
        self.apply_scheduling_with(
            processes.into_iter().map(|(pid, create_time, name)| RuleProcess {
                pid,
                create_time,
                name,
                cpu: 0.0,
                windows_core: false,
            }),
            |action, pid, created| match action {
                RuleAction::ApplyRule { rule, .. } => execute(rule, pid, created),
                RuleAction::SetCpuSets { .. } => Ok(()),
            },
        );
    }

    /// Evaluates explicit per-process rules plus dynamic background CPU Set offloading.
    pub fn apply_scheduling_with<'a>(
        &mut self,
        processes: impl IntoIterator<Item = RuleProcess<'a>>,
        mut execute: impl FnMut(RuleAction<'_>, u32, ProcessBirthMs) -> Result<(), ActionError>,
    ) {
        let rows: Vec<RuleProcess<'a>> = processes.into_iter().collect();
        if self.by_name.is_empty() && !self.policy.is_active() && self.offloaded.is_empty() {
            self.seen.clear();
            if self.seen.capacity() > 64 {
                self.seen.shrink_to_fit();
            }
            self.scratch_seen.clear();
            if self.scratch_seen.capacity() > 64 {
                self.scratch_seen.shrink_to_fit();
            }
            self.status = SchedulingStatus::default();
            self.recheck = false;
            return;
        }

        self.scratch_seen.clear();
        self.scratch_seen.reserve(rows.len());
        let mut name_buf = String::new();
        let mut active_games: Vec<String> = Vec::new();
        let mut matched_indices: Vec<Option<usize>> = Vec::with_capacity(rows.len());
        let mut normalized_names: Vec<String> = Vec::with_capacity(rows.len());

        // Pass 1: match explicit rules & detect whether any foreground-boost rule is running.
        for proc in &rows {
            let key = (proc.pid, proc.create_time);
            self.scratch_seen.insert(key);
            let lower = normalize_name(proc.name, &mut name_buf);
            let matched = self.by_name.get(&lower).copied();
            if let Some(i) = matched {
                let rule = &self.rules[i];
                if rule.is_foreground_boost() && !active_games.iter().any(|g| g.eq_ignore_ascii_case(proc.name)) {
                    active_games.push(proc.name.to_owned());
                }
                if self.recheck || !self.seen.contains(&key) {
                    let cpu_ids = self.resolve_rule_cpu_sets(rule);
                    let result = execute(
                        RuleAction::ApplyRule {
                            rule,
                            cpu_sets: cpu_ids.as_deref(),
                        },
                        proc.pid,
                        proc.create_time,
                    );
                    let stats = self.stats.entry(rule.id.clone()).or_default();
                    match result {
                        Ok(()) => stats.applied += 1,
                        Err(ActionError::AccessDenied) => stats.denied += 1,
                        Err(ActionError::NotFound) => {}
                        Err(_) => stats.failed += 1,
                    }
                }
                // Explicit rule supersedes temporary offload / default tracking.
                self.offloaded.remove(&key);
                self.default_applied.remove(&key);
            }
            matched_indices.push(matched);
            normalized_names.push(lower);
        }

        let game_active = !active_games.is_empty();
        let offload_ids: Vec<u32> = if self.policy.offload_high_cpu
            && (!self.policy.only_when_game_running || game_active)
        {
            self.policy
                .offload_preset
                .clone()
                .or_else(|| self.cpu_info.default_offload_preset())
                .map(|p| self.cpu_info.resolve_cpu_set_ids(&p))
                .unwrap_or_default()
        } else {
            Vec::new()
        };
        let default_ids: Vec<u32> = self
            .policy
            .default_preset
            .as_ref()
            .map(|p| self.cpu_info.resolve_cpu_set_ids(p))
            .unwrap_or_default();

        // Drop exited processes from tracking sets.
        self.offloaded.retain(|k| self.scratch_seen.contains(k));
        self.default_applied.retain(|k| self.scratch_seen.contains(k));

        // If offloading is currently inactive, restore previously offloaded processes.
        if offload_ids.is_empty() && !self.offloaded.is_empty() {
            let to_restore: Vec<(u32, ProcessBirthMs)> = self.offloaded.drain().collect();
            if self.policy.restore_after_game {
                for (pid, created) in to_restore {
                    let _ = execute(
                        RuleAction::SetCpuSets {
                            cpu_sets: &default_ids,
                        },
                        pid,
                        created,
                    );
                    if !default_ids.is_empty() {
                        self.default_applied.insert((pid, created));
                    }
                }
            }
        }

        // Pass 2: dynamic high-CPU background offload and default preset for unmatched processes.
        let threshold = self.policy.high_cpu_threshold.max(0.1);
        for (idx, proc) in rows.iter().enumerate() {
            if matched_indices[idx].is_some() {
                continue;
            }
            if proc.pid <= 4 || proc.windows_core || protected_from_offload(&normalized_names[idx]) {
                continue;
            }
            let key = (proc.pid, proc.create_time);
            if !offload_ids.is_empty() && proc.cpu >= threshold {
                if !self.offloaded.contains(&key)
                    && execute(
                        RuleAction::SetCpuSets {
                            cpu_sets: &offload_ids,
                        },
                        proc.pid,
                        proc.create_time,
                    )
                    .is_ok()
                {
                    self.offloaded.insert(key);
                    self.default_applied.remove(&key);
                }
                continue;
            }
            if !default_ids.is_empty()
                && !self.offloaded.contains(&key)
                && (self.recheck || !self.default_applied.contains(&key))
                && execute(
                    RuleAction::SetCpuSets {
                        cpu_sets: &default_ids,
                    },
                    proc.pid,
                    proc.create_time,
                )
                .is_ok()
            {
                self.default_applied.insert(key);
            }
        }

        self.status = SchedulingStatus {
            game_active,
            active_games,
            offloaded_count: self.offloaded.len() as u32,
        };

        std::mem::swap(&mut self.seen, &mut self.scratch_seen);
        self.scratch_seen.clear();
        let reserve = self.seen.len() + 32;
        if self.seen.capacity() > reserve * 2 {
            self.seen.shrink_to(reserve);
        }
        if self.scratch_seen.capacity() > reserve * 2 {
            self.scratch_seen.shrink_to(reserve);
        }
        self.recheck = false;
    }

    pub fn stats(&self) -> HashMap<String, RuleStats> {
        self.stats.clone()
    }

    pub fn status(&self) -> SchedulingStatus {
        self.status.clone()
    }

    /// A different executor (service started/stopped/restarted) starts a fresh
    /// accounting period and retries processes denied under the old rights.
    pub fn reset_executor(&mut self) {
        self.stats.clear();
        self.offloaded.clear();
        self.default_applied.clear();
        self.recheck = true;
    }
}

#[cfg(windows)]
pub fn apply_rule(
    rule: &ProcessRule,
    pid: u32,
    create_time: ProcessBirthMs,
    cpu_set_ids: Option<&[u32]>,
) -> Result<(), ActionError> {
    // Efficiency mode first: turning it on also lowers the priority, which an
    // explicit priority in the same rule then overrides.
    if let Some(on) = rule.efficiency {
        actions::set_efficiency_mode(pid, create_time, on)?;
    }
    if let Some(priority) = rule.priority {
        actions::set_priority(pid, create_time, priority)?;
    }
    if let Some(ids) = cpu_set_ids
        && !ids.is_empty()
    {
        actions::set_cpu_sets(pid, create_time, ids)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::{CpuSchedulingPolicy, ProcessRule, RuleAction, RuleEngine, RuleProcess};
    use crate::ProcessBirthMs;
    use crate::hardware::{CpuCacheGroup, CpuInfo, CpuSetPreset, CpuThread};

    fn dual_ccd_x3d_info() -> CpuInfo {
        let mut info = CpuInfo::default();
        info.cores = 16;
        info.logical = 32;
        info.ccds = vec![
            CpuCacheGroup {
                index: 0,
                size_bytes: 96 * 1024 * 1024,
                cores: 8,
                logical: 16,
                vcache: true,
            },
            CpuCacheGroup {
                index: 1,
                size_bytes: 32 * 1024 * 1024,
                cores: 8,
                logical: 16,
                vcache: false,
            },
        ];
        for lp in 0u8..32 {
            info.threads.push(CpuThread {
                group: 0,
                processor: lp,
                core: u32::from(lp / 2),
                efficient: false,
                low_power: false,
                cpu_set_id: 0x100 + u32::from(lp),
                ccd: if lp < 16 { 0 } else { 1 },
                numa_node: 0,
                smt_primary: lp % 2 == 0,
            });
        }
        info
    }

    #[test]
    fn unicode_case_variants_match_stored_rules_once_per_process() {
        for (saved, running) in [
            ("EDITOR.EXE", "editor.exe"),
            ("РЕДАКТОР.EXE", "Редактор.exe"),
            ("ÉDITEUR.EXE", "éditeur.exe"),
            ("ΟΣ-1.EXE", "ος-1.exe"),
        ] {
            let mut engine = RuleEngine::default();
            engine.set_rules(vec![ProcessRule {
                id: "rule".into(),
                name: saved.into(),
                enabled: true,
                priority: None,
                efficiency: Some(true),
                cpu_set: None,
            }]);
            let mut applied = Vec::new();
            for _ in 0..2 {
                engine.apply_with(
                    [
                        (1, ProcessBirthMs::from_raw(1), saved),
                        (2, ProcessBirthMs::from_raw(2), running),
                        (3, ProcessBirthMs::from_raw(3), "unrelated.exe"),
                    ],
                    |_, pid, _| {
                        applied.push(pid);
                        Ok(())
                    },
                );
            }
            assert_eq!(applied, [1, 2], "{saved} / {running}");
            assert_eq!(engine.stats()["rule"].applied, 2);
        }
    }

    #[test]
    fn game_rule_pins_ccd0_and_offloads_high_cpu_background_to_ccd1_then_restores() {
        let info = dual_ccd_x3d_info();
        let expected_ccd0 = info.resolve_cpu_set_ids(&CpuSetPreset::X3dCcd);
        let expected_ccd1 = info.resolve_cpu_set_ids(&CpuSetPreset::Ccd { index: 1 });

        let mut engine = RuleEngine::default();
        engine.set_cpu_info(info);
        engine.set_policy(CpuSchedulingPolicy {
            offload_high_cpu: true,
            only_when_game_running: true,
            high_cpu_threshold: 2.0,
            offload_preset: None,
            default_preset: None,
            restore_after_game: true,
        });
        engine.set_rules(vec![ProcessRule {
            id: "tarkov".into(),
            name: "EscapeFromTarkov.exe".into(),
            enabled: true,
            priority: None,
            efficiency: None,
            cpu_set: Some(CpuSetPreset::X3dCcd),
        }]);

        let mut rule_calls = Vec::new();
        let mut offload_calls = Vec::new();

        // Tick 1: game running + high-CPU browser + idle app + core OS process
        engine.apply_scheduling_with(
            [
                RuleProcess {
                    pid: 100,
                    create_time: ProcessBirthMs::from_raw(10),
                    name: "EscapeFromTarkov.exe",
                    cpu: 25.0,
                    windows_core: false,
                },
                RuleProcess {
                    pid: 200,
                    create_time: ProcessBirthMs::from_raw(20),
                    name: "chrome.exe",
                    cpu: 5.5,
                    windows_core: false,
                },
                RuleProcess {
                    pid: 300,
                    create_time: ProcessBirthMs::from_raw(30),
                    name: "notepad.exe",
                    cpu: 0.1,
                    windows_core: false,
                },
                RuleProcess {
                    pid: 400,
                    create_time: ProcessBirthMs::from_raw(40),
                    name: "dwm.exe",
                    cpu: 4.0,
                    windows_core: true,
                },
            ],
            |action, pid, _| {
                match action {
                    RuleAction::ApplyRule { cpu_sets, .. } => {
                        rule_calls.push((pid, cpu_sets.unwrap_or(&[]).to_vec()));
                    }
                    RuleAction::SetCpuSets { cpu_sets } => {
                        offload_calls.push((pid, cpu_sets.to_vec()));
                    }
                }
                Ok(())
            },
        );

        assert_eq!(rule_calls, vec![(100, expected_ccd0.clone())]);
        assert_eq!(offload_calls, vec![(200, expected_ccd1.clone())]);
        assert!(engine.status().game_active);
        assert_eq!(engine.status().offloaded_count, 1);

        // Tick 2: game exited -> chrome.exe restored to system default (empty ids)
        rule_calls.clear();
        offload_calls.clear();
        engine.apply_scheduling_with(
            [RuleProcess {
                pid: 200,
                create_time: ProcessBirthMs::from_raw(20),
                name: "chrome.exe",
                cpu: 5.5,
                windows_core: false,
            }],
            |action, pid, _| {
                if let RuleAction::SetCpuSets { cpu_sets } = action {
                    offload_calls.push((pid, cpu_sets.to_vec()));
                }
                Ok(())
            },
        );
        assert_eq!(offload_calls, vec![(200, Vec::<u32>::new())]);
        assert!(!engine.status().game_active);
        assert_eq!(engine.status().offloaded_count, 0);
    }
}
