use std::sync::Arc;

use crate::kinematic::{
    precompute_spray_randomization_for_profile, wind_mouse_segment_position,
    SprayRandomizationPoint, TremorMode,
};
use crate::macro_vault::MacroStep;
use crate::profile_firmware::{FirmwareProfile, ProfileFirmware};

// SARA's Lua uses the 3.6 Rust mouse-input scale in its divisor.  Keeping the
// same factor is important: the table values are calibrated in that unit
// system, not in the controller's old 3.0 approximation.
const RUST_MOUSE_INPUT_SCALE: f32 = 3.6;
const CROUCH_RECOIL_SCALE: f32 = 0.5;
const MAGNIFIED_SCOPE_RECOIL_SCALE: f32 = 1.5;
const EXTENDED_MAGAZINE_SCALE_NUMERATOR: usize = 5;
const EXTENDED_MAGAZINE_SCALE_DENOMINATOR: usize = 4;
const PROTOTYPE17_SHOT_PERIOD_MS: f32 = 100.0;
const PROTOTYPE17_ATTACK_MS: f32 = 85.0;

fn effective_profile_timing(profile: &FirmwareProfile) -> (f32, f32) {
    if profile.id.eq_ignore_ascii_case("PROTOTYPE 17") {
        (PROTOTYPE17_SHOT_PERIOD_MS, PROTOTYPE17_ATTACK_MS)
    } else {
        (profile.shot_period_ms, profile.attack_ms)
    }
}

/// Return the exact number of rounds that can be fired for this profile.
/// Rust's Extended Magazine modifier is `ceil(builtInSize * 1.25)` in
/// `BaseProjectile.DelayedModsChanged`; keep the integer calculation here so
/// the desktop preview and firmware package cannot drift on rounding.
fn effective_shot_count(
    profile: &FirmwareProfile,
    availability: &ModuleAvailability,
    options: &ProfileOptions,
) -> usize {
    let base = profile.shots as usize;
    if options.extended_mags && availability.extended_mags {
        (base * EXTENDED_MAGAZINE_SCALE_NUMERATOR
            + EXTENDED_MAGAZINE_SCALE_DENOMINATOR
            - 1)
            / EXTENDED_MAGAZINE_SCALE_DENOMINATOR
    } else {
        base
    }
}

// The renderer treats the complete spray as one continuous trajectory: adjacent
// shot segments share the same WindMouse-adjusted boundary velocity instead of
// resetting the motion at every recoil-table point.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HumanizeMode {
    Off,
    #[allow(dead_code)]
    Advanced,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ModuleAvailability {
    pub sights: Vec<&'static str>,
    pub muzzles: Vec<&'static str>,
    pub silencer: bool,
    pub muzzle_boost: bool,
    pub burst: bool,
    pub gas: bool,
    pub extended_mags: bool,
}

