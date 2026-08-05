use std::fs;
use std::path::PathBuf;

pub fn initialize() -> Result<PathBuf, String> {
    // Runtime state is held by the process and by the controller archive.
    // Keep this compatibility entry point, but never create a filesystem
    // session directory.
    Ok(PathBuf::from("<memory>"))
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
    PathBuf::from("<memory>")
}

pub fn cleanup() {}
