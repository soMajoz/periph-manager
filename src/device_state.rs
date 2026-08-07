use std::collections::BTreeMap;
use std::path::{Component, Path, PathBuf};

use base64::engine::general_purpose::STANDARD as BASE64_STANDARD;
use chrono::Utc;
use serde::{Deserialize, Serialize};

use crate::app_state::SavedControlState;
use crate::macro_vault::MacroVault;
use crate::presets::{MacroPreset, PresetStore};

pub const DEVICE_ARCHIVE_VERSION: u32 = 1;

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct VaultFile {
    pub path: String,
    #[serde(with = "base64_bytes")]
    pub contents: Vec<u8>,
}

impl VaultFile {
    pub fn new(path: impl Into<String>, contents: Vec<u8>) -> Self {
        Self { path: path.into(), contents }
    }

    pub fn relative_path(&self) -> PathBuf {
        PathBuf::from(&self.path)
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct VaultArchive {
    #[serde(with = "optional_base64_bytes")]
    pub index_pvault: Option<Vec<u8>>,
    pub pack_files: Vec<VaultFile>,
}

impl VaultArchive {
    pub fn validate(&self) -> Result<(), String> {
        for file in &self.pack_files {
            let path = Path::new(&file.path);
            let mut parts = path.components();
            if !matches!(parts.next(), Some(Component::Normal(first)) if first == "packs")
                || parts.clone().next().is_none()
                || path.components().any(|part| !matches!(part, Component::Normal(_)))
            {
                return Err(format!("Unsafe Macro Vault path: {}", file.path));
            }
        }
        Ok(())
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DeviceArchive {
    pub format_version: u32,
    pub created_at_utc: String,
    pub control_state: SavedControlState,
    pub macro_vault: VaultArchive,
    #[serde(default)]
    pub presets: BTreeMap<String, MacroPreset>,
}

#[derive(Clone, Debug)]
pub struct RestoredState {
    pub control_state: SavedControlState,
}

impl DeviceArchive {
    pub fn from_session(control_state: &SavedControlState) -> Result<Vec<u8>, String> {
        Self::from_parts(control_state.clone(), MacroVault::export_archive()?, PresetStore::snapshot())
    }

    pub fn from_parts(
        control_state: SavedControlState,
        macro_vault: VaultArchive,
        presets: BTreeMap<String, MacroPreset>,
    ) -> Result<Vec<u8>, String> {
        macro_vault.validate()?;
        serde_json::to_vec(&Self {
            format_version: DEVICE_ARCHIVE_VERSION,
            created_at_utc: Utc::now().to_rfc3339(),
            control_state,
            macro_vault,
            presets,
        }).map_err(|error| format!("Cannot serialize device archive: {error}"))
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, String> {
        let archive: Self = serde_json::from_slice(bytes).map_err(|error| format!("Invalid device archive: {error}"))?;
        if archive.format_version != DEVICE_ARCHIVE_VERSION {
            return Err(format!("Unsupported device archive format {}.", archive.format_version));
        }
        archive.macro_vault.validate()?;
        Ok(archive)
    }

    pub fn restore_to_runtime(bytes: &[u8]) -> Result<RestoredState, String> {
        let archive = Self::decode(bytes)?;
        MacroVault::replace_archive(&archive.macro_vault)?;
        PresetStore::replace(archive.presets.clone());
        Ok(RestoredState { control_state: archive.control_state })
    }
}

pub fn crc32(bytes: &[u8]) -> u32 {
    crc32fast::hash(bytes)
}

pub fn archive_identity(bytes: &[u8]) -> Result<u32, String> {
    let mut archive = DeviceArchive::decode(bytes)?;
    archive.created_at_utc.clear();
    let canonical = serde_json::to_vec(&archive)
        .map_err(|error| format!("Cannot canonicalize device archive: {error}"))?;
    Ok(crc32(&canonical))
}

mod base64_bytes {
    use base64::Engine;
    use serde::{Deserialize, Deserializer, Serializer};

    pub fn serialize<S: Serializer>(value: &[u8], serializer: S) -> Result<S::Ok, S::Error> {
        serializer.serialize_str(&super::BASE64_STANDARD.encode(value))
    }

    pub fn deserialize<'de, D: Deserializer<'de>>(deserializer: D) -> Result<Vec<u8>, D::Error> {
        let value = String::deserialize(deserializer)?;
        super::BASE64_STANDARD.decode(value).map_err(serde::de::Error::custom)
    }
}

mod optional_base64_bytes {
    use base64::Engine;
    use serde::{Deserialize, Deserializer, Serializer};

    pub fn serialize<S: Serializer>(value: &Option<Vec<u8>>, serializer: S) -> Result<S::Ok, S::Error> {
        match value {
            Some(bytes) => serializer.serialize_some(&super::BASE64_STANDARD.encode(bytes)),
            None => serializer.serialize_none(),
        }
    }

    pub fn deserialize<'de, D: Deserializer<'de>>(deserializer: D) -> Result<Option<Vec<u8>>, D::Error> {
        let value = Option::<String>::deserialize(deserializer)?;
        value.map(|encoded| super::BASE64_STANDARD.decode(encoded).map_err(serde::de::Error::custom)).transpose()
    }
}

#[cfg(test)]
mod tests {
    use std::collections::BTreeMap;

    use crate::app_state::{ControlSettings, SavedControlState, WeaponSettings};
    use crate::device_state::{DeviceArchive, VaultArchive, VaultFile};
    use crate::presets::MacroPreset;

    fn state() -> SavedControlState {
        SavedControlState {
            selected_weapon: Some("AK47".to_string()),
            control: ControlSettings::default(),
            weapons: BTreeMap::from([("AK47".to_string(), WeaponSettings::default())]),
            profile_order: vec!["AK47".to_string()],
            profile_names: BTreeMap::new(),
        }
    }

    #[test]
    fn archive_round_trip_preserves_state_and_opaque_vault_files_without_lua() {
        let bytes = DeviceArchive::from_parts(
            state(),
            VaultArchive {
                index_pvault: Some(vec![9, 8, 7]),
                pack_files: vec![VaultFile::new("packs/rust/ak47.pmacro", vec![1, 2, 3])],
            },
            BTreeMap::from([("Aggressive".to_string(), MacroPreset { name: "Aggressive".to_string(), ..Default::default() })]),
        ).expect("archive serializes");

        let restored = DeviceArchive::decode(&bytes).expect("archive validates");
        assert_eq!(restored.control_state.selected_weapon.as_deref(), Some("AK47"));
        assert_eq!(restored.macro_vault.index_pvault, Some(vec![9, 8, 7]));
        assert!(!String::from_utf8_lossy(&bytes).contains("sara_script"));
    }

    #[test]
    fn legacy_archive_ignores_sara_script_without_restoring_a_file() {
        let bytes = br#"{"format_version":1,"created_at_utc":"2026-08-02T00:00:00Z","control_state":{"sara_script_path":"C:/profiles/main.lua"},"sara_script":{"file_name":"profile.lua","contents":"cXdubj"},"macro_vault":{"index_pvault":null,"pack_files":[]}}"#;
        let archive = DeviceArchive::decode(bytes).expect("legacy archive remains readable");
        assert!(archive.control_state.selected_weapon.is_none());
        let encoded = serde_json::to_vec(&archive).expect("archive re-encodes");
        assert!(!String::from_utf8_lossy(&encoded).contains("sara_script"));
    }

    #[test]
    fn archive_rejects_vault_path_traversal_before_restore() {
        let result = DeviceArchive::from_parts(
            state(),
            VaultArchive { index_pvault: None, pack_files: vec![VaultFile::new("../outside.pmacro", vec![1])] },
            BTreeMap::new(),
        );
        assert!(result.is_err());
    }

    #[test]
    fn archive_rejects_unknown_schema_version() {
        let bytes = br#"{"format_version":999,"created_at_utc":"2026-08-02T00:00:00Z","control_state":{},"sara_script":null,"macro_vault":{"index_pvault":null,"pack_files":[]}}"#;
        assert!(DeviceArchive::decode(bytes).is_err());
    }

    #[test]
    fn archive_identity_ignores_creation_timestamp_but_tracks_state() {
        let bytes = DeviceArchive::from_parts(state(), VaultArchive::default(), BTreeMap::new()).expect("archive");
        let mut first = DeviceArchive::decode(&bytes).expect("decode");
        let mut second = first.clone();
        first.created_at_utc = "2026-08-07T00:00:00Z".to_string();
        second.created_at_utc = "2026-08-07T01:00:00Z".to_string();

        let first_bytes = serde_json::to_vec(&first).expect("first archive");
        let second_bytes = serde_json::to_vec(&second).expect("second archive");
        assert_eq!(super::archive_identity(&first_bytes), super::archive_identity(&second_bytes));

        second.control_state.control.sensitivity += 0.1;
        let changed_bytes = serde_json::to_vec(&second).expect("changed archive");
        assert_ne!(super::archive_identity(&first_bytes), super::archive_identity(&changed_bytes));
    }

    #[test]
    fn archive_identity_rejects_malformed_bytes() {
        assert!(super::archive_identity(b"not-json").is_err());
    }

    #[test]
    fn smg_profile_selection_and_per_profile_settings_survive_restore() {
        let mut smg = state();
        smg.selected_weapon = Some("Custom SMG".to_string());
        smg.profile_order = vec!["AK47".to_string(), "Custom SMG".to_string()];
        smg.weapons.insert("Custom SMG".to_string(), WeaponSettings {
            hipfire_multiplier: 0.85,
            gas: true,
            ..Default::default()
        });
        let bytes = DeviceArchive::from_parts(smg, VaultArchive::default(), BTreeMap::new()).expect("archive");
        let restored = DeviceArchive::decode(&bytes).expect("decode");
        assert_eq!(restored.control_state.selected_weapon.as_deref(), Some("Custom SMG"));
        assert_eq!(restored.control_state.weapons["Custom SMG"].hipfire_multiplier, 0.85);
        assert!(restored.control_state.weapons["Custom SMG"].gas);
    }
}
