//! In-memory method-pack storage.
//!
//! The controller archive is the only durable source of state.  This module
//! deliberately keeps imported packs in RAM for the current process and only
//! serializes them when a device archive is being built.  Nothing is written
//! to `%LOCALAPPDATA%`, `%TEMP%`, or a session directory.

use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};

use aes_gcm::aead::{Aead, KeyInit};
use aes_gcm::{Aes256Gcm, Nonce};
use pbkdf2::pbkdf2_hmac;
use rand::RngCore;
use serde::{Deserialize, Serialize};
use sha2::Sha256;

use crate::device_state::{VaultArchive, VaultFile};

const VAULT_PASSWORD: &str = "PeriphVault_session_key_2025";

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MacroStep {
    pub dx: i32,
    pub dy: i32,
    #[serde(default = "default_delay")]
    pub delay_ms: u64,
}

fn default_delay() -> u64 { 15 }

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

type PackStore = BTreeMap<String, BTreeMap<String, Vec<u8>>>;
static PACKS: OnceLock<Mutex<PackStore>> = OnceLock::new();

fn packs() -> &'static Mutex<PackStore> {
    PACKS.get_or_init(|| Mutex::new(BTreeMap::new()))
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
            Ok(items) => items,
            Err(error) => return VaultResult { pack_name, errors: vec![error], ..Default::default() },
        };
        if parsed.is_empty() {
            return VaultResult { pack_name, errors: vec!["No method movements were found in the selected file.".to_string()], ..Default::default() };
        }

        let mut store = packs().lock().expect("method pack store poisoned");
        let pack = store.entry(pack_name.clone()).or_default();
        let mut imported = Vec::new();
        let mut errors = Vec::new();
        for definition in parsed {
            let encoded = serde_json::to_vec(&definition)
                .map_err(|error| error.to_string())
                .and_then(|data| encrypt(&data));
            match encoded {
                Ok(data) => {
                    pack.insert(definition.name.clone(), data);
                    imported.push(definition.name);
                }
                Err(error) => errors.push(format!("{}: {error}", definition.name)),
            }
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
            result.errors.push("No supported .json or .amc files found.".to_string());
        }
        result
    }

    pub fn list_packs() -> Vec<String> {
        packs().lock().expect("method pack store poisoned").keys().cloned().collect()
    }

    pub fn list_macros(pack_name: &str) -> Vec<String> {
        packs().lock().expect("method pack store poisoned")
            .get(pack_name).map(|pack| pack.keys().cloned().collect()).unwrap_or_default()
    }

    #[allow(dead_code)]
    pub fn load_macro(pack_name: &str, macro_name: &str) -> Option<MacroDefinition> {
        let data = packs().lock().ok()?.get(pack_name)?.get(macro_name)?.clone();
        let plain = decrypt(&data).ok()?;
        serde_json::from_slice(&plain).ok()
    }

    /// Removes a pack from RAM. Returned paths are archive-relative labels,
    /// retained only for the existing CLI/UI count message; no file is deleted.
    pub fn delete_pack(pack_name: &str) -> Result<Vec<PathBuf>, String> {
        let removed = packs().lock().expect("method pack store poisoned").remove(pack_name)
            .ok_or_else(|| format!("Pack '{pack_name}' was not found."))?;
        Ok(removed.keys().map(|name| PathBuf::from(format!("packs/{}/{}.pmethod", safe_file_name(pack_name), safe_file_name(name)))).collect())
    }

    pub fn export_archive() -> Result<VaultArchive, String> {
        let store = packs().lock().expect("method pack store poisoned");
        let mut index = VaultIndex::default();
        let mut pack_files = Vec::new();
        for (pack_name, entries) in store.iter() {
            let pack_index = index.packs.entry(pack_name.clone()).or_default();
            for (method_name, contents) in entries {
                let path = format!("packs/{}/{}.pmethod", safe_file_name(pack_name), safe_file_name(method_name));
                pack_index.insert(method_name.clone(), path.clone());
                pack_files.push(VaultFile::new(path, contents.clone()));
            }
        }
        let index_bytes = serde_json::to_vec(&index).map_err(|error| error.to_string()).and_then(|data| encrypt(&data))?;
        let archive = VaultArchive { index_pvault: Some(index_bytes), pack_files };
        archive.validate()?;
        Ok(archive)
    }

    pub fn replace_archive(archive: &VaultArchive) -> Result<(), String> {
        archive.validate()?;
        let index = match &archive.index_pvault {
            Some(bytes) => match decrypt(bytes) {
                Ok(plain) => serde_json::from_slice::<VaultIndex>(&plain).unwrap_or_default(),
                Err(_) => VaultIndex::default(),
            },
            None => VaultIndex::default(),
        };
        let by_path: BTreeMap<&str, &VaultFile> = archive.pack_files.iter().map(|file| (file.path.as_str(), file)).collect();
        let had_index_entries = !index.packs.is_empty();
        let mut restored = PackStore::new();
        for (pack_name, entries) in index.packs {
            let pack = restored.entry(pack_name).or_default();
            for (method_name, path) in entries {
                let Some(file) = by_path.get(path.as_str()) else { continue; };
                // Validate the encrypted payload before accepting it into RAM.
                if decrypt(&file.contents).is_ok() {
                    pack.insert(method_name, file.contents.clone());
                }
            }
        }
        // Archives created by older builds may not contain an index. Preserve
        // their opaque entries under their archive names instead of writing them.
        if !had_index_entries {
            for file in &archive.pack_files {
                if let Some((pack, name)) = file.path.strip_prefix("packs/").and_then(|value| value.split_once('/')) {
                    restored.entry(pack.to_string()).or_default().insert(name.trim_end_matches(".pmacro").trim_end_matches(".pmethod").to_string(), file.contents.clone());
                }
            }
        }
        *packs().lock().expect("method pack store poisoned") = restored;
        Ok(())
    }
}

