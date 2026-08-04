use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};

use aes_gcm::aead::{Aead, KeyInit};
use aes_gcm::{Aes256Gcm, Nonce};
use pbkdf2::pbkdf2_hmac;
use rand::RngCore;
use regex::Regex;
use serde::{Deserialize, Serialize};
use sha2::Sha256;

use crate::device_state::{VaultArchive, VaultFile};

const VAULT_PASSWORD: &str = "S4kur4B0t_V4ult_K3y_2025";

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct MacroStep {
    pub dx: i32,
    pub dy: i32,
    #[serde(default = "default_delay")]
    pub delay_ms: u64,
}

fn default_delay() -> u64 {
    15
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct MacroDefinition {
    pub name: String,
    pub steps: Vec<MacroStep>,
    pub delay_ms: u64,
}

#[derive(Clone, Debug, Serialize, Deserialize, Default)]
struct VaultIndex {
    packs: BTreeMap<String, BTreeMap<String, String>>,
}

#[derive(Clone, Debug, Default)]
pub struct VaultResult {
    pub success: bool,
    pub pack_name: String,
    pub macros: Vec<String>,
    pub errors: Vec<String>,
}

pub struct MacroVault;

impl MacroVault {
    pub fn import_file(path: impl AsRef<Path>) -> VaultResult {
        let path = path.as_ref();
        let pack_name = path.file_stem().and_then(|name| name.to_str()).unwrap_or_default().to_string();
        let parsed = match parse_pack(path) {
            Ok(macros) => macros,
            Err(error) => return VaultResult { pack_name, errors: vec![error], ..Default::default() },
        };
        if parsed.is_empty() {
            return VaultResult { pack_name, errors: vec!["No macro movements were found in the selected file.".to_string()], ..Default::default() };
        }

        let mut index = match Self::load_index() {
            Ok(index) => index,
            Err(error) => return VaultResult { pack_name, errors: vec![error], ..Default::default() },
        };
        let root = Self::root().join("packs").join(&pack_name);
        if let Err(error) = fs::create_dir_all(&root) {
            return VaultResult { pack_name, errors: vec![format!("Cannot create pack directory: {error}")], ..Default::default() };
        }

        let pack = index.packs.entry(pack_name.clone()).or_default();
        let mut imported = Vec::new();
        let mut errors = Vec::new();
        for definition in parsed {
            let file_name = format!("{}.pmacro", safe_file_name(&definition.name));
            let target = root.join(&file_name);
            match serde_json::to_vec(&definition)
                .map_err(|err| err.to_string())
                .and_then(|data| encrypt(&data).map_err(|err| err.to_string()))
                .and_then(|data| fs::write(&target, data).map_err(|err| err.to_string()))
            {
                Ok(()) => {
                    pack.insert(definition.name.clone(), format!("packs/{pack_name}/{file_name}"));
                    imported.push(definition.name);
                }
                Err(error) => errors.push(format!("{}: {error}", definition.name)),
            }
        }
        if let Err(error) = Self::save_index(&index) {
            errors.push(error);
        }
        VaultResult { success: !imported.is_empty(), pack_name, macros: imported, errors }
    }

    pub fn import_directory(path: impl AsRef<Path>) -> VaultResult {
        let path = path.as_ref();
        let Ok(entries) = fs::read_dir(path) else {
            return VaultResult { errors: vec![format!("Directory not found: {}", path.display())], ..Default::default() };
        };
        let mut result = VaultResult::default();
        for entry in entries.flatten() {
            let file = entry.path();
            if file.is_file() && supported_extension(&file) {
                let imported = Self::import_file(&file);
                if result.pack_name.is_empty() { result.pack_name = imported.pack_name.clone(); }
                result.macros.extend(imported.macros);
                result.errors.extend(imported.errors);
            }
        }
        result.success = !result.macros.is_empty();
        if !result.success && result.errors.is_empty() {
            result.errors.push("No supported .lua, .json or .amc files found.".to_string());
        }
        result
    }

    pub fn list_packs() -> Vec<String> {
        Self::load_index().map(|index| index.packs.into_keys().collect()).unwrap_or_default()
    }

    pub fn list_macros(pack_name: &str) -> Vec<String> {
        Self::load_index()
            .ok()
            .and_then(|index| index.packs.get(pack_name).cloned())
            .map(|pack| pack.into_keys().collect())
            .unwrap_or_default()
    }

    #[allow(dead_code)]
    pub fn load_macro(pack_name: &str, macro_name: &str) -> Option<MacroDefinition> {
        let index = Self::load_index().ok()?;
        let relative_path = index.packs.get(pack_name)?.get(macro_name)?;
        let data = fs::read(Self::root().join(relative_path)).ok()?;
        let plain = decrypt(&data).ok()?;
        serde_json::from_slice(&plain).ok()
    }

    pub fn delete_pack(pack_name: &str) -> Result<Vec<PathBuf>, String> {
        let mut index = Self::load_index()?;
        let Some(files) = index.packs.remove(pack_name) else {
            return Err(format!("Pack '{pack_name}' was not found."));
        };
        let mut removed = Vec::new();
        for path in files.into_values() {
            let target = Self::root().join(path);
            if target.exists() {
                fs::remove_file(&target).map_err(|err| format!("Cannot remove {}: {err}", target.display()))?;
                removed.push(target);
            }
        }
        let pack_dir = Self::root().join("packs").join(safe_file_name(pack_name));
        if pack_dir.exists() {
            let _ = fs::remove_dir(&pack_dir);
        }
        Self::save_index(&index)?;
        Ok(removed)
    }

    pub fn export_archive() -> Result<VaultArchive, String> {
        let root = Self::root();
        let index_pvault = {
            let path = root.join("index.pvault");
            path.exists().then(|| fs::read(&path).map_err(|error| format!("Cannot read {}: {error}", path.display()))).transpose()?
        };
        let mut pack_files = Vec::new();
        Self::collect_pack_files(&root, &root.join("packs"), &mut pack_files)?;
        let archive = VaultArchive { index_pvault, pack_files };
        archive.validate()?;
        Ok(archive)
    }

    pub fn replace_archive(archive: &VaultArchive) -> Result<(), String> {
        archive.validate()?;
        let root = Self::root();
        let parent = root.parent().ok_or_else(|| "Macro Vault has no parent directory.".to_string())?;
        fs::create_dir_all(parent).map_err(|error| format!("Cannot create {}: {error}", parent.display()))?;
        let temporary = parent.join("MacroVault.restore-tmp");
        let backup = parent.join("MacroVault.restore-backup");
        if temporary.exists() { fs::remove_dir_all(&temporary).map_err(|error| format!("Cannot clear temporary Macro Vault: {error}"))?; }
        if backup.exists() { fs::remove_dir_all(&backup).map_err(|error| format!("Cannot clear Macro Vault backup: {error}"))?; }
        fs::create_dir_all(&temporary).map_err(|error| format!("Cannot create temporary Macro Vault: {error}"))?;
        if let Some(index) = &archive.index_pvault {
            fs::write(temporary.join("index.pvault"), index).map_err(|error| format!("Cannot write vault index: {error}"))?;
        }
        for entry in &archive.pack_files {
            let target = temporary.join(entry.relative_path());
            let target_parent = target.parent().ok_or_else(|| "Invalid vault archive path.".to_string())?;
            fs::create_dir_all(target_parent).map_err(|error| format!("Cannot create vault pack directory: {error}"))?;
            fs::write(&target, &entry.contents).map_err(|error| format!("Cannot write {}: {error}", target.display()))?;
        }
        if root.exists() { fs::rename(&root, &backup).map_err(|error| format!("Cannot prepare Macro Vault restore: {error}"))?; }
        if let Err(error) = fs::rename(&temporary, &root) {
            if backup.exists() { let _ = fs::rename(&backup, &root); }
            return Err(format!("Cannot activate restored Macro Vault: {error}"));
        }
        if backup.exists() { let _ = fs::remove_dir_all(&backup); }
        Ok(())
    }

    fn collect_pack_files(root: &Path, directory: &Path, output: &mut Vec<VaultFile>) -> Result<(), String> {
        if !directory.exists() { return Ok(()); }
        for entry in fs::read_dir(directory).map_err(|error| format!("Cannot read {}: {error}", directory.display()))? {
            let path = entry.map_err(|error| error.to_string())?.path();
            if path.is_dir() {
                Self::collect_pack_files(root, &path, output)?;
            } else if path.is_file() {
                let relative = path.strip_prefix(root).map_err(|error| error.to_string())?;
                let relative = relative.to_string_lossy().replace('\\', "/");
                output.push(VaultFile::new(relative, fs::read(&path).map_err(|error| format!("Cannot read {}: {error}", path.display()))?));
            }
        }
        Ok(())
    }

    fn root() -> PathBuf {
        crate::runtime_storage::root().join("MacroVault")
    }

    fn index_path() -> PathBuf {
        Self::root().join("index.pvault")
    }

    fn load_index() -> Result<VaultIndex, String> {
        let path = Self::index_path();
        if !path.exists() { return Ok(VaultIndex::default()); }
        let encrypted = fs::read(&path).map_err(|err| format!("Cannot read vault index: {err}"))?;
        let plain = decrypt(&encrypted)?;
        serde_json::from_slice(&plain).map_err(|err| format!("Invalid vault index: {err}"))
    }

    fn save_index(index: &VaultIndex) -> Result<(), String> {
        fs::create_dir_all(Self::root()).map_err(|err| format!("Cannot create vault directory: {err}"))?;
        let data = serde_json::to_vec(index).map_err(|err| err.to_string())?;
        let encrypted = encrypt(&data)?;
        fs::write(Self::index_path(), encrypted).map_err(|err| format!("Cannot save vault index: {err}"))
    }
}

fn encrypt(data: &[u8]) -> Result<Vec<u8>, String> {
    let mut salt = [0_u8; 16];
    let mut nonce = [0_u8; 12];
    rand::thread_rng().fill_bytes(&mut salt);
    rand::thread_rng().fill_bytes(&mut nonce);
    let mut key = [0_u8; 32];
    pbkdf2_hmac::<Sha256>(VAULT_PASSWORD.as_bytes(), &salt, 100_000, &mut key);
    let cipher = Aes256Gcm::new_from_slice(&key).map_err(|err| err.to_string())?;
    let ciphertext = cipher.encrypt(Nonce::from_slice(&nonce), data).map_err(|err| err.to_string())?;
    let mut output = vec![1];
    output.extend_from_slice(&salt);
    output.extend_from_slice(&nonce);
    output.extend_from_slice(&ciphertext);
    Ok(output)
}

fn decrypt(data: &[u8]) -> Result<Vec<u8>, String> {
    if data.len() < 30 || data[0] != 1 { return Err("Unsupported vault data format.".to_string()); }
    let mut key = [0_u8; 32];
    pbkdf2_hmac::<Sha256>(VAULT_PASSWORD.as_bytes(), &data[1..17], 100_000, &mut key);
    let cipher = Aes256Gcm::new_from_slice(&key).map_err(|err| err.to_string())?;
    cipher.decrypt(Nonce::from_slice(&data[17..29]), &data[29..]).map_err(|_| "Cannot decrypt vault data.".to_string())
}

fn supported_extension(path: &Path) -> bool {
    matches!(path.extension().and_then(|ext| ext.to_str()).map(|ext| ext.to_ascii_lowercase()).as_deref(), Some("lua" | "json" | "amc"))
}

fn safe_file_name(name: &str) -> String {
    let value: String = name.chars().map(|ch| if ch.is_ascii_alphanumeric() || ch == '-' || ch == '_' { ch } else { '_' }).collect();
    if value.is_empty() { "macro".to_string() } else { value }
}

fn parse_pack(path: &Path) -> Result<Vec<MacroDefinition>, String> {
    let extension = path.extension().and_then(|ext| ext.to_str()).unwrap_or_default().to_ascii_lowercase();
    let raw = fs::read_to_string(path).map_err(|err| format!("Cannot read {}: {err}", path.display()))?;
    match extension.as_str() {
        "lua" => Ok(parse_lua(&raw, path.file_stem().and_then(|name| name.to_str()).unwrap_or("Macro"))),
        "json" => parse_json(&raw, path.file_stem().and_then(|name| name.to_str()).unwrap_or("Macro")),
        "amc" => Ok(parse_amc(&raw, path.file_stem().and_then(|name| name.to_str()).unwrap_or("Macro"))),
        _ => Err("Supported macro formats: .lua, .json, .amc.".to_string()),
    }
}

fn parse_lua(raw: &str, fallback_name: &str) -> Vec<MacroDefinition> {
    let function = Regex::new(r"(?is)function\s+([\w_]+)\s*\(\s*\)(.*?)\bend\b").expect("valid regex");
    let mut macros: Vec<_> = function.captures_iter(raw).filter_map(|capture| extract_definition(&capture[1], &capture[2])).collect();
    if macros.is_empty() {
        let section = Regex::new(r"(?m)^--\s*\[([^\]]+)\]").expect("valid regex");
        let matches: Vec<_> = section.captures_iter(raw).collect();
        for (index, section_match) in matches.iter().enumerate() {
            let start = section_match.get(0).map(|item| item.end()).unwrap_or(0);
            let end = matches.get(index + 1).and_then(|item| item.get(0)).map(|item| item.start()).unwrap_or(raw.len());
            if let Some(definition) = extract_definition(&section_match[1], &raw[start..end]) { macros.push(definition); }
        }
    }
    if macros.is_empty() {
        if let Some(definition) = extract_definition(fallback_name, raw) { macros.push(definition); }
    }
    macros
}

fn extract_definition(name: &str, raw: &str) -> Option<MacroDefinition> {
    let movement = Regex::new(r"(?i)MoveMouseRelative\s*\(\s*(-?\d+)\s*,\s*(-?\d+)\s*\)").expect("valid regex");
    let delay = Regex::new(r"(?i)Sleep\s*\(\s*(\d+)\s*\)").expect("valid regex");
    let delay_ms = delay.captures(raw).and_then(|capture| capture[1].parse().ok()).unwrap_or(15);
    let steps: Vec<_> = movement.captures_iter(raw).filter_map(|capture| Some(MacroStep { dx: capture[1].parse().ok()?, dy: capture[2].parse().ok()?, delay_ms })).collect();
    (!steps.is_empty()).then(|| MacroDefinition { name: name.trim().to_string(), steps, delay_ms })
}

fn parse_json(raw: &str, fallback_name: &str) -> Result<Vec<MacroDefinition>, String> {
    let data: serde_json::Value = serde_json::from_str(raw).map_err(|err| format!("Invalid JSON macro: {err}"))?;
    let entries = data.get("macros").and_then(|value| value.as_object()).cloned().unwrap_or_else(|| {
        let mut one = serde_json::Map::new(); one.insert(fallback_name.to_string(), data); one
    });
    let mut macros = Vec::new();
    for (name, entry) in entries {
        let delay_ms = entry.get("delay_ms").or_else(|| entry.get("delay")).and_then(|value| value.as_u64()).unwrap_or(15);
        let steps: Vec<MacroStep> = entry.get("steps").or_else(|| entry.get("pattern")).and_then(|value| value.as_array()).map(|steps| {
            steps.iter().filter_map(|step| {
                let values = step.as_array()?;
                Some(MacroStep { dx: values.first()?.as_i64()? as i32, dy: values.get(1)?.as_i64()? as i32, delay_ms })
            }).collect()
        }).unwrap_or_default();
        if !steps.is_empty() { macros.push(MacroDefinition { name, steps, delay_ms }); }
    }
    Ok(macros)
}

fn parse_amc(raw: &str, fallback_name: &str) -> Vec<MacroDefinition> {
    let mut steps = Vec::new();
    let mut delay_ms = 15;
    for line in raw.lines() {
        let fields: Vec<_> = line.split_whitespace().collect();
        if fields.len() >= 3 && matches!(fields[0].to_ascii_lowercase().as_str(), "mover" | "moverelative" | "move") {
            if let (Ok(dx), Ok(dy)) = (fields[1].parse(), fields[2].parse()) { steps.push(MacroStep { dx, dy, delay_ms }); }
        } else if fields.len() >= 2 && fields[0].eq_ignore_ascii_case("delay") && steps.len() < 2 {
            delay_ms = fields[1].parse().unwrap_or(15);
        }
    }
    steps.iter_mut().for_each(|step| step.delay_ms = delay_ms);
    (!steps.is_empty()).then(|| MacroDefinition { name: fallback_name.to_string(), steps, delay_ms }).into_iter().collect()
}
