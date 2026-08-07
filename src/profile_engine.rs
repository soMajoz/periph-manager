use std::sync::Arc;

use crate::macro_vault::MacroStep;
use crate::profile_firmware::{FirmwareProfile, ProfileFirmware};
use crate::kinematic::{kinematic_segment_position, TremorMode};

// `kinematic_position` remains the scalar compatibility primitive; the
// renderer uses its continuous-segment counterpart below so both paths share
// the same deterministic tremor model.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HumanizeMode {
    Off,
    Basic,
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
    pub gas: bool,
    pub extended_mags: bool,
    pub crouch: bool,
    pub smooth_step_ms: u64,
    pub humanize: HumanizeMode,
    pub humanize_strength: f32,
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
            gas: false,
            extended_mags: false,
            crouch: true,
            smooth_step_ms: 5,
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
            .map(|firmware| firmware.profiles.iter().map(|profile| profile.id.clone()).collect())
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
        self.firmware.as_ref().is_some_and(|firmware| !firmware.profiles.is_empty())
    }

    pub fn calculate_pattern(&self, profile_id: &str, options: &ProfileOptions) -> Option<Vec<MacroStep>> {
        let profile = self.profile(profile_id)?;
        let availability = self.module_availability(profile_id)?;
        // PMFW v2 stores one trajectory per profile; retain slot_num as a
        // compatibility input for callers that still serialize it.
        let _slot_num = options.slot_num.max(1);
        let shot_limit = if options.extended_mags && availability.extended_mags {
            ((profile.shots as f32) * 1.5).ceil() as u16
        } else {
            profile.shots
        };
        let bullets = shot_limit.min(profile.points.len() as u16) as usize;
        if bullets == 0 {
            return None;
        }
        let divisor = (-0.03 * options.sensitivity * options.ads_sensitivity * 3.6 * options.fov / 100.0).abs().max(0.01);
        let sight_multiplier = sight_multiplier(&availability, &profile.id, &options.sight);
        let mut recoil_multiplier = if options.muzzle_brake { 0.5 } else { 1.0 };
        if options.silencer && availability.silencer {
            recoil_multiplier *= if matches!(profile.id.as_str(), "THOMPSON" | "Custom SMG") { 0.9 } else { 0.85 };
        }
        if options.burst { recoil_multiplier *= 0.65; }
        if options.gas { recoil_multiplier *= 1.10; }
        let fire_rate_multiplier = (if options.muzzle_boost && availability.muzzle_boost { 0.9 } else { 1.0 })
            * (if options.burst { 0.70 } else { 1.0 })
            * (if options.gas { 1.20 } else { 1.0 });
        // Interpolate the displacement to the next shot over the complete
        // fire period. Keeping the path active during the former pause makes
        // the table a continuous trajectory while preserving the exact
        // endpoint at every shot boundary.
        let segment_ms = (profile.shot_period_ms * fire_rate_multiplier).round().max(1.0) as u64;
        let standing_multiplier = if options.crouch { 1.0 } else { 1.98 };
        let mut residual_x = 0.0;
        let mut residual_y = 0.0;
        let mut trajectory_x = 0_i32;
        let mut trajectory_y = 0_i32;
        let mut previous_delta_x = 0_i32;
        let mut previous_delta_y = 0_i32;
        let mut sent_x = 0_i32;
        let mut sent_y = 0_i32;
        let mut output = Vec::new();
        let tremor_mode = match options.humanize {
            HumanizeMode::Off => TremorMode::Off,
            HumanizeMode::Basic => TremorMode::RustBasic,
            HumanizeMode::Advanced => TremorMode::RustAdvanced,
        };
        for bullet in 0..bullets {
            let point = profile.points[bullet];
            let delta_x = point.x * standing_multiplier * sight_multiplier * recoil_multiplier / divisor + residual_x;
            let delta_y = point.y * standing_multiplier * sight_multiplier * recoil_multiplier / divisor + residual_y;
            let delta_x = delta_x.round() as i32;
            let delta_y = delta_y.round() as i32;
            residual_x = (point.x * standing_multiplier * sight_multiplier * recoil_multiplier / divisor + residual_x) - delta_x as f32;
            residual_y = (point.y * standing_multiplier * sight_multiplier * recoil_multiplier / divisor + residual_y) - delta_y as f32;
            let start_x = trajectory_x;
            let start_y = trajectory_y;
            trajectory_x += delta_x;
            trajectory_y += delta_y;
            let end_x = trajectory_x;
            let end_y = trajectory_y;
            let start_velocity_x = previous_delta_x;
            let start_velocity_y = previous_delta_y;
            previous_delta_x = delta_x;
            previous_delta_y = delta_y;
            let step_ms = options.smooth_step_ms.max(1);
            let parts = ((segment_ms + step_ms - 1) / step_ms).max(1);
            let base_delay = segment_ms / parts;
            for part in 1..=parts {
                let progress = part as f32 / parts as f32;
                // Keep the phase tied to the generated step timing. The
                // controller runs the same curve at a 1 ms cadence; the
                // desktop preview may group those ticks into larger steps.
                let elapsed_ms = bullet as f32 * segment_ms as f32
                    + part as f32 * segment_ms as f32 / parts as f32;
                let (intended_x, intended_y) = kinematic_segment_position(
                    start_x as f32,
                    start_y as f32,
                    end_x as f32,
                    end_y as f32,
                    start_velocity_x as f32,
                    start_velocity_y as f32,
                    delta_x as f32,
                    delta_y as f32,
                    progress,
                    options.humanize_strength,
                    tremor_mode,
                    bullet as u32,
                    elapsed_ms,
                );
                let intended_x = intended_x.round() as i32;
                let intended_y = intended_y.round() as i32;
                let remainder = segment_ms % parts;
                let delay_ms = base_delay + u64::from(part <= remainder);
                output.push(MacroStep { dx: intended_x - sent_x, dy: intended_y - sent_y, delay_ms });
                sent_x = intended_x;
                sent_y = intended_y;
            }
        }
        Some(output)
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
    let sight_capabilities = HOLO | SIMPLE | SMALL | X8 | X16 | HANDMADE;
    if capabilities & sight_capabilities != 0 { sights.push("None"); }
    if capabilities & HOLO != 0 { sights.push("Holosight"); }
    if capabilities & SIMPLE != 0 { sights.push("Simple Sight"); }
    if capabilities & SMALL != 0 { sights.push("Small Scope"); }
    if capabilities & HANDMADE != 0 { sights.push("Handmade"); }
    if capabilities & X8 != 0 { sights.push("X8 Scope"); }
    if capabilities & X16 != 0 { sights.push("X16 Scope"); }
    let mut muzzles = vec!["None"];
    if capabilities & BRAKE != 0 { muzzles.push("Muzzle Brake"); }
    if capabilities & BOOST != 0 { muzzles.push("Muzzle Boost"); }
    if capabilities & SILENCER != 0 { muzzles.push("Silencer"); }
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
    if !availability.sights.iter().any(|candidate| candidate.eq_ignore_ascii_case(sight)) {
        return 1.0;
    }
    match sight {
        "Holosight" => 0.9,
        "X8 Scope" => 0.8,
        "X16 Scope" => 0.75,
        "Handmade" => 0.95,
        _ if profile_id.eq_ignore_ascii_case("MINIGUN") => 1.0,
        _ => 1.0,
    }
}

