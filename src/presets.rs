use std::collections::BTreeMap;

use once_cell::sync::Lazy;
use parking_lot::Mutex;
use serde::{Deserialize, Serialize};

static PRESETS: Lazy<Mutex<BTreeMap<String, MacroPreset>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct MacroPreset {
    pub name: String,
    pub pack_name: Option<String>,
    pub macro_name: String,
    pub sight: String,
    pub muzzle: String,
    pub sensitivity: f32,
    pub ads_sensitivity: f32,
    pub fov: u16,
    pub pull_strength: u16,
    pub humanize: bool,
    pub delay_ms: u64,
    pub trigger_button: Option<String>,
    pub toggle_button: Option<String>,
}

impl Default for MacroPreset {
    fn default() -> Self {
        Self {
            name: "New Preset".to_string(),
            pack_name: None,
            macro_name: "None".to_string(),
            sight: "None".to_string(),
            muzzle: "None".to_string(),
            sensitivity: 0.400,
            ads_sensitivity: 0.833,
            fov: 78,
            pull_strength: 100,
            humanize: false,
            delay_ms: 15,
            trigger_button: None,
            toggle_button: None,
        }
    }
}

pub struct PresetStore;

impl PresetStore {
    pub fn list() -> BTreeMap<String, MacroPreset> {
        PRESETS.lock().clone()
    }

    pub fn get(name: &str) -> Option<MacroPreset> {
        PRESETS.lock().get(name).cloned()
    }

    pub fn save(preset: MacroPreset) -> Result<(), String> {
        let name = preset.name.trim().to_string();
        if name.is_empty() {
            return Err("Preset name cannot be empty.".to_string());
        }
        PRESETS.lock().insert(name, preset);
        Ok(())
    }

    pub fn delete(name: &str) -> Result<bool, String> {
        Ok(PRESETS.lock().remove(name).is_some())
    }

    pub fn snapshot() -> BTreeMap<String, MacroPreset> {
        Self::list()
    }

    pub fn replace(presets: BTreeMap<String, MacroPreset>) {
        *PRESETS.lock() = presets;
    }
}

#[cfg(test)]
mod tests {
    use std::collections::BTreeMap;

    use super::{MacroPreset, PresetStore};

    #[test]
    fn presets_are_kept_in_memory_for_the_current_session() {
        PresetStore::replace(BTreeMap::new());
        PresetStore::save(MacroPreset { name: "Temporary".to_string(), ..Default::default() }).expect("preset saves in memory");

        assert_eq!(PresetStore::snapshot()["Temporary"].name, "Temporary");
    }
}