#[derive(Clone, Debug)]
pub struct ProfileOptions {
    pub slot_num: u8,
    pub sensitivity: f32,
    pub ads_sensitivity: f32,
    pub fov: f32,
    pub sight: String,
    pub muzzle_brake: bool,
    pub silencer: bool,
    pub muzzle_boost: bool,
    pub burst: bool,
    /// Multiplier for the cooldown after each generated three-shot Burst
    /// queue.  The default 1.43 is the inverse of the canonical 0.70 Burst
    /// fire-rate modifier, giving one vanilla repeat period as the starting
    /// queue gap while retaining per-weapon tuning.
    pub burst_delay_multiplier: f32,
    pub gas: bool,
    pub extended_mags: bool,
    pub crouch: bool,
    pub smooth_step_ms: u64,
    pub humanize: HumanizeMode,
    pub humanize_strength: f32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PatternPreviewSample {
    pub x: f32,
    pub y: f32,
    pub elapsed_ms: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct PatternPreviewTrack {
    pub samples: Vec<PatternPreviewSample>,
    pub shots: Vec<PatternPreviewSample>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct PatternPreview {
    pub profile_label: String,
    pub shot_period_ms: f32,
    pub duration_ms: f32,
    pub vanilla: PatternPreviewTrack,
    pub randomized: PatternPreviewTrack,
}

impl Default for ProfileOptions {
    fn default() -> Self {
        Self {
            slot_num: 1,
            sensitivity: 0.7,
            ads_sensitivity: 0.7,
            fov: 90.0,
            sight: "None".to_string(),
            muzzle_brake: false,
            silencer: false,
            muzzle_boost: false,
            burst: false,
            burst_delay_multiplier: 1.43,
            gas: false,
            extended_mags: false,
            crouch: true,
            // SARA distributes motion once per millisecond (k=0..AT).
            smooth_step_ms: 1,
            humanize: HumanizeMode::Off,
            humanize_strength: 1.0,
        }
    }
}

pub struct ProfileEngine {
    firmware: Option<Arc<ProfileFirmware>>,
}

impl ProfileEngine {
    pub fn new() -> Self {
        Self { firmware: None }
    }

    pub fn from_bytes(bytes: &[u8]) -> Result<Self, String> {
        let mut engine = Self::new();
        engine.load_from_bytes(bytes)?;
        Ok(engine)
    }

    pub fn load_from_bytes(&mut self, bytes: &[u8]) -> Result<String, String> {
        let firmware = Arc::new(ProfileFirmware::parse(bytes)?);
        let count = firmware.profiles.len();
        self.firmware = Some(firmware);
        Ok(format!("Loaded {count} PMFW profiles."))
    }

    pub fn profile_ids(&self) -> Vec<String> {
        self.firmware
            .as_ref()
            .map(|firmware| {
                firmware
                    .profiles
                    .iter()
                    .map(|profile| profile.id.clone())
                    .collect()
            })
            .unwrap_or_default()
    }

    pub fn profile(&self, id: &str) -> Option<&FirmwareProfile> {
        self.firmware.as_ref()?.profile(id)
    }

    pub fn module_availability(&self, profile_id: &str) -> Option<ModuleAvailability> {
        let profile = self.profile(profile_id)?;
        Some(module_availability_from_capabilities(profile.capabilities))
    }

    pub fn is_loaded(&self) -> bool {
        self.firmware
            .as_ref()
            .is_some_and(|firmware| !firmware.profiles.is_empty())
    }

    pub fn calculate_pattern(
        &self,
        profile_id: &str,
        options: &ProfileOptions,
    ) -> Option<Vec<MacroStep>> {
        self.calculate_pattern_seeded(profile_id, options, 0x7A11_CE5D)
    }

    fn calculate_pattern_seeded(
        &self,
        profile_id: &str,
        options: &ProfileOptions,
        seed: u32,
    ) -> Option<Vec<MacroStep>> {
        let profile = self.profile(profile_id)?;
        let availability = self.module_availability(profile_id)?;
        // PMFW v2 stores one trajectory per profile; retain slot_num as a
        // compatibility input for callers that still serialize it.
        let _slot_num = options.slot_num.max(1);
        let bullets = effective_shot_count(profile, &availability, options);
        if bullets == 0 {
            return None;
        }
        let divisor = (-0.03
            * options.sensitivity.max(0.01)
            * options.ads_sensitivity.max(0.01)
            * RUST_MOUSE_INPUT_SCALE
            * options.fov.max(1.0)
            / 100.0)
            .min(-0.01);
        let sight_multiplier = sight_multiplier(&availability, &profile.id, &options.sight);
        let mut recoil_multiplier = if options.muzzle_brake { 0.5 } else { 1.0 };
        if options.burst {
            recoil_multiplier *= 0.65;
        }
        if options.gas {
            recoil_multiplier *= 1.10;
        }
        let fire_rate_multiplier = (if options.muzzle_boost && availability.muzzle_boost {
            0.9
        } else {
            1.0
        }) * (if options.burst { 0.70 } else { 1.0 })
            * (if options.gas { 1.20 } else { 1.0 });
        // SARA moves for AT milliseconds and then sleeps ST milliseconds until
        // the next shot.  Do not spread the correction over the entire fire
        // period: that makes compensation arrive late in the game.
        let (base_period_ms, base_attack_ms) = effective_profile_timing(profile);
        let period_ms = (base_period_ms * fire_rate_multiplier)
            .round()
            .max(1.0) as u64;
        let attack_ms = (base_attack_ms * fire_rate_multiplier)
            .round()
            .max(1.0)
            .min(period_ms as f32) as u64;
        // SARA-backed PMFW points are already its no-module standing vectors.
        // The synchronizer expands the raw qwnvnw473 values by SARA's standing
        // factor (q=2/r=1.98), so the existing 0.5 crouch factor reproduces
        // SARA's crouched vector. Package-fallback profiles retain the same
        // legacy standing/crouch contract.
        let stance_multiplier = if options.crouch {
            CROUCH_RECOIL_SCALE
        } else {
            1.0
        };
        // These are deliberately SARA-compatible carry values.  They are not
        // the usual `value - round(value)` residual: Lua carries
        // `round(value) - value` for X and a non-negative modulo for Y, then
        // emits one extra count only after the carry exceeds one.
        let mut overflow_x = 0.0;
        let mut overflow_y = 0.0;
        let mut base_target_x = 0_i32;
        let mut base_target_y = 0_i32;
        let mut trajectory_x = 0_i32;
        let mut trajectory_y = 0_i32;
        let mut previous_velocity_x = 0.0_f32;
        let mut previous_velocity_y = 0.0_f32;
        let mut sent_x = 0_i32;
        let mut sent_y = 0_i32;
        let mut output = Vec::new();
        let tremor_mode = match options.humanize {
            HumanizeMode::Off => TremorMode::Off,
            HumanizeMode::Advanced => TremorMode::RustAdvanced,
        };
        let randomization = if options.humanize == HumanizeMode::Advanced {
            precompute_spray_randomization_for_profile(
                bullets,
                options.humanize_strength,
                seed,
                profile.semi_auto,
            )
        } else {
            vec![SprayRandomizationPoint::default(); bullets]
        };
        for bullet in 0..bullets {
            let point = profile
                .points
                .get(bullet)
                .copied()
                .or_else(|| profile.points.last().copied())?;
            let scaled_x = point.x * stance_multiplier * sight_multiplier * recoil_multiplier
                / divisor;
            let scaled_y = point.y * stance_multiplier * sight_multiplier * recoil_multiplier
                / divisor;
            let (delta_x, delta_y) = sara_quantize(scaled_x, scaled_y, &mut overflow_x, &mut overflow_y);
            let start_x = trajectory_x;
            let start_y = trajectory_y;
            base_target_x += delta_x;
            base_target_y += delta_y;
            let spray_point = randomization[bullet];
            let end_x = (base_target_x as f32 + spray_point.endpoint_x).round() as i32;
            let end_y = (base_target_y as f32 + spray_point.endpoint_y).round() as i32;
            trajectory_x = end_x;
            trajectory_y = end_y;
            let start_velocity_x = previous_velocity_x;
            let start_velocity_y = previous_velocity_y;
            let end_velocity_x = (end_x - start_x) as f32 + spray_point.wind_x;
            let end_velocity_y = (end_y - start_y) as f32 + spray_point.wind_y;
            previous_velocity_x = end_velocity_x;
            previous_velocity_y = end_velocity_y;
            let step_ms = options.smooth_step_ms.max(1);
            let parts = ((attack_ms + step_ms - 1) / step_ms).max(1);
            for part in 1..=parts {
                let progress = part as f32 / parts as f32;
                let (intended_x, intended_y) = wind_mouse_segment_position(
                    start_x as f32,
                    start_y as f32,
                    end_x as f32,
                    end_y as f32,
                    start_velocity_x,
                    start_velocity_y,
                    end_velocity_x,
                    end_velocity_y,
                    spray_point.arc_x,
                    spray_point.arc_y,
                    progress,
                    tremor_mode,
                );
                let intended_x = intended_x.round() as i32;
                let intended_y = intended_y.round() as i32;
                let remainder = attack_ms % parts;
                let mut delay_ms = (attack_ms / parts) + u64::from(part <= remainder);
                // SARA's ST is the idle portion after Smoothing.  Attach it
                // to the final movement step so the next shot keeps the same
                // absolute cadence without adding a fake movement point.
                if part == parts {
                    delay_ms += period_ms.saturating_sub(attack_ms);
                    if options.burst && (bullet + 1) % 3 == 0 && bullet + 1 < bullets {
                        let queue_delay = (period_ms as f32
                            * options.burst_delay_multiplier.clamp(0.5, 10.0))
                            .round()
                            .max(1.0) as u64;
                        delay_ms += queue_delay;
                    }
                }
                output.push(MacroStep {
                    dx: intended_x - sent_x,
                    dy: intended_y - sent_y,
                    delay_ms,
                });
                sent_x = intended_x;
                sent_y = intended_y;
            }
        }
        Some(output)
    }

    pub fn calculate_preview(
        &self,
        profile_id: &str,
        options: &ProfileOptions,
        seed: u32,
    ) -> Option<PatternPreview> {
        let profile = self.profile(profile_id)?;
        let availability = self.module_availability(profile_id)?;
        let bullets = effective_shot_count(profile, &availability, options);
        if bullets == 0 {
            return None;
        }

        let mut vanilla_options = options.clone();
        vanilla_options.humanize = HumanizeMode::Off;
        let mut randomized_options = options.clone();
        randomized_options.humanize = HumanizeMode::Advanced;
        let vanilla_steps = self.calculate_pattern_seeded(profile_id, &vanilla_options, seed)?;
        let randomized_steps =
            self.calculate_pattern_seeded(profile_id, &randomized_options, seed)?;
        let parts_per_shot = (vanilla_steps.len() / bullets).max(1);
        let vanilla = preview_track(&vanilla_steps, parts_per_shot);
        let randomized = preview_track(&randomized_steps, parts_per_shot);
        let duration_ms = vanilla
            .samples
            .last()
            .map(|sample| sample.elapsed_ms)
            .unwrap_or(0.0);
        Some(PatternPreview {
            profile_label: profile.label.clone(),
            shot_period_ms: duration_ms / bullets as f32,
            duration_ms,
            vanilla,
            randomized,
        })
    }

    pub fn summary(&self, profile_id: &str, options: &ProfileOptions) -> String {
        match self.calculate_pattern(profile_id, options) {
            Some(steps) => format!(
                "{profile_id}: {} steps | dX={} | dY={}",
                steps.len(),
                steps.iter().map(|step| step.dx).sum::<i32>(),
                steps.iter().map(|step| step.dy).sum::<i32>()
            ),
            None => "Failed to calculate the requested PMFW profile.".to_string(),
        }
    }
}

/// Quantize one recoil point with the same carry rules as SARA's Lua table
/// builder.  In particular, Y uses Lua's non-negative `% 1` rather than
/// Rust's signed remainder and X carries `round(value) - value`.
fn sara_quantize(
    scaled_x: f32,
    scaled_y: f32,
    overflow_x: &mut f32,
    overflow_y: &mut f32,
) -> (i32, i32) {
    let rounded_x = scaled_x.round();
    *overflow_x = rounded_x - scaled_x + *overflow_x;
    let delta_x = if *overflow_x > 1.0 {
        *overflow_x -= 1.0;
        (rounded_x + 1.0) as i32
    } else {
        rounded_x as i32
    };

    let lua_mod_y = scaled_y - scaled_y.floor();
    *overflow_y = lua_mod_y + *overflow_y;
    let rounded_y = scaled_y.round();
    let delta_y = if *overflow_y > 1.0 {
        *overflow_y -= 1.0;
        (rounded_y + 1.0) as i32
    } else {
        rounded_y as i32
    };
    (delta_x, delta_y)
}

fn preview_track(steps: &[MacroStep], parts_per_shot: usize) -> PatternPreviewTrack {
    let mut x = 0.0_f32;
    let mut y = 0.0_f32;
    let mut elapsed_ms = 0.0_f32;
    let mut samples = Vec::with_capacity(steps.len() + 1);
    let mut shots = Vec::with_capacity(steps.len() / parts_per_shot);
    samples.push(PatternPreviewSample { x, y, elapsed_ms });
    for (index, step) in steps.iter().enumerate() {
        x += step.dx as f32;
        y += step.dy as f32;
        elapsed_ms += step.delay_ms as f32;
        let sample = PatternPreviewSample { x, y, elapsed_ms };
        samples.push(sample);
        if (index + 1) % parts_per_shot == 0 {
            shots.push(sample);
        }
    }
    PatternPreviewTrack { samples, shots }
}

fn module_availability_from_capabilities(capabilities: u16) -> ModuleAvailability {
    const HOLO: u16 = 1 << 0;
    const SIMPLE: u16 = 1 << 1;
    const SMALL: u16 = 1 << 2;
    const X8: u16 = 1 << 3;
    const X16: u16 = 1 << 4;
    const HANDMADE: u16 = 1 << 5;
    const BRAKE: u16 = 1 << 6;
    const BOOST: u16 = 1 << 7;
    const SILENCER: u16 = 1 << 8;
    const BURST: u16 = 1 << 9;
    const GAS: u16 = 1 << 10;
    const EXTENDED: u16 = 1 << 11;
    let mut sights = Vec::new();
    let scope_capabilities = SMALL | X8 | X16;
    let sight_capabilities = HOLO | SIMPLE | scope_capabilities | HANDMADE;
    if capabilities & sight_capabilities != 0 {
        sights.push("None");
    }
    if capabilities & HOLO != 0 {
        sights.push("Holosight");
    }
    if capabilities & (SIMPLE | HANDMADE) != 0 {
        sights.push("Handmade Sight");
    }
    if capabilities & scope_capabilities != 0 {
        sights.push("X8 Scope");
        sights.push("X16 Scope");
    }
    let mut muzzles = vec!["None"];
    if capabilities & BRAKE != 0 {
        muzzles.push("Muzzle Brake");
    }
    if capabilities & BOOST != 0 {
        muzzles.push("Muzzle Boost");
    }
    if capabilities & SILENCER != 0 {
        muzzles.push("Silencer");
    }
    ModuleAvailability {
        sights,
        muzzles,
        silencer: capabilities & SILENCER != 0,
        muzzle_boost: capabilities & BOOST != 0,
        burst: capabilities & BURST != 0,
        gas: capabilities & GAS != 0,
        extended_mags: capabilities & EXTENDED != 0,
    }
}

fn sight_multiplier(availability: &ModuleAvailability, profile_id: &str, sight: &str) -> f32 {
    let lowered = sight.to_ascii_lowercase();
    let canonical = match lowered.as_str() {
        "simple sight" | "simple handmade sight" | "handmade" => "Handmade Sight",
        "small scope" | "8x zoom scope" | "variable zoom scope" => "X8 Scope",
        _ => sight,
    };
    if !availability
        .sights
        .iter()
        .any(|candidate| candidate.eq_ignore_ascii_case(canonical))
    {
        return 1.0;
    }
    match canonical {
        "Holosight" => 1.2,
        "Handmade Sight" => 0.8,
        "X8 Scope" => {
            if matches!(profile_id, "LR300" | "MP5A4" | "M249") {
                6.9 * MAGNIFIED_SCOPE_RECOIL_SCALE
            } else {
                7.35 * MAGNIFIED_SCOPE_RECOIL_SCALE
            }
        }
        "X16 Scope" => {
            if matches!(profile_id, "LR300" | "MP5A4" | "M249") {
                13.5
            } else {
                14.7
            }
        }
        _ if profile_id.eq_ignore_ascii_case("MINIGUN") => 1.0,
        _ => 1.0,
    }
}

#[cfg(test)]
mod tests {
    use super::{
        sara_quantize, sight_multiplier, HumanizeMode, ProfileEngine, ProfileOptions,
        PROTOTYPE17_SHOT_PERIOD_MS,
    };
    use crate::kinematic::endpoint_randomization_radius;

    fn engine() -> ProfileEngine {
        ProfileEngine::from_bytes(include_bytes!(
            "../firmware/profile_packages/rust_universal_modules.pmfw"
        ))
        .expect("checked-in PMFW fixture remains valid")
    }

    #[test]
    fn module_matrix_hides_unsupported_slots() {
        let engine = engine();

        let python = engine
            .module_availability("PYTHON")
            .expect("PYTHON fixture");
        assert!(python.sights.len() > 1);
        assert_eq!(python.muzzles, vec!["None"]);
        assert!(!python.burst && !python.gas && !python.extended_mags);

        let minigun = engine
            .module_availability("MINIGUN")
            .expect("MINIGUN fixture");
        assert!(minigun.sights.is_empty());
        assert_eq!(minigun.muzzles, vec!["None"]);
        assert!(!minigun.silencer && !minigun.muzzle_boost);

        let hmlmg = engine.module_availability("HMLMG").expect("HMLMG fixture");
        assert!(!hmlmg.gas);
        assert!(!hmlmg.burst && !hmlmg.extended_mags);

        for profile_id in ["AK47", "LR300", "MP5A4"] {
            let availability = engine
                .module_availability(profile_id)
                .expect("automatic weapon module availability");
            assert!(!availability.burst && !availability.gas);
            assert_eq!(
                availability.sights,
                vec!["None", "Holosight", "Handmade Sight", "X8 Scope", "X16 Scope"]
            );
        }
    }

    #[test]
    fn json_recoil_angles_use_rust_mouse_input_scaling_once() {
        let engine = engine();
        let standing_options = ProfileOptions {
            sensitivity: 1.0,
            ads_sensitivity: 1.0,
            fov: 100.0,
            crouch: false,
            ..ProfileOptions::default()
        };
        let standing = engine
            .calculate_preview("AK47", &standing_options, 1)
            .expect("AK47 standing preview");
        assert_eq!(standing.vanilla.shots[0].x, 0.0);
        assert_eq!(standing.vanilla.shots[0].y, 25.0);

        let crouched = engine
            .calculate_preview(
                "AK47",
                &ProfileOptions {
                    crouch: true,
                    ..standing_options.clone()
                },
                1,
            )
            .expect("AK47 crouched preview");
        assert_eq!(crouched.vanilla.shots[0].y, 12.0);

        let lower_sensitivity = engine
            .calculate_preview(
                "AK47",
                &ProfileOptions {
                    sensitivity: 0.5,
                    ..standing_options
                },
                1,
            )
            .expect("AK47 lower-sensitivity preview");
        assert_eq!(lower_sensitivity.vanilla.shots[0].y, 50.0);
    }

    #[test]
    fn magnified_scopes_include_canonical_recoil_modifiers() {
        let engine = engine();
        let availability = engine
            .module_availability("AK47")
            .expect("AK47 module availability");
        assert_eq!(
            sight_multiplier(&availability, "AK47", "X8 Scope"),
            11.025
        );
        assert_eq!(
            sight_multiplier(&availability, "AK47", "X16 Scope"),
            14.7
        );
        assert_eq!(
            sight_multiplier(&availability, "AK47", "8x Zoom Scope"),
            11.025
        );
    }

    #[test]
    fn pmfw_humanization_is_deterministic() {
        let engine = engine();

        let options = ProfileOptions {
            humanize: HumanizeMode::Advanced,
            humanize_strength: 0.8,
            ..ProfileOptions::default()
        };
        let first = engine
            .calculate_pattern("AK47", &options)
            .expect("AK47 pattern");
        let second = engine
            .calculate_pattern("AK47", &options)
            .expect("AK47 pattern");
        assert_eq!(first, second);
    }

    #[test]
    fn sara_quantization_uses_lua_carry_rules() {
        let mut overflow_x = 0.0;
        let mut overflow_y = 0.0;
        let first = sara_quantize(-2.3, -1.25, &mut overflow_x, &mut overflow_y);
        assert_eq!(first, (-2, -1));
        assert!((overflow_x - 0.3_f32).abs() < 0.0001);
        assert!((overflow_y - 0.75_f32).abs() < 0.0001);

        // Lua's Y modulo remains positive for a negative input.
        let second = sara_quantize(-2.3, -1.25, &mut overflow_x, &mut overflow_y);
        assert_eq!(second, (-2, 0));
        assert!((overflow_y - 0.5_f32).abs() < 0.0001);
    }

    #[test]
    fn extended_kinematics_preserves_shot_endpoints() {
        let engine = engine();
        let baseline = engine
            .calculate_pattern("AK47", &ProfileOptions::default())
            .expect("linear AK47 pattern");
        let extended = engine
            .calculate_pattern(
                "AK47",
                &ProfileOptions {
                    humanize: HumanizeMode::Advanced,
                    humanize_strength: 2.0,
                    ..ProfileOptions::default()
                },
            )
            .expect("kinematic AK47 pattern");

        assert_eq!(extended.len(), baseline.len());
        for (kinematic, linear) in extended.iter().zip(&baseline) {
            assert_eq!(kinematic.delay_ms, linear.delay_ms);
        }
        let attack_ms = engine
            .profile("AK47")
            .expect("AK47 profile")
            .attack_ms
            .round()
            .max(1.0) as usize;
        let step_ms = ProfileOptions::default().smooth_step_ms.max(1) as usize;
        let parts = ((attack_ms + step_ms - 1) / step_ms).max(1);
        let shot_count = baseline.len() / parts;
        let mut kinematic_endpoint = (0_i32, 0_i32);
        let mut linear_endpoint = (0_i32, 0_i32);
        for (shot, (kinematic_shot, linear_shot)) in extended
            .chunks(parts)
            .zip(baseline.chunks(parts))
            .enumerate()
        {
            kinematic_endpoint.0 += kinematic_shot.iter().map(|step| step.dx).sum::<i32>();
            kinematic_endpoint.1 += kinematic_shot.iter().map(|step| step.dy).sum::<i32>();
            linear_endpoint.0 += linear_shot.iter().map(|step| step.dx).sum::<i32>();
            linear_endpoint.1 += linear_shot.iter().map(|step| step.dy).sum::<i32>();
            let error = ((kinematic_endpoint.0 - linear_endpoint.0) as f32)
                .hypot((kinematic_endpoint.1 - linear_endpoint.1) as f32);
            assert!(
                error <= endpoint_randomization_radius(2.0, shot, shot_count) + 1.0,
                "shot={shot}, endpoint error={error}"
            );
        }
        assert!(extended
            .iter()
            .zip(&baseline)
            .any(|(kinematic, linear)| kinematic.dx != linear.dx || kinematic.dy != linear.dy));
    }

    #[test]
    fn semi_auto_wind_survives_hid_quantization_and_returns_to_the_table_axis() {
        let engine = engine();
        let pattern = engine
            .calculate_pattern(
                "SKS",
                &ProfileOptions {
                    smooth_step_ms: 1,
                    humanize: HumanizeMode::Advanced,
                    humanize_strength: 1.0,
                    ..ProfileOptions::default()
                },
            )
            .expect("SKS pattern");
        let lateral_steps = pattern.iter().filter(|step| step.dx != 0).count();
        assert!(
            lateral_steps >= 40,
            "only {lateral_steps} lateral HID reports survived"
        );
        assert_eq!(pattern.iter().map(|step| step.dx).sum::<i32>(), 0);
    }

    #[test]
    fn trajectory_keeps_sara_attack_then_idle_cadence() {
        let engine = engine();
        let options = ProfileOptions::default();
        let pattern = engine
            .calculate_pattern("AK47", &options)
            .expect("AK47 pattern");

        let period_ms = engine
            .profile("AK47")
            .expect("AK47 profile")
            .shot_period_ms
            .round()
            .max(1.0) as u64;
        let attack_ms = engine
            .profile("AK47")
            .expect("AK47 profile")
            .attack_ms
            .round()
            .max(1.0)
            .min(period_ms as f32) as u64;
        let step_ms = options.smooth_step_ms.max(1);
        let parts = ((attack_ms + step_ms - 1) / step_ms).max(1) as usize;
        assert!(
            pattern.iter().map(|step| step.delay_ms).max().unwrap_or(0)
                >= period_ms.saturating_sub(attack_ms),
            "SARA idle remainder is missing"
        );
        for segment in pattern.chunks(parts) {
            assert_eq!(
                segment.iter().map(|step| step.delay_ms).sum::<u64>(),
                period_ms
            );
        }
    }

    #[test]
    fn burst_queue_delay_is_explicit_and_scales_the_third_shot_boundary() {
        let engine = engine();
        let options = ProfileOptions {
            burst: true,
            burst_delay_multiplier: 2.0,
            crouch: false,
            ..ProfileOptions::default()
        };
        let pattern = engine
            .calculate_pattern("THOMPSON", &options)
            .expect("THOMPSON burst pattern");
        let profile = engine.profile("THOMPSON").expect("THOMPSON profile");
        let period_ms = (profile.shot_period_ms * 0.70).round().max(1.0) as u64;
        let attack_ms = (profile.attack_ms * 0.70)
            .round()
            .max(1.0)
            .min(period_ms as f32) as u64;
        let parts = ((attack_ms + options.smooth_step_ms.max(1) - 1)
            / options.smooth_step_ms.max(1))
            .max(1) as usize;
        let first_queue_ms: u64 = pattern
            .chunks(parts)
            .take(3)
            .flat_map(|segment| segment.iter().map(|step| step.delay_ms))
            .sum();
        let expected = period_ms * 3 + (period_ms as f32 * 2.0).round() as u64;
        assert_eq!(first_queue_ms, expected);
        assert_eq!(first_queue_ms, period_ms * 3 + period_ms * 2);
    }

    #[test]
    fn prototype17_uses_rapid_native_cadence_in_both_fire_modes() {
        let engine = engine();
        let semi = engine
            .calculate_preview("PROTOTYPE 17", &ProfileOptions::default(), 7)
            .expect("Prototype 17 semi-auto preview");
        assert_eq!(semi.shot_period_ms, PROTOTYPE17_SHOT_PERIOD_MS);

        let burst = engine
            .calculate_preview(
                "PROTOTYPE 17",
                &ProfileOptions {
                    burst: true,
                    ..ProfileOptions::default()
                },
                7,
            )
            .expect("Prototype 17 burst preview");
        // The preview reports the average cycle, so the explicit queue pause
        // makes it larger than the 70 ms intra-burst period. It must still be
        // below the old 600 ms fallback timing.
        assert!(burst.shot_period_ms < PROTOTYPE17_SHOT_PERIOD_MS);
    }

    #[test]
    fn burst_queue_delay_accepts_the_tenfold_calibration_limit() {
        let engine = engine();
        let mut options = ProfileOptions {
            burst: true,
            burst_delay_multiplier: 10.0,
            crouch: false,
            ..ProfileOptions::default()
        };
        let at_limit = engine
            .calculate_pattern("THOMPSON", &options)
            .expect("THOMPSON burst pattern at limit");
        options.burst_delay_multiplier = 20.0;
        let above_limit = engine
            .calculate_pattern("THOMPSON", &options)
            .expect("THOMPSON burst pattern above limit");
        assert_eq!(at_limit, above_limit);
    }

    #[test]
    fn pattern_preview_compares_tracks_on_the_same_clock() {
        let engine = engine();
        let preview = engine
            .calculate_preview(
                "AK47",
                &ProfileOptions {
                    humanize_strength: 1.0,
                    ..ProfileOptions::default()
                },
                0xC0FF_EE11,
            )
            .expect("AK47 preview");

        assert_eq!(preview.vanilla.shots.len(), preview.randomized.shots.len());
        assert_eq!(preview.vanilla.shots.len(), 30);
        assert_eq!(
            preview
                .vanilla
                .samples
                .last()
                .map(|sample| sample.elapsed_ms),
            Some(preview.duration_ms)
        );
        assert_eq!(
            preview
                .randomized
                .samples
                .last()
                .map(|sample| sample.elapsed_ms),
            Some(preview.duration_ms)
        );
        assert_ne!(preview.vanilla.samples, preview.randomized.samples);

        for shot in &preview.randomized.shots {
            assert!(preview.randomized.samples.iter().any(|sample| {
                sample.elapsed_ms == shot.elapsed_ms && sample.x == shot.x && sample.y == shot.y
            }));
        }
    }

    #[test]
    fn t1_smg_is_included_in_the_checked_in_package() {
        let engine = engine();
        assert!(engine.profile("T1_SMG").is_some());
        assert!(engine
            .profile_ids()
            .iter()
            .any(|id| id.eq_ignore_ascii_case("T1_SMG")));
        assert_eq!(engine.profile_ids().len(), 17);
    }

    #[test]
    fn checked_in_package_uses_current_rust_magazine_lengths() {
        let engine = engine();
        for (profile_id, expected_shots) in [
            ("Custom SMG", 30_u16),
            ("T1_SMG", 18_u16),
            ("SKS", 15_u16),
            ("PROTOTYPE 17", 18_u16),
        ] {
            let profile = engine.profile(profile_id).expect("profile in PMFW");
            assert_eq!(profile.shots, expected_shots, "{profile_id} magazine size");
            assert_eq!(profile.points.len(), expected_shots as usize, "{profile_id} vector length");
        }
    }

    #[test]
    fn extended_magazine_uses_rust_ceil_125_percent_and_repeats_last_point() {
        let engine = engine();
        let options = ProfileOptions {
            extended_mags: true,
            ..ProfileOptions::default()
        };
        for (profile_id, expected_shots) in [
            ("AK47", 38_usize),
            ("THOMPSON", 25_usize),
            ("Custom SMG", 38_usize),
            ("PROTOTYPE 17", 23_usize),
            ("PYTHON", 6_usize),
        ] {
            let preview = engine
                .calculate_preview(profile_id, &options, 0x1234)
                .expect("preview for checked-in profile");
            assert_eq!(preview.vanilla.shots.len(), expected_shots, "{profile_id}");
            assert_eq!(preview.randomized.shots.len(), expected_shots, "{profile_id}");
        }
    }

    #[test]
    fn burst_preview_stops_at_exact_capacity_including_partial_final_queue() {
        let engine = engine();
        let preview = engine
            .calculate_preview(
                "AK47",
                &ProfileOptions {
                    burst: true,
                    extended_mags: true,
                    ..ProfileOptions::default()
                },
                0xBEEF,
            )
            .expect("AK47 burst preview");
        assert_eq!(preview.vanilla.shots.len(), 38);
        // 38 rounds are 12 complete queues plus a final two-round queue.
        assert_eq!(preview.vanilla.shots.len() % 3, 2);
    }
}
