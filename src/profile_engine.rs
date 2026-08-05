use std::sync::Arc;

use crate::macro_vault::MacroStep;
use crate::profile_firmware::{FirmwareProfile, ProfileFirmware};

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
            .map(|firmware| firmware.profiles.iter().filter(|profile| !is_t1_smg(&profile.id)).map(|profile| profile.id.clone()).collect())
            .unwrap_or_default()
    }

    pub fn profile(&self, id: &str) -> Option<&FirmwareProfile> {
        self.firmware.as_ref()?.profile(id).filter(|profile| !is_t1_smg(&profile.id))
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
        let action_ms = (profile.attack_ms * fire_rate_multiplier).round().max(1.0) as u64;
        let pause_ms = ((profile.shot_period_ms * fire_rate_multiplier).round().max(1.0) as u64)
            .saturating_sub(action_ms);
        let standing_multiplier = if options.crouch { 1.0 } else { 1.98 };
        let mut residual_x = 0.0;
        let mut residual_y = 0.0;
        let mut output = Vec::new();
        for bullet in 0..bullets {
            let point = profile.points[bullet];
            let target_x = point.x * standing_multiplier * sight_multiplier * recoil_multiplier / divisor + residual_x;
            let target_y = point.y * standing_multiplier * sight_multiplier * recoil_multiplier / divisor + residual_y;
            let total_x = target_x.round() as i32;
            let total_y = target_y.round() as i32;
            residual_x = target_x - total_x as f32;
            residual_y = target_y - total_y as f32;
            let parts = (action_ms / options.smooth_step_ms.max(1)).max(1);
            let base_delay = action_ms / parts;
            let mut sent_x = 0;
            let mut sent_y = 0;
            for part in 1..=parts {
                let damping = 1.0 - (part as f32 / parts as f32);
                let mut intended_x = ((total_x as f32) * part as f32 / parts as f32).round() as i32;
                let mut intended_y = ((total_y as f32) * part as f32 / parts as f32).round() as i32;
                if options.humanize != HumanizeMode::Off && part < parts {
                    let amp_scale = if options.humanize == HumanizeMode::Basic { 0.35 } else { 0.75 } * options.humanize_strength;
                    let elapsed_ms = bullet as f32 * action_ms as f32 + part as f32 * options.smooth_step_ms as f32;
                    let tremor_x = (elapsed_ms * 0.06283).sin() * amp_scale * damping;
                    let tremor_y = (elapsed_ms * 0.06283 + 1.5708).cos() * amp_scale * damping;
                    intended_x = (intended_x as f32 + tremor_x).round() as i32;
                    intended_y = (intended_y as f32 + tremor_y).round() as i32;
                }
                let delay_ms = base_delay + if part == parts { action_ms % parts + pause_ms } else { 0 };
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

fn is_t1_smg(id: &str) -> bool {
    id.replace('_', " ").trim().eq_ignore_ascii_case("T1 SMG")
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
    fn t1_smg_is_not_selectable_even_if_a_package_contains_it() {
        let engine = engine();
        assert!(engine.profile("T1_SMG").is_none());
        assert!(!engine.profile_ids().iter().any(|id| id.eq_ignore_ascii_case("T1_SMG")));
    }
}
