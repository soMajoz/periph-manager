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

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct VectorOffset {
    pub dx: i32,
    pub dy: i32,
    pub interval_ms: u64,
}

pub struct ProfileCatalog;

impl ProfileCatalog {
    pub fn fetch_trajectory(preset: DevicePreset) -> Vec<VectorOffset> {
        match preset {
            DevicePreset::Alpha => vec![
                VectorOffset { dx: -3, dy: 38, interval_ms: 133 },
                VectorOffset { dx: -5, dy: 39, interval_ms: 133 },
                VectorOffset { dx: -8, dy: 41, interval_ms: 133 },
                VectorOffset { dx: 12, dy: 42, interval_ms: 133 },
                VectorOffset { dx: 22, dy: 40, interval_ms: 133 },
                VectorOffset { dx: 26, dy: 38, interval_ms: 133 },
                VectorOffset { dx: 22, dy: 36, interval_ms: 133 },
                VectorOffset { dx: -14, dy: 35, interval_ms: 133 },
                VectorOffset { dx: -24, dy: 36, interval_ms: 133 },
                VectorOffset { dx: -26, dy: 38, interval_ms: 133 },
                VectorOffset { dx: -20, dy: 35, interval_ms: 133 },
                VectorOffset { dx: 15, dy: 34, interval_ms: 133 },
                VectorOffset { dx: 24, dy: 33, interval_ms: 133 },
                VectorOffset { dx: 26, dy: 32, interval_ms: 133 },
                VectorOffset { dx: 18, dy: 32, interval_ms: 133 },
            ],
            DevicePreset::Gamma => vec![
                VectorOffset { dx: -2, dy: 24, interval_ms: 100 },
                VectorOffset { dx: -4, dy: 26, interval_ms: 100 },
                VectorOffset { dx: -6, dy: 27, interval_ms: 100 },
                VectorOffset { dx: 8,  dy: 28, interval_ms: 100 },
                VectorOffset { dx: 14, dy: 27, interval_ms: 100 },
                VectorOffset { dx: 16, dy: 25, interval_ms: 100 },
                VectorOffset { dx: -10, dy: 24, interval_ms: 100 },
                VectorOffset { dx: -16, dy: 25, interval_ms: 100 },
                VectorOffset { dx: 12, dy: 24, interval_ms: 100 },
                VectorOffset { dx: 15, dy: 23, interval_ms: 100 },
            ],
            DevicePreset::Beta => vec![
                VectorOffset { dx: -2, dy: 30, interval_ms: 120 },
                VectorOffset { dx: -4, dy: 31, interval_ms: 120 },
                VectorOffset { dx: -6, dy: 32, interval_ms: 120 },
                VectorOffset { dx: 10, dy: 31, interval_ms: 120 },
                VectorOffset { dx: 16, dy: 29, interval_ms: 120 },
                VectorOffset { dx: -12, dy: 28, interval_ms: 120 },
                VectorOffset { dx: -15, dy: 27, interval_ms: 120 },
                VectorOffset { dx: 14, dy: 27, interval_ms: 120 },
            ],
            DevicePreset::Delta => vec![
                VectorOffset { dx: -2, dy: 22, interval_ms: 130 },
                VectorOffset { dx: -4, dy: 24, interval_ms: 130 },
                VectorOffset { dx: 6,  dy: 25, interval_ms: 130 },
                VectorOffset { dx: 10, dy: 24, interval_ms: 130 },
                VectorOffset { dx: -8,  dy: 23, interval_ms: 130 },
                VectorOffset { dx: -10, dy: 22, interval_ms: 130 },
            ],
            DevicePreset::Epsilon => vec![
                VectorOffset { dx: -1, dy: 18, interval_ms: 85 },
                VectorOffset { dx: -3, dy: 20, interval_ms: 85 },
                VectorOffset { dx: 5,  dy: 21, interval_ms: 85 },
                VectorOffset { dx: -7, dy: 20, interval_ms: 85 },
                VectorOffset { dx: 9,  dy: 19, interval_ms: 85 },
            ],
            DevicePreset::Zeta => vec![
                VectorOffset { dx: -4, dy: 45, interval_ms: 100 },
                VectorOffset { dx: -6, dy: 46, interval_ms: 100 },
                VectorOffset { dx: 8,  dy: 47, interval_ms: 100 },
                VectorOffset { dx: -10, dy: 45, interval_ms: 100 },
                VectorOffset { dx: 12, dy: 44, interval_ms: 100 },
                VectorOffset { dx: -14, dy: 44, interval_ms: 100 },
            ],
            DevicePreset::Standby => vec![],
        }
    }
}

#[derive(Clone, Serialize, Deserialize)]
pub struct ControllerConfig {
    pub active_preset: DevicePreset,
    pub variance_pct: u8,
    pub target_port: String,
    pub is_attached: bool,
}

impl Default for ControllerConfig {
    fn default() -> Self {
        Self {
            active_preset: DevicePreset::Alpha,
            variance_pct: 5,
            target_port: "COM11".to_string(),
            is_attached: false,
        }
    }
}

pub type SharedState = Arc<Mutex<ControllerConfig>>;
