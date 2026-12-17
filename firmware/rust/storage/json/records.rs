//! Recipe, shot and review responses for the workspace.
#![forbid(unsafe_code)]
use super::Writer;
use crate::snapshots::{Recipe, ShotRecord, ShotReview, StatisticsPage};

fn named(names: &[&'static str], index: u8) -> &'static str {
    names.get(index as usize).copied().unwrap_or("unknown")
}

fn optional<const N: usize>(text: &[u8; N]) -> Option<&[u8; N]> {
    (text.first().copied()? != 0).then_some(text)
}

impl Writer<'_> {
    #[inline(never)]
    pub(super) fn recipe(&mut self, r: &Recipe) {
        self.begin(false);
        self.field("id", &r.id);
        self.field("revision", r.revision);
        self.field("name", &r.name);
        self.field("coffee_kind", optional(&r.coffee_kind));
        self.field("coffee_beans", optional(&r.coffee_beans));
        self.field(
            "coffee_weight_g",
            (r.coffee_weight_g > 0.).then_some(r.coffee_weight_g),
        );
        self.field(
            "grind_number",
            (r.grind_number != 0).then_some(r.grind_number),
        );
        self.field("grind_letter", optional(&[r.grind_letter]));
        self.field(
            "target_time_s",
            (r.target_time_s > 0.).then_some(r.target_time_s),
        );
        self.field(
            "target_output_g",
            (r.target_output_g > 0.).then_some(r.target_output_g),
        );
        self.field(
            "target_temperature_c",
            (r.target_temperature_c > 0.).then_some(r.target_temperature_c),
        );
        self.field("pump_strength_percent", r.pump_strength_percent);
        self.field("preinfusion_enabled", r.preinfusion_enabled != 0);
        self.field("preinfusion_start_percent", r.preinfusion_start_percent);
        self.field(
            "preinfusion_target_pressure_mbar",
            r.preinfusion_target_pressure_mbar,
        );
        self.field("bloom_duration_s", r.bloom_duration_s);
        self.field(
            "pressurized_bloom_duration_s",
            r.pressurized_bloom_duration_s,
        );
        self.field("is_unspecified", r.is_unspecified != 0);
        self.field("archived", r.archived != 0);
        if r.profile_kind != 0 {
            self.field(
                "profile_kind",
                if r.profile_kind == 1 {
                    "stages"
                } else {
                    "draft"
                },
            );
            self.field("stage_count", r.stage_count);
        }
        self.end();
    }

    #[inline(never)]
    pub(super) fn review(&mut self, r: &ShotReview) {
        self.begin(false);
        self.field("revision", r.revision);
        for (key, score) in ["overall", "sweetness", "smoothness", "acidity"]
            .into_iter()
            .zip(r.scores)
        {
            self.field(key, (score >= 0).then_some(f32::from(score) * 0.5));
        }
        self.field("notes", &r.notes);
        self.field("modifier", optional(&r.modifier));
        self.end();
    }

    #[inline(never)]
    pub(super) fn statistics(&mut self, p: &StatisticsPage) -> Option<()> {
        let shots = p.shots.get(..p.count as usize)?;
        self.begin(false);
        self.field("snapshot_rowid", p.snapshot_rowid);
        self.key("items");
        self.byte(b'[');
        for (i, s) in shots.iter().enumerate() {
            if i != 0 {
                self.byte(b',');
            }
            self.begin(false);
            self.field("id", &s.id);
            self.field("start_utc_us", s.start_utc_us);
            self.field("recipe_id", &s.recipe_id);
            self.field("recipe_revision", s.recipe_revision);
            self.field("recipe_name", &s.recipe_name);
            self.field("dry_dose_g", (s.has_dry_dose != 0).then_some(s.dry_dose_g));
            self.field(
                "final_yield_cg",
                (s.has_final_yield != 0).then_some(s.final_yield_cg),
            );
            self.end();
        }
        self.byte(b']');
        self.key("next_cursor");
        if let Some(last) = shots.last().filter(|_| p.has_more != 0) {
            self.begin(false);
            self.field("start_utc_us", last.start_utc_us);
            self.field("id", &last.id);
            self.end();
        } else {
            self.raw(b"null");
        }
        self.end();
        Some(())
    }

    #[inline(never)]
    pub(super) fn shot(&mut self, r: &ShotRecord, detail: bool) {
        let id = &r.identity;
        self.begin(false);
        self.field("id", &id.id);
        self.field("recipe_id", &id.recipe_id);
        self.field("recipe_revision", id.recipe_revision);
        if detail {
            self.key("recipe");
            self.recipe(&r.recipe);
            self.field("runtime_id", &id.runtime_id);
            self.field("firmware_revision", &id.firmware_revision);
            self.field("profile_revision", &id.profile_revision);
        }
        self.field("start_monotonic_us", r.start_monotonic_us);
        self.field(
            "requested_monotonic_us",
            (id.requested_monotonic_us != 0).then_some(id.requested_monotonic_us),
        );
        self.field(
            "admission_monotonic_us",
            (id.admission_monotonic_us != 0).then_some(id.admission_monotonic_us),
        );
        self.field(
            "start_utc_us",
            (r.has_start_utc != 0).then_some(r.start_utc_us),
        );
        self.field(
            "end_monotonic_us",
            (r.has_end != 0).then_some(r.end_monotonic_us),
        );
        self.field(
            "status",
            named(
                &["unknown", "active", "complete", "incomplete", "interrupted"],
                r.status,
            ),
        );
        self.field("quality_flags", r.quality_flags);
        if detail {
            self.detail(r);
        }
        self.end();
    }

    fn detail(&mut self, r: &ShotRecord) {
        self.field("stop_reason", optional(&r.stop_reason));
        self.field(
            "metric_definition_revision",
            r.identity.metric_definition_revision,
        );
        self.field("scale_quality_flags", r.scale_quality_flags);
        self.field(
            "scale_policy_revision",
            (r.has_scale_policy_revision != 0).then_some(r.scale_policy_revision),
        );
        let baseline = r.has_scale_baseline != 0;
        self.field(
            "scale_baseline_weight_cg",
            baseline.then_some(r.scale_baseline_weight_cg),
        );
        self.field(
            "scale_baseline_start_us",
            baseline.then_some(r.scale_baseline_start_us),
        );
        self.field(
            "scale_baseline_end_us",
            baseline.then_some(r.scale_baseline_end_us),
        );
        self.field(
            "cup_onset_us",
            (r.has_cup_onset != 0).then_some(r.cup_onset_us),
        );
        self.field(
            "scale_tail_end_us",
            (r.has_scale_tail_end != 0).then_some(r.scale_tail_end_us),
        );
        self.field(
            "scale_tail_reason",
            (r.has_scale_tail_reason != 0).then(|| {
                named(
                    &[
                        "none",
                        "no_stream",
                        "open",
                        "stable",
                        "timeout",
                        "new_brew",
                        "machine_interrupted",
                        "reboot",
                        "storage_loss",
                    ],
                    r.scale_tail_reason,
                )
            }),
        );
        self.field(
            "last_weight_delta_cg",
            (r.has_last_weight_delta != 0).then_some(r.last_weight_delta_cg),
        );
        self.field(
            "final_yield_cg",
            (r.has_final_yield != 0).then_some(r.final_yield_cg),
        );
        self.field(
            "cup_duration_us",
            (r.has_cup_duration != 0).then_some(r.cup_duration_us),
        );
        let pre = &r.preinfusion;
        self.field(
            "bloom_start_us",
            (pre.has_bloom_start_us != 0).then_some(pre.bloom_start_us),
        );
        self.field(
            "bloom_end_us",
            (pre.has_bloom_end_us != 0).then_some(pre.bloom_end_us),
        );
        self.field(
            "normal_brew_start_us",
            (pre.has_normal_brew_start_us != 0).then_some(pre.normal_brew_start_us),
        );
        self.field(
            "preinfusion_failure_reason",
            match pre.failure_reason {
                1 => Some("pressure_unavailable"),
                2 => Some("pressure_timeout"),
                3 => Some("stop_request_failed"),
                4 => Some("control_owner_conflict"),
                _ => None,
            },
        );
        self.field(
            "preinfusion_stop_request_failed",
            pre.stop_request_failed != 0,
        );
        if r.recipe.profile_kind == 1 {
            self.trace(r);
        }
    }

    #[inline(never)]
    fn trace(&mut self, r: &ShotRecord) {
        const PUMP: [&str; 5] = ["off", "drive", "water_flow", "pressure", "time"];
        const UNIT: [&str; 5] = ["", "percent", "estimated_inlet_mL/s", "bar", "cup_g/s"];
        const REASON: [&str; 6] = [
            "unknown",
            "entered",
            "stage_exit",
            "whole_shot_exit",
            "predictive_yield",
            "pump_on",
        ];
        self.key("stage_trace");
        self.byte(b'[');
        let Some(trace) = r.profile_trace.get(..r.profile_trace_count as usize) else {
            self.rest = &mut [];
            return;
        };
        for (i, e) in trace.iter().enumerate() {
            if i != 0 {
                self.byte(b',');
            }
            self.begin(false);
            self.field("stage", e.stage);
            self.field("elapsed_ms", e.elapsed_ms);
            self.field("pump", PUMP.get(e.pump as usize).copied());
            self.field("target", e.target);
            self.field("target_unit", UNIT.get(e.pump as usize).copied());
            self.field("estimated_water_ml", e.water_ml);
            self.field("reason", REASON.get(e.reason as usize).copied());
            if matches!(e.reason, 2 | 3) {
                self.field("rule", e.rule);
                self.field("action", e.action);
            }
            self.end();
        }
        self.byte(b']');
    }
}
