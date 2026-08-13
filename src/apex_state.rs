use serde::{Deserialize, Serialize};

use crate::app_state::normalize_bind;

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub enum ApexResolution {
    R1920x1080,
    R2560x1440,
}

impl Default for ApexResolution {
    fn default() -> Self {
        Self::R1920x1080
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub enum ApexUiMode {
    Full,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub enum ApexGamepadJitterMode {
    RadialStick,
    #[serde(alias = "SteamMouse")]
    HidMouse,
}

impl Default for ApexGamepadJitterMode {
    fn default() -> Self {
        Self::HidMouse
    }
}

impl Default for ApexUiMode {
    fn default() -> Self {
        Self::Full
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct ApexSettings {
    pub resolution: ApexResolution,
    pub e_action_enabled: bool,
    pub sequence_enabled: bool,
    pub jitter_enabled: bool,
    pub armor_enabled: bool,
    pub superglide_enabled: bool,
    pub quick_rope_enabled: bool,
    pub mantle_ui: ApexUiMode,
    pub x1_bind: String,
    pub x2_bind: String,
    pub caps_bind: String,
    pub scroll_bind: String,
    pub shift_bind: String,
    pub e_bind: String,
    pub space_bind: String,
    pub w_bind: String,
    pub wheel_up_bind: String,
    pub armor_idle_ms: u32,
    pub jitter_stick_amplitude: u32,
    pub jitter_direction_ms: u32,
    pub jitter_radial_size_percent: u32,
    pub jitter_radial_inner_percent: u32,
    pub gamepad_jitter_mode: ApexGamepadJitterMode,
    #[serde(alias = "steam_mouse_amplitude")]
    pub hid_mouse_amplitude: u32,
    #[serde(alias = "steam_mouse_pulse_ms")]
    pub hid_mouse_dwell_ms: u32,
    #[serde(alias = "steam_rate_scale_percent")]
    pub hid_mouse_rate_scale_percent: u32,
}

impl Default for ApexSettings {
    fn default() -> Self {
        Self {
            resolution: ApexResolution::default(),
            e_action_enabled: true,
            sequence_enabled: true,
            jitter_enabled: false,
            armor_enabled: true,
            superglide_enabled: true,
            quick_rope_enabled: true,
            mantle_ui: ApexUiMode::default(),
            x1_bind: "Mouse 4".to_string(),
            x2_bind: "Mouse 5".to_string(),
            caps_bind: "Caps Lock".to_string(),
            scroll_bind: "Scroll Lock".to_string(),
            shift_bind: "Left Shift".to_string(),
            e_bind: "E".to_string(),
            space_bind: "Space".to_string(),
            w_bind: "W".to_string(),
            wheel_up_bind: "Wheel Up".to_string(),
            armor_idle_ms: 20,
            jitter_stick_amplitude: 8_192,
            jitter_direction_ms: 20,
            jitter_radial_size_percent: 100,
            jitter_radial_inner_percent: 50,
            gamepad_jitter_mode: ApexGamepadJitterMode::default(),
            hid_mouse_amplitude: 4,
            hid_mouse_dwell_ms: 1,
            hid_mouse_rate_scale_percent: 100,
        }
    }
}

impl ApexSettings {
    pub fn apply_neutral_parameter(&mut self, key: &str, value: &str) -> bool {
        fn flag(value: &str) -> Option<bool> {
            match value.trim() {
                "1" | "true" | "on" => Some(true),
                "0" | "false" | "off" => Some(false),
                _ => None,
            }
        }

        let Some(field_id) = key
            .strip_prefix("c1.f")
            .and_then(|field| field.parse::<u16>().ok())
        else {
            return false;
        };
        match field_id {
            6 => self.e_action_enabled = match flag(value) { Some(value) => value, None => return false },
            7 => self.jitter_enabled = match flag(value) { Some(value) => value, None => return false },
            8 => self.armor_enabled = match flag(value) { Some(value) => value, None => return false },
            9 => self.sequence_enabled = match flag(value) { Some(value) => value, None => return false },
            10 => self.superglide_enabled = match flag(value) { Some(value) => value, None => return false },
            11 => self.quick_rope_enabled = match flag(value) { Some(value) => value, None => return false },
            12..=20 => {
                if value.trim().is_empty() {
                    return false;
                }
                let normalized = normalize_bind(value);
                match field_id {
                    12 => self.x1_bind = normalized,
                    13 => self.x2_bind = normalized,
                    14 => self.caps_bind = normalized,
                    15 => self.scroll_bind = normalized,
                    16 => self.shift_bind = normalized,
                    17 => self.e_bind = normalized,
                    18 => self.space_bind = normalized,
                    19 => self.w_bind = normalized,
                    20 => self.wheel_up_bind = normalized,
                    _ => unreachable!(),
                }
            }
            21 => {
                let Ok(idle_ms) = value.parse::<u32>() else { return false };
                if !(1..=1_000).contains(&idle_ms) {
                    return false;
                }
                self.armor_idle_ms = idle_ms;
            }
            22 => {
                self.resolution = match value {
                    "1920x1080" => ApexResolution::R1920x1080,
                    "2560x1440" => ApexResolution::R2560x1440,
                    _ => return false,
                };
            }
            23 => {
                let Ok(amplitude) = value.parse::<u32>() else { return false };
                if !(256..=16_384).contains(&amplitude) {
                    return false;
                }
                self.jitter_stick_amplitude = amplitude;
            }
            24 => {
                let Ok(direction_ms) = value.parse::<u32>() else { return false };
                if !(4..=80).contains(&direction_ms) {
                    return false;
                }
                self.jitter_direction_ms = direction_ms;
            }
            25 => {
                let Ok(radial_size) = value.parse::<u32>() else { return false };
                if !(5..=100).contains(&radial_size) {
                    return false;
                }
                self.jitter_radial_size_percent = radial_size;
            }
            26 => {
                let Ok(radial_inner) = value.parse::<u32>() else { return false };
                if radial_inner > 95 {
                    return false;
                }
                self.jitter_radial_inner_percent = radial_inner;
            }
            27 => {
                self.gamepad_jitter_mode = match value {
                    "radial_stick" | "0" => ApexGamepadJitterMode::RadialStick,
                    "hid_mouse" | "steam_mouse" | "1" => ApexGamepadJitterMode::HidMouse,
                    _ => return false,
                };
            }
            28 => {
                let Ok(amplitude) = value.parse::<u32>() else { return false };
                if !(1..=40).contains(&amplitude) {
                    return false;
                }
                self.hid_mouse_amplitude = amplitude;
            }
            29 => {
                let Ok(pulse_ms) = value.parse::<u32>() else { return false };
                if !(1..=10).contains(&pulse_ms) {
                    return false;
                }
                self.hid_mouse_dwell_ms = pulse_ms;
            }
            30 => {
                let Ok(rate_scale) = value.parse::<u32>() else { return false };
                if !(50..=400).contains(&rate_scale) {
                    return false;
                }
                self.hid_mouse_rate_scale_percent = rate_scale;
            }
            _ => return false,
        }
        true
    }

    pub fn sanitize(&mut self) {
        self.armor_idle_ms = self.armor_idle_ms.clamp(1, 1_000);
        self.jitter_stick_amplitude = self.jitter_stick_amplitude.clamp(256, 16_384);
        self.jitter_direction_ms = self.jitter_direction_ms.clamp(4, 80);
        self.jitter_radial_size_percent = self.jitter_radial_size_percent.clamp(5, 100);
        self.jitter_radial_inner_percent = self.jitter_radial_inner_percent.min(95);
        self.hid_mouse_amplitude = self.hid_mouse_amplitude.clamp(1, 40);
        self.hid_mouse_dwell_ms = self.hid_mouse_dwell_ms.clamp(1, 10);
        self.hid_mouse_rate_scale_percent = self.hid_mouse_rate_scale_percent.clamp(50, 400);
        for bind in [
            &mut self.x1_bind,
            &mut self.x2_bind,
            &mut self.caps_bind,
            &mut self.scroll_bind,
            &mut self.shift_bind,
            &mut self.e_bind,
            &mut self.space_bind,
            &mut self.w_bind,
            &mut self.wheel_up_bind,
        ] {
            *bind = normalize_bind(bind);
        }
    }
}
