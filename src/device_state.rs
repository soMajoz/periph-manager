use std::collections::BTreeMap;
use std::fs;
use std::path::{Component, Path, PathBuf};

use base64::engine::general_purpose::STANDARD as BASE64_STANDARD;
use chrono::Utc;
use serde::{Deserialize, Serialize};

use crate::app_state::SavedControlState;
use crate::macro_vault::MacroVault;
use crate::presets::{MacroPreset, PresetStore};

pub const DEVICE_ARCHIVE_VERSION: u32 = 1;

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ArchiveFile {
    pub file_name: String,
    #[serde(with = "base64_bytes")]
    pub contents: Vec<u8>,
}

impl ArchiveFile {
    pub fn new(file_name: impl Into<String>, contents: Vec<u8>) -> Self {
        Self { file_name: file_name.into(), contents }
    }
}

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
    pub sara_script: Option<ArchiveFile>,
    pub macro_vault: VaultArchive,
    #[serde(default)]
    pub presets: BTreeMap<String, MacroPreset>,
}

#[derive(Clone, Debug)]
pub struct RestoredState {
    pub control_state: SavedControlState,
    pub sara_path: Option<PathBuf>,
    pub presets: BTreeMap<String, MacroPreset>,
}

impl DeviceArchive {
    pub fn from_session(control_state: &SavedControlState) -> Result<Vec<u8>, String> {
        let sara_script = control_state.sara_script_path.as_deref().map(|path| {
            let path = Path::new(path);
            let file_name = safe_file_name(path.file_name().and_then(|name| name.to_str()).unwrap_or("profile.lua"));
            fs::read(path).map(|contents| ArchiveFile::new(file_name, contents)).map_err(|error| format!("Cannot read SARA script {}: {error}", path.display()))
        }).transpose()?;
        Self::from_parts(control_state.clone(), sara_script, MacroVault::export_archive()?, PresetStore::snapshot())
    }

    pub fn from_parts(
        mut control_state: SavedControlState,
        sara_script: Option<ArchiveFile>,
        macro_vault: VaultArchive,
        presets: BTreeMap<String, MacroPreset>,
    ) -> Result<Vec<u8>, String> {
        macro_vault.validate()?;
        control_state.sara_script_path = None;
        serde_json::to_vec(&Self {
            format_version: DEVICE_ARCHIVE_VERSION,
            created_at_utc: Utc::now().to_rfc3339(),
            control_state,
            sara_script,
            macro_vault,
            presets,
        }).map_err(|error| format!("Cannot serialize device archive: {error}"))
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, String> {
        let mut archive: Self = serde_json::from_slice(bytes).map_err(|error| format!("Invalid device archive: {error}"))?;
        if archive.format_version != DEVICE_ARCHIVE_VERSION {
            return Err(format!("Unsupported device archive format {}.", archive.format_version));
        }
        archive.macro_vault.validate()?;
        if let Some(script) = &mut archive.sara_script {
            script.file_name = safe_file_name(&script.file_name);
        }
        archive.control_state.sara_script_path = None;
        archive.control_state.sanitize();
        Ok(archive)
    }

    pub fn restore_to_runtime(bytes: &[u8]) -> Result<RestoredState, String> {
        let archive = Self::decode(bytes)?;
        MacroVault::replace_archive(&archive.macro_vault)?;
        let sara_path = archive.sara_script.as_ref().map(write_restored_sara).transpose()?;
        let mut control_state = archive.control_state;
        control_state.sara_script_path = sara_path.as_ref().map(|path| path.display().to_string());
        PresetStore::replace(archive.presets.clone());
        Ok(RestoredState { control_state, sara_path, presets: archive.presets })
    }
}

pub fn crc32(bytes: &[u8]) -> u32 {
    crc32fast::hash(bytes)
}

fn write_restored_sara(script: &ArchiveFile) -> Result<PathBuf, String> {
    let directory = SavedControlState::runtime_root().join("ImportedSara");
    fs::create_dir_all(&directory).map_err(|error| format!("Cannot create imported SARA directory: {error}"))?;
    let target = directory.join(&script.file_name);
    let temporary = directory.join(format!("{}.tmp", script.file_name));
    fs::write(&temporary, &script.contents).map_err(|error| format!("Cannot write restored SARA script: {error}"))?;
    if target.exists() { fs::remove_file(&target).map_err(|error| format!("Cannot replace restored SARA script: {error}"))?; }
    fs::rename(&temporary, &target).map_err(|error| format!("Cannot activate restored SARA script: {error}"))?;
    Ok(target)
}

fn safe_file_name(name: &str) -> String {
    let name: String = name.chars().map(|character| if character.is_ascii_alphanumeric() || matches!(character, '.' | '-' | '_') { character } else { '_' }).collect();
    if name.is_empty() || name == "." || name == ".." { "profile.lua".to_string() } else { name }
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
    use crate::device_state::{ArchiveFile, DeviceArchive, VaultArchive, VaultFile};
    use crate::presets::MacroPreset;

    fn state() -> SavedControlState {
        SavedControlState {
            sara_script_path: Some("C:/machine-specific/profile.lua".to_string()),
            selected_weapon: Some("AK47".to_string()),
            control: ControlSettings::default(),
            weapons: BTreeMap::from([("AK47".to_string(), WeaponSettings::default())]),
            profile_order: vec!["AK47".to_string()],
            profile_names: BTreeMap::new(),
        }
    }

    #[test]
    fn archive_round_trip_preserves_state_sara_and_opaque_vault_files() {
        let bytes = DeviceArchive::from_parts(
            state(),
            Some(ArchiveFile::new("profile.lua", b"qwnvnw473={}".to_vec())),
            VaultArchive {
                index_pvault: Some(vec![9, 8, 7]),
                pack_files: vec![VaultFile::new("packs/rust/ak47.pmacro", vec![1, 2, 3])],
            },
            BTreeMap::from([("Aggressive".to_string(), MacroPreset { name: "Aggressive".to_string(), ..Default::default() })]),
        )
        .expect("archive serializes");

        let restored = DeviceArchive::decode(&bytes).expect("archive validates");

        assert_eq!(restored.control_state.selected_weapon.as_deref(), Some("AK47"));
        assert_eq!(restored.control_state.sara_script_path, None);
        assert_eq!(restored.sara_script.expect("script is preserved").contents, b"qwnvnw473={}");
        assert_eq!(restored.macro_vault.index_pvault, Some(vec![9, 8, 7]));
        assert_eq!(restored.macro_vault.pack_files[0].contents, vec![1, 2, 3]);
        assert_eq!(restored.presets["Aggressive"].name, "Aggressive");
    }

    #[test]
    fn archive_rejects_vault_path_traversal_before_restore() {
        let result = DeviceArchive::from_parts(
            state(),
            None,
            VaultArchive {
                index_pvault: None,
                pack_files: vec![VaultFile::new("../outside.pmacro", vec![1])],
            },
            BTreeMap::new(),
        );

        assert!(result.is_err());
    }

    #[test]
    fn archive_rejects_unknown_schema_version() {
        let bytes = br#"{"format_version":999,"created_at_utc":"2026-08-02T00:00:00Z","control_state":{},"sara_script":null,"macro_vault":{"index_pvault":null,"pack_files":[]}}"#;

        assert!(DeviceArchive::decode(bytes).is_err());
    }
}
