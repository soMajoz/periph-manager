use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::PathBuf;

use serde::{Deserialize, Serialize};

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(default)]
pub struct ControlSettings {
    pub sensitivity: f32,
    pub ads_sensitivity: f32,
    pub fov: f32,
    pub crouch_enabled: bool,
    pub crouch_bind: String,
    pub humanizer_enabled: bool,
    pub humanizer_strength: f32,
    pub profile_cycle_bind: String,
    pub macro_toggle_bind: String,
    pub ads_only_enabled: bool,
    pub ads_bind: String,
}

impl Default for ControlSettings {
    fn default() -> Self {
        Self {
            sensitivity: 0.7,
            ads_sensitivity: 0.7,
            fov: 90.0,
            crouch_enabled: true,
            crouch_bind: "Left Ctrl".to_string(),
            humanizer_enabled: false,
            humanizer_strength: 1.0,
            profile_cycle_bind: "Left Alt".to_string(),
            macro_toggle_bind: "Unbound".to_string(),
            ads_only_enabled: true,
            ads_bind: "Mouse Right".to_string(),
        }
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct WeaponSettings {
    pub activation_bind: String,
    pub sight: String,
    pub silencer: bool,
    pub muzzle_boost: bool,
}

impl Default for WeaponSettings {
    fn default() -> Self { Self { activation_bind: "Unbound".to_string(), sight: "None".to_string(), silencer: false, muzzle_boost: false } }
}

#[derive(Clone, Debug, Serialize, Deserialize, Default)]
#[serde(default)]
pub struct SavedControlState {
    pub sara_script_path: Option<String>,
    pub selected_weapon: Option<String>,
    pub control: ControlSettings,
    pub weapons: BTreeMap<String, WeaponSettings>,
    pub profile_order: Vec<String>,
    pub profile_names: BTreeMap<String, String>,
}

impl SavedControlState {
    pub fn assign_bind(&mut self, weapon: &str, bind: &str) -> Result<(), String> {
        let bind = normalize_bind(bind);
        if bind != "Unbound" {
            if let Some((other, _)) = self.weapons.iter().find(|(name, settings)| name.as_str() != weapon && settings.activation_bind == bind) {
                return Err(format!("{bind} is already assigned to {other}."));
            }
        }
        self.weapons.entry(weapon.to_string()).or_default().activation_bind = bind;
        Ok(())
    }

    pub fn set_crouch_bind(&mut self, bind: &str) {
        self.control.crouch_bind = normalize_bind(bind);
    }

    pub fn ordered_profiles(&self, available: &[&str]) -> Vec<String> {
        let mut order = Vec::with_capacity(available.len());
        for profile in &self.profile_order {
            if available.contains(&profile.as_str()) && !order.contains(profile) {
                order.push(profile.clone());
            }
        }
        for profile in available {
            if !order.iter().any(|saved| saved == profile) {
                order.push((*profile).to_string());
            }
        }
        order
    }

    pub fn rename_profile(&mut self, profile: &str, name: &str) {
        let name = name.trim();
        if name.is_empty() || name == profile {
            self.profile_names.remove(profile);
        } else {
            self.profile_names.insert(profile.to_string(), name.to_string());
        }
    }

    pub fn profile_label<'a>(&'a self, profile: &'a str) -> &'a str {
        self.profile_names
            .get(profile)
            .map(String::as_str)
            .filter(|name| !name.is_empty())
            .unwrap_or(profile)
    }

    pub fn load() -> Self {
        let mut state = fs::read_to_string(Self::path())
            .ok()
            .and_then(|raw| serde_json::from_str::<Self>(&raw).ok())
            .unwrap_or_default();
        state.sanitize();
        state
    }

    pub fn sanitize(&mut self) {
        self.control.fov = self.control.fov.clamp(1.0, 90.0);
        self.control.crouch_bind = normalize_bind(&self.control.crouch_bind);
        self.control.profile_cycle_bind = normalize_bind(&self.control.profile_cycle_bind);
        self.control.macro_toggle_bind = normalize_bind(&self.control.macro_toggle_bind);
        self.control.ads_bind = normalize_bind(&self.control.ads_bind);
        for settings in self.weapons.values_mut() {
            settings.activation_bind = normalize_bind(&settings.activation_bind);
        }
        let mut seen_profiles = BTreeSet::new();
        self.profile_order.retain(|profile| !profile.trim().is_empty() && seen_profiles.insert(profile.clone()));
        self.profile_names.retain(|_, name| {
            *name = name.trim().to_string();
            !name.is_empty()
        });
    }

    pub fn save(&self) -> Result<(), String> {
        let path = Self::path();
        if let Some(parent) = path.parent() { fs::create_dir_all(parent).map_err(|error| error.to_string())?; }
        fs::write(path, serde_json::to_string_pretty(self).map_err(|error| error.to_string())?).map_err(|error| error.to_string())
    }

    fn path() -> PathBuf {
        std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(|| PathBuf::from(".")).join("PeripheralManager").join("control-state.json")
    }
}

pub fn normalize_bind(bind: &str) -> String {
    let value = bind.split_whitespace().collect::<Vec<_>>().join(" ");
    if value.is_empty() { "Unbound".to_string() } else { value }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn assign_bind_normalizes_and_rejects_duplicates() {
        let mut state = SavedControlState::default();
        assert_eq!(state.assign_bind("AK47", "  Mouse 4 "), Ok(()));
        assert_eq!(state.weapons["AK47"].activation_bind, "Mouse 4");
        assert_eq!(state.assign_bind("LR300", "Mouse 4"), Err("Mouse 4 is already assigned to AK47.".to_string()));
    }

    #[test]
    fn crouch_bind_uses_the_same_normalized_capture_value() {
        let mut state = SavedControlState::default();
        state.set_crouch_bind("  Mouse   5 ");
        assert_eq!(state.control.crouch_bind, "Mouse 5");
    }

    #[test]
    fn macro_toggle_bind_is_saved_with_the_same_normalization_as_other_controls() {
        let mut state = SavedControlState::default();
        state.control.macro_toggle_bind = normalize_bind("  Mouse   7 ");

        assert_eq!(state.control.macro_toggle_bind, "Mouse 7");
    }

    #[test]
    fn sanitize_clamps_persisted_fov_and_keeps_control_defaults() {
        let mut state = SavedControlState::default();
        state.control.fov = 140.0;

        state.sanitize();

        assert_eq!(state.control.fov, 90.0);
        assert_eq!(state.control.profile_cycle_bind, "Left Alt");
        assert_eq!(state.control.ads_bind, "Mouse Right");
        assert!(state.control.ads_only_enabled);
    }

    #[test]
    fn profile_order_keeps_saved_drag_order_and_appends_new_profiles() {
        let mut state = SavedControlState::default();
        state.profile_order = vec!["P250".to_string(), "AK47".to_string(), "Removed weapon".to_string()];

        let order = state.ordered_profiles(&["AK47", "LR300", "P250"]);

        assert_eq!(order, vec!["P250", "AK47", "LR300"]);
    }

    #[test]
    fn renamed_profile_is_stored_separately_from_its_engine_identifier() {
        let mut state = SavedControlState::default();
        state.rename_profile("AK47", "My AK");

        assert_eq!(state.profile_label("AK47"), "My AK");
        assert_eq!(state.profile_label("LR300"), "LR300");
    }

    #[test]
    fn old_saved_state_without_profile_library_fields_keeps_the_sara_import() {
        let mut raw = serde_json::to_value(SavedControlState::default()).expect("default state serializes");
        let object = raw.as_object_mut().expect("saved state is an object");
        object.remove("profile_order");
        object.remove("profile_names");
        object.insert("sara_script_path".to_string(), serde_json::Value::String("C:/profiles/main.lua".to_string()));

        let state: SavedControlState = serde_json::from_value(raw).expect("old saved state remains readable");

        assert_eq!(state.sara_script_path.as_deref(), Some("C:/profiles/main.lua"));
        assert!(state.profile_order.is_empty());
        assert!(state.profile_names.is_empty());
    }
}
