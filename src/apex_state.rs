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
        }
    }
}

impl ApexSettings {
    pub fn sanitize(&mut self) {
        self.armor_idle_ms = self.armor_idle_ms.clamp(1, 1_000);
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
