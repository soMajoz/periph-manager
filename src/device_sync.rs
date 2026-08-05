use std::sync::mpsc::{self, Receiver, TryRecvError};
use std::sync::Arc;
use std::time::{Duration, Instant};

use crate::app_state::SavedControlState;
use crate::device_state::{DeviceArchive, RestoredState};
use crate::port_bus::{ControllerRuntimeStatus, DeviceCapabilities, SharedBus};
use crate::profile_firmware::ProfileFirmware;

const DEFAULT_PROFILE_FIRMWARE: &[u8] = include_bytes!("../firmware/profile_packages/rust_universal_modules.pmfw");

const EXPORT_DEBOUNCE: Duration = Duration::from_millis(300);
const SUCCESS_DISPLAY_DURATION: Duration = Duration::from_millis(900);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SyncStage {
    Idle,
    Checking,
    Restoring,
    Preparing,
    Saving,
    Restored,
    Saved,
    Error,
}

impl SyncStage {
    pub fn blocks_dashboard(self) -> bool {
        !matches!(self, Self::Idle)
    }
}

#[derive(Clone, Debug)]
pub struct SyncProgress {
    pub stage: SyncStage,
    pub completed_bytes: usize,
    pub total_bytes: Option<usize>,
    pub message: String,
}

impl SyncProgress {
    pub fn idle() -> Self {
        Self {
            stage: SyncStage::Idle,
            completed_bytes: 0,
            total_bytes: None,
            message: "DEVICE STATE · TEMPORARY SESSION".to_string(),
        }
    }

    pub fn phase(stage: SyncStage, message: impl Into<String>) -> Self {
        Self {
            stage,
            completed_bytes: 0,
            total_bytes: None,
            message: message.into(),
        }
    }

    pub fn transfer(stage: SyncStage, completed_bytes: usize, total_bytes: usize) -> Self {
        Self {
            stage,
            completed_bytes: completed_bytes.min(total_bytes),
            total_bytes: Some(total_bytes),
            message: String::new(),
        }
    }

    pub fn fraction(&self) -> Option<f32> {
        self.total_bytes
            .map(|total_bytes| self.completed_bytes as f32 / total_bytes.max(1) as f32)
    }

