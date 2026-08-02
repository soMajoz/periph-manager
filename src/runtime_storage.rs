use std::fs;
use std::path::PathBuf;
use std::sync::OnceLock;

static SESSION_ROOT: OnceLock<PathBuf> = OnceLock::new();

pub fn initialize() -> Result<PathBuf, String> {
    if let Some(root) = SESSION_ROOT.get() {
        return Ok(root.clone());
    }
    let root = std::env::temp_dir().join(format!("PeripheralManager-{}", std::process::id()));
    if root.exists() {
        fs::remove_dir_all(&root).map_err(|error| format!("Cannot clear prior temporary session: {error}"))?;
    }
    fs::create_dir_all(&root).map_err(|error| format!("Cannot create temporary session: {error}"))?;
    let _ = SESSION_ROOT.set(root.clone());
    Ok(root)
}

pub fn clear_legacy_local_state() -> Result<(), String> {
    let Some(local_app_data) = std::env::var_os("LOCALAPPDATA") else {
        return Ok(());
    };
    let legacy_root = PathBuf::from(local_app_data).join("PeripheralManager");
    if legacy_root.exists() {
        fs::remove_dir_all(&legacy_root)
            .map_err(|error| format!("Cannot remove legacy local state {}: {error}", legacy_root.display()))?;
    }
    Ok(())
}

pub fn root() -> PathBuf {
    initialize().unwrap_or_else(|_| std::env::temp_dir().join("PeripheralManager-runtime"))
}

pub fn cleanup() {
    if let Some(root) = SESSION_ROOT.get() {
        let _ = fs::remove_dir_all(root);
    }
}