#[cfg(test)]
mod tests {
    use super::{HumanizeMode, ProfileEngine, ProfileOptions};

    fn engine() -> ProfileEngine {
        ProfileEngine::from_bytes(include_bytes!("../firmware/profile_packages/rust_universal_modules.pmfw"))
            .expect("checked-in PMFW fixture remains valid")
    }

    #[test]
    fn module_matrix_hides_unsupported_slots() {
        let engine = engine();

        let python = engine.module_availability("PYTHON").expect("PYTHON fixture");
        assert!(python.sights.len() > 1);
        assert_eq!(python.muzzles, vec!["None"]);
        assert!(!python.burst && !python.gas && !python.extended_mags);

        let minigun = engine.module_availability("MINIGUN").expect("MINIGUN fixture");
        assert!(minigun.sights.is_empty());
        assert_eq!(minigun.muzzles, vec!["None"]);
        assert!(!minigun.silencer && !minigun.muzzle_boost);

        let hmlmg = engine.module_availability("HMLMG").expect("HMLMG fixture");
        assert!(hmlmg.gas);
        assert!(!hmlmg.burst && !hmlmg.extended_mags);

    }

    #[test]
    fn pmfw_humanization_is_deterministic() {
        let engine = engine();

        let options = ProfileOptions {
            humanize: HumanizeMode::Advanced,
            humanize_strength: 0.8,
            ..ProfileOptions::default()
        };
        let first = engine.calculate_pattern("AK47", &options).expect("AK47 pattern");
        let second = engine.calculate_pattern("AK47", &options).expect("AK47 pattern");
        assert_eq!(first, second);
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
        assert_eq!(
            extended.iter().map(|step| step.dx).sum::<i32>(),
            baseline.iter().map(|step| step.dx).sum::<i32>()
        );
        assert_eq!(
            extended.iter().map(|step| step.dy).sum::<i32>(),
            baseline.iter().map(|step| step.dy).sum::<i32>()
        );
        let segment_ms = engine
            .profile("AK47")
            .expect("AK47 profile")
            .shot_period_ms
            .round()
            .max(1.0) as usize;
        let step_ms = ProfileOptions::default().smooth_step_ms.max(1) as usize;
        let parts = ((segment_ms + step_ms - 1) / step_ms).max(1);
        for (kinematic_shot, linear_shot) in extended.chunks(parts).zip(baseline.chunks(parts)) {
            assert_eq!(
                kinematic_shot.iter().map(|step| step.dx).sum::<i32>(),
                linear_shot.iter().map(|step| step.dx).sum::<i32>()
            );
            assert_eq!(
                kinematic_shot.iter().map(|step| step.dy).sum::<i32>(),
                linear_shot.iter().map(|step| step.dy).sum::<i32>()
            );
        }
        assert!(extended
            .iter()
            .zip(&baseline)
            .any(|(kinematic, linear)| kinematic.dx != linear.dx || kinematic.dy != linear.dy));
    }

