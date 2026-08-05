use std::sync::Arc;

use parking_lot::Mutex;
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum DevicePreset {
    Standby,
    Alpha,
    Beta,
    Gamma,
    Delta,
    Epsilon,
    Zeta,
}

#[derive(Clone, Serialize, Deserialize)]
pub struct ControllerConfig {
    pub active_preset: DevicePreset,
    pub variance_pct: u8,
    pub target_port: String,
    pub is_attached: bool,
}

pub type SharedState = Arc<Mutex<ControllerConfig>>;

impl Default for ControllerConfig {
    fn default() -> Self {
        Self {
            active_preset: DevicePreset::Standby,
            variance_pct: 0,
            target_port: "COM11".to_string(),
            is_attached: false,
        }
    }
}