fn encrypt(data: &[u8]) -> Result<Vec<u8>, String> {
    let mut salt = [0_u8; 16];
    let mut nonce = [0_u8; 12];
    rand::thread_rng().fill_bytes(&mut salt);
    rand::thread_rng().fill_bytes(&mut nonce);
    let mut key = [0_u8; 32];
    pbkdf2_hmac::<Sha256>(VAULT_PASSWORD.as_bytes(), &salt, 100_000, &mut key);
    let cipher = Aes256Gcm::new_from_slice(&key).map_err(|error| error.to_string())?;
    let ciphertext = cipher.encrypt(Nonce::from_slice(&nonce), data).map_err(|error| error.to_string())?;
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
    let cipher = Aes256Gcm::new_from_slice(&key).map_err(|error| error.to_string())?;
    cipher.decrypt(Nonce::from_slice(&data[17..29]), &data[29..]).map_err(|_| "Cannot decrypt vault data.".to_string())
}

fn supported_extension(path: &Path) -> bool {
    matches!(path.extension().and_then(|ext| ext.to_str()).map(|ext| ext.to_ascii_lowercase()).as_deref(), Some("json" | "amc"))
}

fn safe_file_name(name: &str) -> String {
    let value: String = name.chars().map(|ch| if ch.is_ascii_alphanumeric() || ch == '-' || ch == '_' { ch } else { '_' }).collect();
    if value.is_empty() { "item".to_string() } else { value }
}

fn parse_pack(path: &Path) -> Result<Vec<MacroDefinition>, String> {
    let extension = path.extension().and_then(|ext| ext.to_str()).unwrap_or_default().to_ascii_lowercase();
    let raw = fs::read_to_string(path).map_err(|err| format!("Cannot read {}: {err}", path.display()))?;
    match extension.as_str() {
        "json" => parse_json(&raw, path.file_stem().and_then(|name| name.to_str()).unwrap_or("Method")),
        "amc" => Ok(parse_amc(&raw, path.file_stem().and_then(|name| name.to_str()).unwrap_or("Method"))),
        _ => Err("Supported method formats: .json, .amc.".to_string()),
    }
}

fn parse_json(raw: &str, fallback_name: &str) -> Result<Vec<MacroDefinition>, String> {
    let data: serde_json::Value = serde_json::from_str(raw).map_err(|error| format!("Invalid method JSON: {error}"))?;
    let entries = data.get("macros").and_then(|value| value.as_object()).cloned().unwrap_or_else(|| {
        let mut one = serde_json::Map::new(); one.insert(fallback_name.to_string(), data); one
    });
    let mut methods = Vec::new();
    for (name, entry) in entries {
        let delay_ms = entry.get("delay_ms").or_else(|| entry.get("delay")).and_then(|value| value.as_u64()).unwrap_or(15);
        let steps: Vec<MacroStep> = entry.get("steps").or_else(|| entry.get("pattern")).and_then(|value| value.as_array()).map(|steps| {
            steps.iter().filter_map(|step| {
                let values = step.as_array()?;
                Some(MacroStep { dx: values.first()?.as_i64()? as i32, dy: values.get(1)?.as_i64()? as i32, delay_ms })
            }).collect()
        }).unwrap_or_default();
        if !steps.is_empty() { methods.push(MacroDefinition { name, steps, delay_ms }); }
    }
    Ok(methods)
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

#[cfg(test)]
mod tests {
    use super::MacroVault;
    use base64::engine::general_purpose::STANDARD;
    use base64::Engine;
    use serde_json::Value;
    use std::fs;

    #[test]
    fn method_packs_round_trip_without_creating_a_vault_directory() {
        let path = std::env::temp_dir().join(format!("periph-method-test-{}.json", std::process::id()));
        fs::write(&path, r#"{"macros":{"test":{"steps":[[1,2]],"delay_ms":5}}}"#).expect("fixture");
        let result = MacroVault::import_file(&path);
        let _ = fs::remove_file(&path);
        assert!(result.success);
        let archive = MacroVault::export_archive().expect("archive");
        assert!(!archive.pack_files.is_empty());
        assert!(MacroVault::list_packs().iter().any(|name| name == &format!("periph-method-test-{}", std::process::id())));
    }

    #[test]
    fn android_and_desktop_share_the_same_vault_crypto_format() {
        let fixture: Value = serde_json::from_str(include_str!(
            "../android/app/src/test/resources/vault_crypto_vector.json"
        )).expect("shared vault fixture");
        let plain = STANDARD.decode(fixture["plain_b64"].as_str().unwrap()).unwrap();
        let encrypted = STANDARD.decode(fixture["encrypted_b64"].as_str().unwrap()).unwrap();
        assert_eq!(super::decrypt(&encrypted).expect("desktop decrypts Android vector"), plain);
    }
}