    #[test]
    fn trajectory_has_no_inter_segment_pause() {
        let engine = engine();
        let options = ProfileOptions::default();
        let pattern = engine
            .calculate_pattern("AK47", &options)
            .expect("AK47 pattern");

        let largest_delay = pattern.iter().map(|step| step.delay_ms).max().unwrap_or(0);
        assert!(
            largest_delay <= options.smooth_step_ms + 1,
            "trajectory contains a pause of {largest_delay} ms between movement segments"
        );
        let segment_ms = engine
            .profile("AK47")
            .expect("AK47 profile")
            .shot_period_ms
            .round()
            .max(1.0) as u64;
        let step_ms = options.smooth_step_ms.max(1);
        let parts = ((segment_ms + step_ms - 1) / step_ms).max(1) as usize;
        for segment in pattern.chunks(parts) {
            assert_eq!(segment.iter().map(|step| step.delay_ms).sum::<u64>(), segment_ms);
        }
    }

    #[test]
    fn t1_smg_is_included_in_the_checked_in_package() {
        let engine = engine();
        assert!(engine.profile("T1_SMG").is_some());
        assert!(engine.profile_ids().iter().any(|id| id.eq_ignore_ascii_case("T1_SMG")));
        assert_eq!(engine.profile_ids().len(), 17);
    }
}