    pub fn blocks_interaction(&self) -> bool {
        self.stage.blocks_dashboard()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConnectionAction {
    Restore,
    FirstUpload,
}

pub fn choose_connection_action(capabilities: DeviceCapabilities) -> ConnectionAction {
    if capabilities.active_length > 0 {
        ConnectionAction::Restore
    } else {
        ConnectionAction::FirstUpload
    }
}

fn synchronize_controller_profile_firmware(interface: &mut crate::port_bus::BusInterface) -> Result<Vec<u8>, String> {
    let bundled = controller_profile_firmware(None)?;
    match interface.load_profile_firmware()? {
        Some(bytes) if !profile_package_contains_legacy_t1_smg(&bytes) => Ok(bytes),
        Some(_) => {
            // The old package shipped a phantom T1_SMG profile and universal
            // attachment bits. Replace that known-bad package once so every
            // client sees the same checked-in PMFW model owned by the ESP32.
            interface.save_profile_firmware(&bundled)?;
            Ok(bundled)
        }
        None => {
            interface.save_profile_firmware(&bundled)?;
            Ok(bundled)
        }
    }
}

fn profile_package_contains_legacy_t1_smg(bytes: &[u8]) -> bool {
    ProfileFirmware::parse(bytes)
        .map(|firmware| firmware.profiles.iter().any(|profile| profile.id.replace('_', " ").eq_ignore_ascii_case("T1 SMG")))
        .unwrap_or(true)
}

fn apply_hot_parameters(
    interface: &mut crate::port_bus::BusInterface,
    state: &SavedControlState,
) -> Result<(), String> {
    for (key, value) in hot_parameters_for_control_state(state) {
        interface.set_hot_parameter(&key, &value)?;
    }
    Ok(())
}

#[derive(Clone, Debug, Default)]
pub struct RevisionState {
    current: u64,
    exported: u64,
}

impl RevisionState {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn mark_changed(&mut self) {
        self.current = self.current.wrapping_add(1);
    }

    pub fn begin_upload(&self) -> u64 {
        self.current
    }

    pub fn complete_upload(&mut self, revision: u64) {
        self.exported = self.exported.max(revision);
    }

    pub fn reset_to_device(&mut self) {
        self.exported = self.current;
    }

    pub fn needs_upload(&self) -> bool {
        self.current > self.exported
    }
}

pub enum DeviceSyncResult {
    Restored {
        restored: RestoredState,
        firmware: Option<Vec<u8>>,
    },
    Uploaded {
        revision: u64,
        initial: bool,
        bytes: usize,
        free_bytes: u64,
        firmware: Option<Vec<u8>>,
    },
    Failed {
        revision: Option<u64>,
        error: String,
    },
}

pub struct DeviceSyncController {
    revisions: RevisionState,
    pending_export_at: Option<Instant>,
    receiver: Option<Receiver<DeviceSyncResult>>,
    running: bool,
    status: String,
    progress: Arc<parking_lot::Mutex<SyncProgress>>,
    success_visible_until: Option<Instant>,
    modal_active: bool,
    runtime_receiver: Option<Receiver<Result<ControllerRuntimeStatus, String>>>,
    last_runtime_poll: Instant,
}

impl Default for DeviceSyncController {
    fn default() -> Self {
        Self::new()
    }
}

impl DeviceSyncController {
    pub fn new() -> Self {
        Self {
            revisions: RevisionState::new(),
            pending_export_at: None,
            receiver: None,
            running: false,
            status: "DEVICE STATE · TEMPORARY SESSION".to_string(),
            progress: Arc::new(parking_lot::Mutex::new(SyncProgress::idle())),
            success_visible_until: None,
            modal_active: false,
            runtime_receiver: None,
            last_runtime_poll: Instant::now() - Duration::from_secs(1),
        }
    }

    pub fn status(&self) -> &str {
        &self.status
    }

    pub fn progress(&self) -> SyncProgress {
        self.progress.lock().clone()
    }

    pub fn blocks_interaction(&self) -> bool {
        self.modal_active && self.progress().blocks_interaction()
    }

    pub fn close_error(&mut self) {
        if self.progress.lock().stage == SyncStage::Error {
            *self.progress.lock() = SyncProgress::idle();
            self.modal_active = false;
        }
    }

    pub fn mark_changed(&mut self, connected: bool) {
        self.revisions.mark_changed();
        if connected {
            self.pending_export_at = Some(Instant::now() + EXPORT_DEBOUNCE);
            if !self.running {
                self.status = "DEVICE STATE · CHANGES PENDING".to_string();
            }
        } else {
            self.status = "DEVICE STATE · CONNECT TO SAVE".to_string();
            *self.progress.lock() = SyncProgress::phase(SyncStage::Idle, self.status.clone());
        }
    }

    pub fn on_disconnected(&mut self) {
        self.pending_export_at = None;
        self.status = if self.revisions.needs_upload() {
            "DEVICE STATE · CONNECT TO SAVE".to_string()
        } else {
            "DEVICE STATE · TEMPORARY SESSION".to_string()
        };
        *self.progress.lock() = SyncProgress::phase(SyncStage::Idle, self.status.clone());
        self.success_visible_until = None;
        self.modal_active = false;
        self.runtime_receiver = None;
    }

    pub fn poll_runtime_status(&mut self, bus: SharedBus, connected: bool) -> Option<ControllerRuntimeStatus> {
        let completed = if let Some(receiver) = self.runtime_receiver.as_ref() {
            match receiver.try_recv() {
                Ok(Ok(status)) => {
                    self.runtime_receiver = None;
                    Some(status)
                }
                Ok(Err(_)) => {
                    self.runtime_receiver = None;
                    None
                }
                Err(TryRecvError::Empty) => None,
                Err(TryRecvError::Disconnected) => {
                    self.runtime_receiver = None;
                    None
                }
            }
        } else {
            None
        };
        if !connected || self.running || self.runtime_receiver.is_some() {
            return completed;
        }
        // Runtime state is controller-owned, but it does not need a new OS
        // handle four times per second.  Half-second snapshots keep pause /
        // profile state responsive while avoiding needless HID reopen churn.
        if self.last_runtime_poll.elapsed() < Duration::from_millis(500) {
            return completed;
        }
        self.last_runtime_poll = Instant::now();
        let (sender, receiver) = mpsc::channel();
        self.runtime_receiver = Some(receiver);
        std::thread::spawn(move || {
            let result = {
                let mut interface = bus.lock();
                let status = interface.runtime_status();
                interface.release_os_handle();
                status
            };
            let _ = sender.send(result);
        });
        completed
    }

    pub fn begin_connection_sync(&mut self, bus: SharedBus, control_state: SavedControlState) {
        if self.running {
            return;
        }

        let mut control_state = control_state;
        control_state.sanitize();
        self.running = true;
        self.pending_export_at = None;
        self.modal_active = true;
        self.status = "DEVICE STATE · CHECKING CONTROLLER".to_string();
        *self.progress.lock() = SyncProgress::phase(SyncStage::Checking, "Checking controller state");
        let (sender, receiver) = mpsc::channel();
        self.receiver = Some(receiver);
        let revision = self.revisions.begin_upload();
        let progress = self.progress.clone();
        std::thread::spawn(move || {
            let result = {
                let mut interface = bus.lock();
                let sync_res = match interface.device_capabilities() {
                    Ok(capabilities) => match choose_connection_action(capabilities) {
                        ConnectionAction::Restore => {
                            match synchronize_controller_profile_firmware(&mut interface) {
                                Err(error) => DeviceSyncResult::Failed { revision: None, error },
                                Ok(firmware) => {
                                    *progress.lock() = SyncProgress::phase(SyncStage::Restoring, "Reading saved controller state");
                                    let reading_progress = progress.clone();
                                    match interface.load_device_archive_with_progress(move |completed_bytes, total_bytes| {
                                        *reading_progress.lock() = SyncProgress::transfer(
                                            SyncStage::Restoring,
                                            completed_bytes,
                                            total_bytes,
                                        );
                                    }) {
                                        Ok(Some(bytes)) => match DeviceArchive::restore_to_runtime(&bytes) {
                                            Ok(mut restored) => {
                                                restored.control_state.sanitize();
                                                match apply_hot_parameters(&mut interface, &restored.control_state) {
                                                    Ok(()) => DeviceSyncResult::Restored { restored, firmware: Some(firmware) },
                                                    Err(error) => DeviceSyncResult::Failed { revision: None, error },
                                                }
                                            },
                                            Err(error) => DeviceSyncResult::Failed {
                                                revision: None,
                                                error: format!("Controller archive cannot be restored: {error}"),
                                            },
                                        },
                                        Ok(None) => DeviceSyncResult::Failed {
                                            revision: Some(revision),
                                            error: "Controller state changed while it was being read.".to_string(),
                                        },
                                        Err(error) => DeviceSyncResult::Failed {
                                            revision: None,
                                            error,
                                        },
                                    }
                                }
                            }
                        }
                        ConnectionAction::FirstUpload => {
                            match synchronize_controller_profile_firmware(&mut interface) {
                                Err(error) => DeviceSyncResult::Failed { revision: None, error },
                                Ok(firmware) => {
                                    *progress.lock() = SyncProgress::phase(SyncStage::Preparing, "Preparing controller state archive");
                                    match DeviceArchive::from_session(&control_state) {
                                        Ok(archive) => {
                                            let archive_bytes = archive.len();
                                            *progress.lock() = SyncProgress::transfer(SyncStage::Saving, 0, archive_bytes);
                                            let saving_progress = progress.clone();
                                            match interface.save_device_archive_with_progress(&archive, move |completed_bytes, total_bytes| {
                                                *saving_progress.lock() = SyncProgress::transfer(
                                                    SyncStage::Saving,
                                                    completed_bytes,
                                                    total_bytes,
                                                );
                                            }) {
                                                Ok(saved_capabilities) => match apply_hot_parameters(&mut interface, &control_state) {
                                                    Ok(()) => DeviceSyncResult::Uploaded {
                                                        revision,
                                                        initial: true,
                                                        bytes: archive_bytes,
                                                        free_bytes: saved_capabilities.free_bytes,
                                                        firmware: Some(firmware),
                                                    },
                                                    Err(error) => DeviceSyncResult::Failed { revision: Some(revision), error },
                                                },
                                                Err(error) => DeviceSyncResult::Failed {
                                                    revision: Some(revision),
                                                    error,
                                                },
                                            }
                                        }
                                        Err(error) => DeviceSyncResult::Failed {
                                            revision: Some(revision),
                                            error,
                                        },
                                    }
                                }
                            }
                        }
                    },
                    Err(error) => DeviceSyncResult::Failed {
                        revision: None,
                        error,
                    },
                };
                interface.release_os_handle();
                sync_res
            };
            let _ = sender.send(result);
        });
    }

    pub fn poll(&mut self) -> Option<DeviceSyncResult> {
        let receiver = self.receiver.as_ref()?;
        let result = match receiver.try_recv() {
            Ok(result) => result,
            Err(TryRecvError::Empty) => return None,
            Err(TryRecvError::Disconnected) => DeviceSyncResult::Failed {
                revision: None,
                error: "Device synchronization worker stopped unexpectedly.".to_string(),
            },
        };
        self.receiver = None;
        self.running = false;
        match &result {
            DeviceSyncResult::Restored { .. } => {
                self.revisions.reset_to_device();
                self.status = "DEVICE STATE · RESTORED FROM CONTROLLER".to_string();
                *self.progress.lock() = SyncProgress::phase(SyncStage::Restored, "Controller state restored");
                self.success_visible_until = Some(Instant::now() + SUCCESS_DISPLAY_DURATION);
            }
            DeviceSyncResult::Uploaded {
                revision,
                initial,
                bytes,
                free_bytes,
                firmware: _,
            } => {
                self.revisions.complete_upload(*revision);
                self.status = format!(
                    "DEVICE STATE · {} {} B / {} B FREE",
                    if *initial { "INITIALIZED" } else { "SAVED" },
                    bytes,
                    free_bytes.saturating_sub(*bytes as u64),
                );
                *self.progress.lock() = SyncProgress::phase(SyncStage::Saved, self.status.clone());
                self.success_visible_until = Some(Instant::now() + SUCCESS_DISPLAY_DURATION);
            }
            DeviceSyncResult::Failed { revision, error } => {
                self.status = match revision {
                    Some(revision) => format!("DEVICE STATE · SAVE {revision} FAILED: {error}"),
                    None => format!("DEVICE STATE · ERROR: {error}"),
                };
                *self.progress.lock() = SyncProgress::phase(SyncStage::Error, self.status.clone());
                self.success_visible_until = None;
            }
        }
        Some(result)
    }

    pub fn begin_pending_export(&mut self, bus: SharedBus, control_state: SavedControlState, connected: bool) {
        if let Some(until) = self.success_visible_until {
            if Instant::now() >= until {
                self.success_visible_until = None;
                *self.progress.lock() = SyncProgress::phase(SyncStage::Idle, self.status.clone());
                self.modal_active = false;
            }
        }
        if self.running || !connected || !self.revisions.needs_upload() {
            return;
        }
        let Some(when) = self.pending_export_at else { return; };
        if Instant::now() < when {
            return;
        }

        let mut control_state = control_state;
        control_state.sanitize();
        self.running = true;
        self.pending_export_at = None;
        self.status = "DEVICE STATE · SAVING".to_string();
        *self.progress.lock() = SyncProgress::phase(SyncStage::Preparing, "Preparing controller state archive");
        let (sender, receiver) = mpsc::channel();
        self.receiver = Some(receiver);
        let revision = self.revisions.begin_upload();
        let progress = self.progress.clone();
        std::thread::spawn(move || {
            let result = match DeviceArchive::from_session(&control_state) {
                Ok(archive) => {
                    let bytes = archive.len();
                    *progress.lock() = SyncProgress::transfer(SyncStage::Saving, 0, bytes);
                    let saving_progress = progress.clone();
                    let sync_res = match bus.lock().save_device_archive_with_progress(&archive, move |completed_bytes, total_bytes| {
                        *saving_progress.lock() = SyncProgress::transfer(
                            SyncStage::Saving,
                            completed_bytes,
                            total_bytes,
                        );
                    }) {
                        Ok(capabilities) => match apply_hot_parameters(&mut bus.lock(), &control_state) {
                            Ok(()) => DeviceSyncResult::Uploaded {
                                revision,
                                initial: false,
                                bytes,
                                free_bytes: capabilities.free_bytes,
                                firmware: None,
                            },
                            Err(error) => DeviceSyncResult::Failed { revision: Some(revision), error },
                        },
                        Err(error) => DeviceSyncResult::Failed {
                            revision: Some(revision),
                            error,
                        },
                    };
                    bus.lock().release_os_handle();
                    sync_res
                }
                Err(error) => DeviceSyncResult::Failed {
                    revision: Some(revision),
                    error,
                },
            };
            let _ = sender.send(result);
        });
    }
}

#[cfg(test)]
mod tests {
    use crate::app_state::{ControlSettings, SavedControlState, WeaponSettings};
    use crate::device_sync::{choose_connection_action, controller_profile_firmware, hot_parameters_for_control_state, ConnectionAction, RevisionState, SyncProgress, SyncStage};
    use crate::port_bus::DeviceCapabilities;
    use std::collections::BTreeMap;

    #[test]
    fn active_device_restores_before_any_export() {
        let action = choose_connection_action(DeviceCapabilities {
            total_bytes: 3_145_728,
            free_bytes: 3_000_000,
            active_length: 120,
            active_crc32: 9,
        });

        assert_eq!(action, ConnectionAction::Restore);
    }

    #[test]
    fn change_during_upload_requires_a_newer_export() {
        let mut revisions = RevisionState::new();
        revisions.mark_changed();
        let active = revisions.begin_upload();
        revisions.mark_changed();
        revisions.complete_upload(active);

        assert!(revisions.needs_upload());
    }

    #[test]
    fn empty_device_uploads_the_current_session() {
        let action = choose_connection_action(DeviceCapabilities {
            total_bytes: 3_145_728,
            free_bytes: 3_145_728,
            active_length: 0,
            active_crc32: 0,
        });

        assert_eq!(action, ConnectionAction::FirstUpload);
    }

    #[test]
    fn progress_snapshot_reports_byte_fraction_after_a_transfer_begins() {
        let progress = SyncProgress::transfer(SyncStage::Saving, 180, 540);

        assert_eq!(progress.fraction(), Some(1.0 / 3.0));
    }

    #[test]
    fn sync_stage_blocks_dashboard_until_success_delay_has_elapsed() {
        assert!(SyncStage::Saving.blocks_dashboard());
        assert!(!SyncStage::Idle.blocks_dashboard());
    }

    #[test]
    fn hot_parameters_mirror_the_saved_control_state_without_local_macro_authority() {
        let state = SavedControlState {
            selected_weapon: Some("SAR".to_string()),
            control: ControlSettings {
                sensitivity: 1.25,
                ads_sensitivity: 0.8,
                fov: 87.0,
                crouch_enabled: true,
                crouch_bind: "Left Ctrl".to_string(),
                humanizer_enabled: true,
                humanizer_strength: 1.4,
                profile_cycle_bind: "Left Alt".to_string(),
                macro_toggle_bind: "F6".to_string(),
                ads_only_enabled: true,
                ads_bind: "Mouse Right".to_string(),
                ..ControlSettings::default()
            },
            weapons: BTreeMap::from([(
                "SAR".to_string(),
                WeaponSettings {
                    activation_bind: "F7".to_string(),
                    sight: "Holosight".to_string(),
                    muzzle: "Muzzle Boost".to_string(),
                    silencer: false,
                    muzzle_boost: true,
                    burst: false,
                    gas: true,
                    extended_mags: false,
                    ..WeaponSettings::default()
                },
            )]),
            profile_order: vec!["SAR".to_string()],
            profile_names: BTreeMap::new(),
        };

        let params = hot_parameters_for_control_state(&state);
        assert!(params.contains(&("sensitivity".to_string(), "1.25".to_string())));
        assert!(params.contains(&("ads_only".to_string(), "1".to_string())));
        assert!(params.contains(&("active_weapon".to_string(), "SAR".to_string())));
        assert!(params.contains(&("w_SAR_bind".to_string(), "F7".to_string())));
        assert!(params.contains(&("w_SAR_muzzle".to_string(), "Muzzle Boost".to_string())));
        assert!(params.contains(&("w_SAR_gas".to_string(), "1".to_string())));
        assert!(params.contains(&("w_SAR_hipfire".to_string(), "1".to_string())));
        assert!(!params.iter().any(|(key, _)| key == "macro_enabled"));
    }

    #[test]
    fn empty_controller_profile_storage_falls_back_to_the_checked_in_pmfw_package() {
        let bytes = controller_profile_firmware(None).expect("bundled PMFW");
        let firmware = crate::profile_firmware::ProfileFirmware::parse(&bytes).expect("valid PMFW");
        assert!(firmware.profiles.iter().any(|profile| profile.id == "AK47"));
        assert!(!firmware.profiles.iter().any(|profile| profile.id == "T1_SMG"));
    }

}

/// Convert the desktop's editable state into the ESP32 hot-parameter
/// namespace. Runtime execution state (`macro_enabled`) is intentionally
/// omitted: pause/running is owned by the controller and is read with `T`.
pub fn hot_parameters_for_control_state(state: &SavedControlState) -> Vec<(String, String)> {
    fn number(value: f32) -> String {
        let mut rendered = format!("{value:.6}");
        while rendered.ends_with('0') {
            rendered.pop();
        }
        if rendered.ends_with('.') {
            rendered.pop();
        }
        rendered
    }

    fn flag(value: bool) -> String {
        if value { "1" } else { "0" }.to_string()
    }

    let mut params = vec![
        ("sensitivity".to_string(), number(state.control.sensitivity)),
        ("ads_sensitivity".to_string(), number(state.control.ads_sensitivity)),
        ("fov".to_string(), number(state.control.fov)),
        ("crouch_enabled".to_string(), flag(state.control.crouch_enabled)),
        ("crouch_bind".to_string(), state.control.crouch_bind.clone()),
        ("humanizer_enabled".to_string(), flag(state.control.humanizer_enabled)),
        ("humanizer_strength".to_string(), number(state.control.humanizer_strength)),
        ("hipfire_en".to_string(), flag(state.control.hipfire_enabled)),
        ("hipfire_mult".to_string(), number(state.control.hipfire_multiplier)),
        ("stp_crouch".to_string(), number(state.control.crouch_timing_percent)),
        ("stp_stand".to_string(), number(state.control.stand_timing_percent)),
        ("cycle_bind".to_string(), state.control.profile_cycle_bind.clone()),
        ("toggle_bind".to_string(), state.control.macro_toggle_bind.clone()),
        ("ads_only".to_string(), flag(state.control.ads_only_enabled)),
        ("ads_bind".to_string(), state.control.ads_bind.clone()),
    ];
    if let Some(active) = state.selected_weapon.as_deref().filter(|value| !value.is_empty()) {
        params.push(("active_weapon".to_string(), active.to_string()));
    }
    if !state.profile_order.is_empty() {
        if let Ok(value) = serde_json::to_string(&state.profile_order) {
            params.push(("profile_order".to_string(), value));
        }
    }
    if !state.profile_names.is_empty() {
        if let Ok(value) = serde_json::to_string(&state.profile_names) {
            params.push(("profile_names".to_string(), value));
        }
    }
    for (profile, settings) in &state.weapons {
        let prefix = format!("w_{}", profile.replace(' ', "_"));
        let muzzle = if settings.muzzle != "None" {
            settings.muzzle.clone()
        } else if settings.silencer {
            "Silencer".to_string()
        } else if settings.muzzle_boost {
            "Muzzle Boost".to_string()
        } else {
            "None".to_string()
        };
        params.extend([
            (format!("{prefix}_bind"), settings.activation_bind.clone()),
            (format!("{prefix}_sight"), settings.sight.clone()),
            (format!("{prefix}_muzzle"), muzzle),
            (format!("{prefix}_burst"), flag(settings.burst)),
            (format!("{prefix}_gas"), flag(settings.gas)),
            (format!("{prefix}_extmag"), flag(settings.extended_mags)),
            (format!("{prefix}_clicker"), flag(settings.auto_clicker)),
            (format!("{prefix}_hipfire"), number(settings.hipfire_multiplier)),
        ]);
    }
    params
}

fn controller_profile_firmware(current: Option<Vec<u8>>) -> Result<Vec<u8>, String> {
    if let Some(bytes) = current {
        return Ok(bytes);
    }
    ProfileFirmware::parse(DEFAULT_PROFILE_FIRMWARE)
        .map_err(|error| format!("Bundled PMFW package is invalid: {error}"))?;
    Ok(DEFAULT_PROFILE_FIRMWARE.to_vec())
}
