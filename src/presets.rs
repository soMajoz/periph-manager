use std::collections::BTreeMap;
use std::fs;
use std::path::PathBuf;

use serde::{Deserialize, Serialize};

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
        let path = Self::file_path();
        fs::read_to_string(path)
            .ok()
            .and_then(|raw| serde_json::from_str(&raw).ok())
            .unwrap_or_default()
    }

    pub fn get(name: &str) -> Option<MacroPreset> {
        Self::list().remove(name)
    }

    pub fn save(preset: MacroPreset) -> Result<(), String> {
        let name = preset.name.trim().to_string();
        if name.is_empty() {
            return Err("Preset name cannot be empty.".to_string());
        }
        let mut presets = Self::list();
        presets.insert(name, preset);
        Self::write(&presets)
    }

    pub fn delete(name: &str) -> Result<bool, String> {
        let mut presets = Self::list();
        let existed = presets.remove(name).is_some();
        if existed {
            Self::write(&presets)?;
        }
        Ok(existed)
    }

    fn write(presets: &BTreeMap<String, MacroPreset>) -> Result<(), String> {
        let root = Self::root();
        fs::create_dir_all(&root).map_err(|err| format!("Cannot create preset folder: {err}"))?;
        let raw = serde_json::to_string_pretty(presets).map_err(|err| err.to_string())?;
        fs::write(Self::file_path(), raw).map_err(|err| format!("Cannot save presets: {err}"))
    }

    fn file_path() -> PathBuf {
        Self::root().join("presets.json")
    }

    fn root() -> PathBuf {
        std::env::var_os("LOCALAPPDATA")
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from("."))
            .join("PeripheralManager")
    }
}
