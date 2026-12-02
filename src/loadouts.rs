use std::collections::BTreeMap;

use once_cell::sync::Lazy;
use parking_lot::Mutex;
use serde::{Deserialize, Serialize};

/// Desktop representation of a Rust loadout. It references an existing PMFW
/// profile instead of duplicating recoil vectors.
#[derive(Clone, Debug, Default, Serialize, Deserialize, PartialEq)]
#[serde(default)]
pub struct RustLoadout {
    pub name: String,
    pub base_profile: String,
    pub sight: String,
    pub muzzle: String,
    pub burst: bool,
    pub gas: bool,
    #[serde(rename = "extmag")]
    pub extended_mags: bool,
    #[serde(rename = "clicker")]
    pub auto_clicker: bool,
    #[serde(rename = "firemode")]
    pub fire_mode: String,
    #[serde(rename = "hipfire")]
    pub hipfire_multiplier: f32,
    #[serde(rename = "burst_delay")]
    pub burst_delay_multiplier: f32,
}

static LOADOUTS: Lazy<Mutex<BTreeMap<String, RustLoadout>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));

pub struct LoadoutStore;

impl LoadoutStore {
    pub fn list() -> BTreeMap<String, RustLoadout> { LOADOUTS.lock().clone() }

    pub fn get(name: &str) -> Option<RustLoadout> { LOADOUTS.lock().get(name).cloned() }

    pub fn save(mut loadout: RustLoadout) -> Result<(), String> {
        loadout.name = loadout.name.trim().to_string();
        loadout.base_profile = loadout.base_profile.trim().to_string();
        if loadout.name.is_empty() { return Err("Loadout name cannot be empty.".to_string()); }
        if loadout.base_profile.is_empty() { return Err("Loadout base profile cannot be empty.".to_string()); }
        if loadout.burst && loadout.gas { return Err("Burst module and gas compression are mutually exclusive.".to_string()); }
        if !loadout.hipfire_multiplier.is_finite() || !(0.1..=3.0).contains(&loadout.hipfire_multiplier) {
            return Err("Hip-fire multiplier must be between 0.1 and 3.0.".to_string());
        }
        if !loadout.burst_delay_multiplier.is_finite() || !(0.5..=10.0).contains(&loadout.burst_delay_multiplier) {
            return Err("Burst delay multiplier must be between 0.5 and 10.0.".to_string());
        }
        LOADOUTS.lock().insert(loadout.name.clone(), loadout);
        Ok(())
    }

    pub fn delete(name: &str) -> bool { LOADOUTS.lock().remove(name).is_some() }

    pub fn rename(current: &str, requested: &str) -> Result<(), String> {
        let new_name = requested.trim();
        if new_name.is_empty() { return Err("Loadout name cannot be empty.".to_string()); }
        let mut loadouts = LOADOUTS.lock();
        let mut loadout = loadouts.remove(current).ok_or_else(|| "Loadout was not found.".to_string())?;
        if new_name != current && loadouts.contains_key(new_name) {
            loadouts.insert(current.to_string(), loadout);
            return Err(format!("Loadout {new_name} already exists."));
        }
        loadout.name = new_name.to_string();
        loadouts.insert(new_name.to_string(), loadout);
        Ok(())
    }

    pub fn replace(loadouts: BTreeMap<String, RustLoadout>) { *LOADOUTS.lock() = loadouts; }
    pub fn snapshot() -> BTreeMap<String, RustLoadout> { Self::list() }
}

#[cfg(test)]
mod tests {
    use super::{LoadoutStore, RustLoadout};

    #[test]
    fn loadout_uses_shared_android_archive_field_names() {
        let value = serde_json::to_value(RustLoadout {
            name: "AK 8x".to_string(),
            base_profile: "AK47".to_string(),
            sight: "X8 Scope".to_string(),
            muzzle: "Silencer".to_string(),
            extended_mags: true,
            auto_clicker: false,
            fire_mode: "Burst (3)".to_string(),
            hipfire_multiplier: 1.0,
            burst_delay_multiplier: 1.43,
            ..Default::default()
        }).expect("loadout serializes");
        assert_eq!(value["base_profile"], "AK47");
        assert_eq!(value["extmag"], true);
        assert_eq!(value["clicker"], false);
        assert_eq!(value["firemode"], "Burst (3)");
        assert!(value.get("sensitivity").is_none());
    }

    #[test]
    fn mutually_exclusive_modules_are_rejected() {
        LoadoutStore::replace(Default::default());
        let result = LoadoutStore::save(RustLoadout {
            name: "invalid".to_string(),
            base_profile: "AK47".to_string(),
            burst: true,
            gas: true,
            hipfire_multiplier: 1.0,
            burst_delay_multiplier: 1.43,
            ..Default::default()
        });
        assert!(result.is_err());
    }
}
