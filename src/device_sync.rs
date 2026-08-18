use std::sync::mpsc::{self, Receiver, TryRecvError};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};
use std::collections::BTreeMap;

use crate::app_state::SavedControlState;
use crate::controller_events::ControllerEvent;
use crate::console_log::{ConsoleKind, ConsoleLog, ConsoleSource};
use crate::device_state::{archive_identity, DeviceArchive, RestoredState};
use crate::port_bus::{BusAbortHandle, BusInterface, DeviceCapabilities, SharedBus};
use crate::profile_firmware::ProfileFirmware;
use crate::game_context::{GameId, ProtocolContext};

const DEFAULT_PROFILE_FIRMWARE: &[u8] = include_bytes!("../firmware/profile_packages/rust_universal_modules.pmfw");

const EXPORT_DEBOUNCE: Duration = Duration::from_millis(300);
const SUCCESS_DISPLAY_DURATION: Duration = Duration::from_millis(900);
const OPERATION_CANCELLED: &str = "Controller operation cancelled.";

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

fn synchronize_controller_profile_firmware_with_progress<F: FnMut(usize, usize)>(
    interface: &mut crate::port_bus::BusInterface,
    mut progress: F,
) -> Result<Vec<u8>, String> {
    let bundled = controller_profile_firmware(None)?;
    match interface.load_profile_firmware_with_progress(|completed, total| progress(completed, total))? {
        Some(bytes)
            if profile_package_has_complete_profiles(&bytes)
                && profile_package_matches_bundled_capabilities(&bytes) =>
        {
            Ok(bytes)
        }
        Some(_) => {
            // Replace legacy incomplete packages with the complete 17-profile
            // checked-in PMFW package owned by the ESP32.
            interface.save_profile_firmware_with_progress(&bundled, |completed, total| progress(completed, total))?;
            Ok(bundled)
        }
        None => {
            interface.save_profile_firmware_with_progress(&bundled, |completed, total| progress(completed, total))?;
            Ok(bundled)
        }
    }
}

fn synchronize_controller_profile_firmware(interface: &mut crate::port_bus::BusInterface) -> Result<Vec<u8>, String> {
    synchronize_controller_profile_firmware_with_progress(interface, |_, _| {})
}

/// Restore the complete Rust catalog while preserving the controller as the
/// runtime authority. Missing or legacy-incomplete controller packages are
/// replaced with the checked-in package; transport errors are still returned
/// to the caller instead of being hidden by a local fallback.
pub(crate) fn restore_controller_profile_firmware_with_progress<F: FnMut(usize, usize)>(
    interface: &mut crate::port_bus::BusInterface,
    progress: F,
) -> Result<Vec<u8>, String> {
    synchronize_controller_profile_firmware_with_progress(interface, progress)
}

fn profile_package_has_complete_profiles(bytes: &[u8]) -> bool {
    ProfileFirmware::parse(bytes)
        .map(|firmware| firmware.profiles.len() >= 17 && firmware.profiles.iter().any(|profile| profile.id == "T1_SMG"))
        .unwrap_or(false)
}

/// Return whether a controller package has the same per-weapon module
/// capability flags as the checked-in Rust package. Recoil points remain
/// controller-owned, but an older complete package must not keep stale module
/// choices visible in the desktop UI after the compatibility matrix changes.
pub(crate) fn profile_package_matches_bundled_capabilities(bytes: &[u8]) -> bool {
    let Ok(current) = ProfileFirmware::parse(bytes) else {
        return false;
    };
    let Ok(bundled) = ProfileFirmware::parse(DEFAULT_PROFILE_FIRMWARE) else {
        return false;
    };
    bundled.profiles.iter().all(|expected| {
        current
            .profile(&expected.id)
            .is_some_and(|actual| actual.capabilities == expected.capabilities)
    })
}

fn apply_hot_parameters_with_cancel<C: Fn() -> bool>(
    interface: &mut crate::port_bus::BusInterface,
    state: &SavedControlState,
    cancelled: C,
) -> Result<(), String> {
    for (key, value) in hot_parameters_for_control_state(state) {
        if cancelled() {
            return Err(OPERATION_CANCELLED.to_string());
        }
        interface.set_hot_parameter(&key, &value)?;
    }
    Ok(())
}

fn lock_bus_with_cancel<C: Fn() -> bool>(
    bus: &SharedBus,
    cancelled: C,
) -> Result<parking_lot::MutexGuard<'_, BusInterface>, String> {
    loop {
        if cancelled() {
            return Err(OPERATION_CANCELLED.to_string());
        }
        if let Some(guard) = bus.try_lock() {
            return Ok(guard);
        }
        std::thread::sleep(Duration::from_millis(5));
    }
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

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HotParameterChange {
    pub key: String,
    pub value: String,
}

pub trait ArchiveChangeTarget {
    fn target(self) -> (ProtocolContext, bool);
}

impl ArchiveChangeTarget for bool {
    fn target(self) -> (ProtocolContext, bool) {
        (ProtocolContext::Primary, self)
    }
}

impl ArchiveChangeTarget for ProtocolContext {
    fn target(self) -> (ProtocolContext, bool) {
        (self, true)
    }
}

#[derive(Debug)]
struct HotFlushResult {
    unsent: Vec<HotParameterChange>,
    error: Option<String>,
}

pub enum DeviceSyncResult {
    /// The controller is running the secondary context (Apex).  That context
    /// owns its compact neutral parameter set and does not use the Rust PMFW
    /// archive, so connecting must not attempt to read or overwrite the Rust
    /// archive slot.
    ContextReady {
        game: GameId,
        hot_parameters: BTreeMap<String, String>,
    },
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
    Cancelled,
    Failed {
        revision: Option<u64>,
        error: String,
    },
}

pub struct DeviceSyncController {
    revisions: RevisionState,
    pending_export_at: Option<Instant>,
    pending_archive_context: Option<ProtocolContext>,
    pending_hot: Vec<HotParameterChange>,
    hot_receiver: Option<Receiver<Result<HotFlushResult, String>>>,
    hot_shadow: std::collections::BTreeMap<String, String>,
    receiver: Option<Receiver<DeviceSyncResult>>,
    running: bool,
    status: String,
    progress: Arc<parking_lot::Mutex<SyncProgress>>,
    success_visible_until: Option<Instant>,
    modal_active: bool,
    runtime_error: Option<String>,
    pending_profile_activation: Option<String>,
    profile_activation_receiver: Option<Receiver<Result<String, String>>>,
    operation_cancel: Arc<AtomicBool>,
    transport_abort: Option<BusAbortHandle>,
    console_log: Option<ConsoleLog>,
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
            pending_archive_context: None,
            pending_hot: Vec::new(),
            hot_receiver: None,
            hot_shadow: std::collections::BTreeMap::new(),
            receiver: None,
            running: false,
            status: "DEVICE STATE · TEMPORARY SESSION".to_string(),
            progress: Arc::new(parking_lot::Mutex::new(SyncProgress::idle())),
            success_visible_until: None,
            modal_active: false,
            runtime_error: None,
            pending_profile_activation: None,
            profile_activation_receiver: None,
            operation_cancel: Arc::new(AtomicBool::new(false)),
            transport_abort: None,
            console_log: None,
        }
    }

    /// Binds the controller to the abort generation owned by the shared bus.
    /// Keeping this handle out of the worker lock lets a profile click cancel
    /// an in-flight HID read even while another worker owns the bus mutex.
    pub fn set_transport_abort(&mut self, abort: BusAbortHandle) {
        self.transport_abort = Some(abort);
    }

    pub fn set_console_log(&mut self, log: ConsoleLog) {
        self.console_log = Some(log);
    }

    fn console(&self, kind: ConsoleKind, text: impl Into<String>) {
        if let Some(log) = &self.console_log {
            log.push(ConsoleSource::Sync, kind, text);
        }
    }

    fn cancel_transport(&self) {
        if let Some(abort) = &self.transport_abort {
            abort.request();
        }
    }

    fn resume_transport(&self) {
        if let Some(abort) = &self.transport_abort {
            abort.clear();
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

    pub fn take_runtime_error(&mut self) -> Option<String> {
        self.runtime_error.take()
    }

    pub fn close_error(&mut self) {
        if self.progress.lock().stage == SyncStage::Error {
            *self.progress.lock() = SyncProgress::idle();
            self.modal_active = false;
        }
    }

    pub fn mark_archive_changed<T: ArchiveChangeTarget>(&mut self, target: T) {
        let (context, connected) = target.target();
        self.revisions.mark_changed();
        self.pending_archive_context = Some(context);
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

    /// Compatibility wrapper for callers that still mean a complete archive
    /// mutation. Hot controls should call `queue_hot_parameter` instead.
    pub fn mark_changed(&mut self, connected: bool) {
        self.mark_archive_changed(connected);
    }

    pub fn queue_hot_parameter(&mut self, context: ProtocolContext, field_id: u16, value: impl Into<String>) {
        self.queue_hot_parameter_for_key(context, format!("c{}.f{:02}", context.wire_id(), field_id), value, true);
    }

    pub fn queue_hot_parameter_for_key(
        &mut self,
        _context: ProtocolContext,
        key: impl Into<String>,
        value: impl Into<String>,
        connected: bool,
    ) {
        let change = HotParameterChange { key: key.into(), value: value.into() };
        if change.key.is_empty() {
            return;
        }
        if self.hot_shadow.get(&change.key) == Some(&change.value)
            && !self.pending_hot.iter().any(|pending| pending.key == change.key)
        {
            return;
        }
        self.hot_shadow.insert(change.key.clone(), change.value.clone());
        if let Some(pending) = self.pending_hot.iter_mut().find(|pending| pending.key == change.key) {
            pending.value = change.value;
        } else {
            self.pending_hot.push(change);
        }
        self.status = if connected {
            "DEVICE STATE · HOT UPDATE PENDING".to_string()
        } else {
            "DEVICE STATE · CONNECT TO SAVE HOT SETTINGS".to_string()
        };
    }

    /// Queue one profile selection together with the complete module state
    /// for that profile. The controller changes the active profile index
    /// immediately, so the corresponding weapon options must travel in the
    /// same coalesced hot-update batch instead of waiting for another profile
    /// switch or archive restore.
    pub fn queue_profile_activation(
        &mut self,
        context: ProtocolContext,
        state: &SavedControlState,
        profile: &str,
        connected: bool,
    ) {
        self.queue_hot_parameter_for_key(context, "active_weapon", profile, connected);
        for (key, value) in hot_parameters_for_weapon(state, profile) {
            self.queue_hot_parameter_for_key(context, key, value, connected);
        }
    }

    pub fn seed_hot_parameters(&mut self, parameters: &std::collections::BTreeMap<String, String>) {
        // `parameters` is a complete controller snapshot for the active
        // context, not a delta. Replacing the shadow removes keys belonging
        // to the previous game and prevents false duplicate suppression.
        self.hot_shadow = parameters.clone();
    }

    /// Start a new game-scoped shadow epoch.  The controller stores Rust and
    /// Apex values independently, while the desktop shadow is only an
    /// optimization for suppressing duplicate writes.  Keeping entries from
    /// the previous context would incorrectly suppress a valid same-valued
    /// write after switching back.
    pub fn reset_hot_parameter_shadow(&mut self) {
        self.hot_shadow.clear();
    }

    pub fn pending_hot_parameters(&self) -> &[HotParameterChange] {
        &self.pending_hot
    }

    pub fn pending_hot_parameter_count(&self) -> usize {
        self.pending_hot.len()
    }

    pub fn pending_archive_context(&self) -> Option<ProtocolContext> {
        self.pending_archive_context
    }

    pub fn archive_needs_upload(&self) -> bool {
        self.revisions.needs_upload()
    }

    pub fn poll_hot_parameters(&mut self) -> Option<Result<(), String>> {
        let receiver = self.hot_receiver.as_ref()?;
        let result = match receiver.try_recv() {
            Ok(Ok(result)) => result,
            Ok(Err(error)) => HotFlushResult {
                unsent: self.pending_hot.clone(),
                error: Some(error),
            },
            Err(TryRecvError::Empty) => return None,
            Err(TryRecvError::Disconnected) => HotFlushResult {
                unsent: self.pending_hot.clone(),
                error: Some("Hot-parameter worker stopped unexpectedly.".to_string()),
            },
        };
        self.hot_receiver = None;
        for unsent in result.unsent.iter().rev() {
            if !self.pending_hot.iter().any(|pending| pending.key == unsent.key) {
                self.pending_hot.insert(0, unsent.clone());
            }
        }
        if let Some(error) = result.error {
            if error != OPERATION_CANCELLED {
                self.status = format!("DEVICE STATE · HOT UPDATE FAILED: {error}");
                return Some(Err(error));
            }
            self.status = "DEVICE STATE · HOT UPDATE PENDING".to_string();
            return Some(Err(OPERATION_CANCELLED.to_string()));
        }
        self.status = if self.pending_hot.is_empty() {
            "DEVICE STATE · HOT SETTINGS SYNCHRONIZED".to_string()
        } else {
            "DEVICE STATE · HOT UPDATE PENDING".to_string()
        };
        Some(Ok(()))
    }

    pub fn flush_hot_parameters(&mut self, bus: SharedBus, connected: bool) {
        if !connected
            || self.running
            || self.hot_receiver.is_some()
            || self.profile_activation_receiver.is_some()
            || self.pending_hot.is_empty()
        {
            return;
        }
        let changes = std::mem::take(&mut self.pending_hot);
        self.operation_cancel.store(false, Ordering::Release);
        self.resume_transport();
        let (sender, receiver) = mpsc::channel();
        self.hot_receiver = Some(receiver);
        let operation_cancel = self.operation_cancel.clone();
        let console_log = self.console_log.clone();
        std::thread::spawn(move || {
            let mut unsent = changes;
            let result = (|| -> Result<HotFlushResult, String> {
                let mut interface = lock_bus_with_cancel(&bus, || operation_cancel.load(Ordering::Acquire))?;
                let mut error = None;
                while let Some(change) = unsent.first().cloned() {
                    if operation_cancel.load(Ordering::Acquire) {
                        error = Some(OPERATION_CANCELLED.to_string());
                        break;
                    }
                    if let Some(log) = &console_log {
                        log.push(ConsoleSource::Sync, ConsoleKind::Tx, format!("hot parameter {} = {}", change.key, change.value));
                    }
                    if let Err(send_error) = interface.set_hot_parameter(&change.key, &change.value) {
                        error = Some(send_error);
                        break;
                    }
                    unsent.remove(0);
                }
                interface.release_os_handle();
                Ok(HotFlushResult { unsent, error })
            })();
            let _ = sender.send(result);
        });
    }

    pub fn on_disconnected(&mut self) {
        self.operation_cancel.store(true, Ordering::Release);
        self.cancel_transport();
        self.pending_export_at = None;
        self.pending_archive_context = None;
        self.pending_hot.clear();
        self.hot_receiver = None;
        self.hot_shadow.clear();
        self.receiver = None;
        self.running = false;
        self.pending_profile_activation = None;
        self.profile_activation_receiver = None;
        self.status = if self.revisions.needs_upload() {
            "DEVICE STATE · CONNECT TO SAVE".to_string()
        } else {
            "DEVICE STATE · TEMPORARY SESSION".to_string()
        };
        *self.progress.lock() = SyncProgress::phase(SyncStage::Idle, self.status.clone());
        self.success_visible_until = None;
        self.modal_active = false;
    }

    pub fn request_profile_activation(&mut self, profile: &str, connected: bool) {
        if connected && !profile.is_empty() {
            self.console(ConsoleKind::Info, format!("profile activation queued: {profile}"));
            if self.running || self.hot_receiver.is_some() || !self.pending_hot.is_empty() || self.profile_activation_receiver.is_some() {
                self.operation_cancel.store(true, Ordering::Release);
                self.cancel_transport();
            } else {
                // A previous interrupted save/profile write may have left the
                // shared cancellation generation set.  A fresh user command
                // must start a new generation or every activation worker will
                // return before sending `active_weapon`.
                self.operation_cancel.store(false, Ordering::Release);
                self.resume_transport();
            }
            self.pending_profile_activation = Some(profile.to_string());
            self.status = if self.running {
                format!("CANCELLING SAVE FOR {profile}")
            } else {
                format!("SWITCHING TO {profile}")
            };
        }
    }

    pub fn poll_profile_activation(
        &mut self,
        bus: SharedBus,
        connected: bool,
    ) -> Option<Result<String, String>> {
        let completed = if let Some(receiver) = self.profile_activation_receiver.as_ref() {
            match receiver.try_recv() {
                Ok(result) => {
                    self.profile_activation_receiver = None;
                    Some(result)
                }
                Err(TryRecvError::Empty) => None,
                Err(TryRecvError::Disconnected) => {
                    self.profile_activation_receiver = None;
                    Some(Err("Profile activation worker stopped unexpectedly.".to_string()))
                }
            }
        } else {
            None
        };
        if !connected {
            self.pending_profile_activation = None;
            return completed;
        }
        // A runtime snapshot uses the same HID/serial session.  Do not start
        // a profile write until that worker has returned after cancellation;
        // otherwise the old T response can hold the bus and the new command
        // waits behind it indefinitely.
        if self.running || self.hot_receiver.is_some() || !self.pending_hot.is_empty() || self.profile_activation_receiver.is_some() {
            return completed;
        }
        let Some(profile) = self.pending_profile_activation.take() else {
            return completed;
        };

        // The preceding operation has finished (or was cancelled).  Clear its
        // token immediately before launching the new authoritative command.
        self.operation_cancel.store(false, Ordering::Release);
        self.resume_transport();

        let (sender, receiver) = mpsc::channel();
        self.profile_activation_receiver = Some(receiver);
        let operation_cancel = self.operation_cancel.clone();
        let console_log = self.console_log.clone();
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let cancelled = || operation_cancel.load(Ordering::Acquire);
                let mut interface = lock_bus_with_cancel(&bus, || operation_cancel.load(Ordering::Acquire))?;
                if cancelled() {
                    return Err("Controller operation cancelled.".to_string());
                }
                if let Some(log) = &console_log {
                    log.push(ConsoleSource::Profile, ConsoleKind::Tx, format!("active profile = {profile}"));
                }
                // PARAM_OK acknowledges the mutation.  The subsequent
                // runtime event is the authoritative profile confirmation;
                // no synchronous T polling is needed or allowed here.
                interface.set_hot_parameter("active_weapon", &profile)?;
                Ok(profile)
            })();
            if let (Some(log), Err(error)) = (&console_log, &result) {
                log.push(ConsoleSource::Profile, ConsoleKind::Error, error.clone());
            }
            let _ = sender.send(result);
        });
        completed
    }

    pub fn drain_controller_events(&mut self, bus: SharedBus, connected: bool) -> Vec<ControllerEvent> {
        if !connected {
            return Vec::new();
        }
        let Some(mut interface) = bus.try_lock() else {
            return Vec::new();
        };
        if interface.event_resync_required() {
            match interface.subscribe_events(None) {
                Ok(()) => {
                    // The replay includes ZL, but ZJ is the explicit mapping
                    // synchronization boundary after a sequence gap.
                    if let Err(error) = interface.gamepad_mapping_snapshot() {
                        self.runtime_error = Some(error);
                    }
                }
                Err(error) => self.runtime_error = Some(error),
            }
        }
        interface.drain_events()
    }

    pub fn begin_connection_sync(&mut self, bus: SharedBus, control_state: SavedControlState, active_game: GameId) {
        if self.running {
            return;
        }

        let mut control_state = control_state;
        control_state.sanitize();
        self.operation_cancel.store(false, Ordering::Release);
        self.running = true;
        self.pending_export_at = None;
        self.modal_active = true;
        self.status = "DEVICE STATE · CHECKING CONTROLLER".to_string();
        *self.progress.lock() = SyncProgress::phase(SyncStage::Checking, "Checking controller state");
        let (sender, receiver) = mpsc::channel();
        self.receiver = Some(receiver);
        let revision = self.revisions.begin_upload();
        let progress = self.progress.clone();
        let operation_cancel = self.operation_cancel.clone();
        let console_log = self.console_log.clone();
        std::thread::spawn(move || {
            let result = {
                let mut interface = bus.lock();
                let cancelled = || operation_cancel.load(Ordering::Acquire);
                if !cancelled() {
                    if let Err(error) = interface.gamepad_mapping_snapshot() {
                        if let Some(log) = &console_log {
                            log.push(
                                ConsoleSource::Sync,
                                ConsoleKind::Warn,
                                format!("gamepad mapping refresh deferred: {error}"),
                            );
                        }
                    }
                }
                let sync_res = if cancelled() {
                    DeviceSyncResult::Failed { revision: None, error: "Controller operation cancelled.".to_string() }
                } else {
                    match interface.device_capabilities() {
                        Ok(capabilities) => {
                            // The controller remains authoritative across a
                            // desktop restart.  The UI value is only a fallback
                            // until the initial runtime snapshot has arrived.
                            let controller_game = interface
                                .authoritative_snapshot()
                                .ok()
                                .and_then(|snapshot| snapshot.game)
                                .unwrap_or(active_game);
                            let apex_context = controller_game == GameId::Apex;
                            if apex_context {
                                // Apex settings live in the controller's
                                // neutral hot-parameter namespace.  There
                                // is intentionally no archive/PMFW transfer
                                // on this path: a missing Rust archive must
                                // never make an Apex connection fail, and a
                                // Rust archive must never be written into
                                // the secondary slot.
                                *progress.lock() = SyncProgress::phase(
                                    SyncStage::Restoring,
                                    "Reading saved Apex controller settings",
                                );
                                let parameters = interface.load_hot_parameters();
                                match parameters {
                                    Ok(hot_parameters) => DeviceSyncResult::ContextReady {
                                        game: GameId::Apex,
                                        hot_parameters,
                                    },
                                    Err(error) => DeviceSyncResult::Failed {
                                        revision: None,
                                        error,
                                    },
                                }
                            } else {
                            match choose_connection_action(capabilities) {
                                ConnectionAction::Restore => {
                                    let firmware_result = if apex_context {
                                        Ok(None)
                                    } else {
                                        synchronize_controller_profile_firmware(&mut interface).map(Some)
                                    };
                                    match firmware_result {
                                        Err(error) => DeviceSyncResult::Failed { revision: None, error },
                                        Ok(firmware) => {
                                            *progress.lock() = SyncProgress::phase(SyncStage::Restoring, "Reading saved controller state");
                                            let reading_progress = progress.clone();
                                            match interface.load_device_archive_with_progress_and_cancel(move |completed_bytes, total_bytes| {
                                                *reading_progress.lock() = SyncProgress::transfer(
                                                    SyncStage::Restoring,
                                                    completed_bytes,
                                                    total_bytes,
                                                );
                                            }, &cancelled) {
                                                Ok(Some(bytes)) => match DeviceArchive::restore_to_runtime(&bytes) {
                                                    Ok(mut restored) => {
                                                        restored.control_state.sanitize();
                                                        match interface.load_hot_parameters() {
                                                            Ok(parameters) => {
                                                                if !apex_context {
                                                                    merge_hot_parameters_into_control_state(&mut restored.control_state, &parameters);
                                                                    restored.control_state.sanitize();
                                                                }
                                                                DeviceSyncResult::Restored { restored, firmware }
                                                            }
                                                            Err(_) if apex_context => DeviceSyncResult::Restored { restored, firmware },
                                                            Err(_) => match apply_hot_parameters_with_cancel(&mut interface, &restored.control_state, &cancelled) {
                                                                Ok(()) => DeviceSyncResult::Restored { restored, firmware },
                                                                Err(error) => DeviceSyncResult::Failed { revision: None, error },
                                                            },
                                                        }
                                                    }
                                                    Err(error) => DeviceSyncResult::Failed {
                                                        revision: None,
                                                        error: format!("Controller archive cannot be restored: {error}"),
                                                    },
                                                },
                                                Ok(None) => DeviceSyncResult::Failed {
                                                    revision: Some(revision),
                                                    error: "Controller state changed while it was being read.".to_string(),
                                                },
                                                Err(error) => DeviceSyncResult::Failed { revision: None, error },
                                            }
                                        }
                                    }
                                }
                                ConnectionAction::FirstUpload => {
                                    let firmware_result = if apex_context {
                                        Ok(None)
                                    } else {
                                        synchronize_controller_profile_firmware(&mut interface).map(Some)
                                    };
                                    match firmware_result {
                                        Err(error) => DeviceSyncResult::Failed { revision: None, error },
                                        Ok(firmware) => {
                                            *progress.lock() = SyncProgress::phase(SyncStage::Preparing, "Preparing controller state archive");
                                            match DeviceArchive::from_session(&control_state) {
                                                Ok(archive) => {
                                                    let archive_bytes = archive.len();
                                                    *progress.lock() = SyncProgress::transfer(SyncStage::Saving, 0, archive_bytes);
                                                    let saving_progress = progress.clone();
                                                    match interface.save_device_archive_with_progress_and_cancel(&archive, move |completed_bytes, total_bytes| {
                                                        *saving_progress.lock() = SyncProgress::transfer(
                                                            SyncStage::Saving,
                                                            completed_bytes,
                                                            total_bytes,
                                                        );
                                                    }, &cancelled) {
                                                        Ok(saved_capabilities) => {
                                                            let hot_result = if apex_context {
                                                                Ok(())
                                                            } else {
                                                                apply_hot_parameters_with_cancel(&mut interface, &control_state, &cancelled)
                                                            };
                                                            match hot_result {
                                                                Ok(()) => DeviceSyncResult::Uploaded {
                                                                    revision,
                                                                    initial: true,
                                                                    bytes: archive_bytes,
                                                                    free_bytes: saved_capabilities.free_bytes,
                                                                    firmware,
                                                                },
                                                                Err(error) => DeviceSyncResult::Failed { revision: Some(revision), error },
                                                            }
                                                        }
                                                        Err(error) => DeviceSyncResult::Failed { revision: Some(revision), error },
                                                    }
                                                }
                                                Err(error) => DeviceSyncResult::Failed { revision: Some(revision), error },
                                            }
                                        }
                                    }
                                }
                            }
                            }
                        }
                        Err(error) => DeviceSyncResult::Failed { revision: None, error },
                    }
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
        let result = match result {
            DeviceSyncResult::Failed { error, .. } if error == OPERATION_CANCELLED => DeviceSyncResult::Cancelled,
            result => result,
        };
        self.receiver = None;
        self.running = false;
        // A completed worker has released the bus before sending its result;
        // only now is it safe to clear a cancellation generation for the next
        // profile command.
        self.resume_transport();
        match &result {
            DeviceSyncResult::ContextReady { hot_parameters, .. } => {
                self.seed_hot_parameters(hot_parameters);
                self.revisions.reset_to_device();
                self.pending_archive_context = None;
                self.status = "DEVICE STATE В· APEX SETTINGS RESTORED FROM CONTROLLER".to_string();
                *self.progress.lock() = SyncProgress::phase(SyncStage::Restored, "Apex settings restored");
                self.success_visible_until = Some(Instant::now() + SUCCESS_DISPLAY_DURATION);
            }
            DeviceSyncResult::Restored { restored, firmware } => {
                // Apex restore deliberately does not load or write the Rust
                // PMFW/hot namespace.  Do not seed the Rust shadow from that
                // context or a later Rust switch could incorrectly suppress
                // the first real update as a duplicate.
                if firmware.is_some() {
                    self.seed_hot_parameters(
                        &hot_parameters_for_control_state(&restored.control_state)
                            .into_iter()
                            .collect(),
                    );
                }
                self.revisions.reset_to_device();
                self.pending_archive_context = None;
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
                if !self.revisions.needs_upload() {
                    self.pending_archive_context = None;
                }
                self.status = format!(
                    "DEVICE STATE · {} {} B / {} B FREE",
                    if *initial { "INITIALIZED" } else { "SAVED" },
                    bytes,
                    free_bytes.saturating_sub(*bytes as u64),
                );
                *self.progress.lock() = SyncProgress::phase(SyncStage::Saved, self.status.clone());
                self.success_visible_until = Some(Instant::now() + SUCCESS_DISPLAY_DURATION);
            }
            DeviceSyncResult::Cancelled => {
                self.operation_cancel.store(false, Ordering::Release);
                self.status = if self.pending_profile_activation.is_some() {
                    "DEVICE STATE · PROFILE SWITCH PENDING".to_string()
                } else {
                    "DEVICE STATE · CHANGES PENDING".to_string()
                };
                *self.progress.lock() = SyncProgress::phase(SyncStage::Idle, self.status.clone());
                self.success_visible_until = None;
                self.modal_active = false;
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
        if self.running
            || !connected
            || !self.revisions.needs_upload()
            || !self.pending_hot.is_empty()
            || self.hot_receiver.is_some()
            || self.pending_profile_activation.is_some()
            || self.profile_activation_receiver.is_some()
        {
            return;
        }
        let Some(when) = self.pending_export_at else { return; };
        if Instant::now() < when {
            return;
        }

        let mut control_state = control_state;
        control_state.sanitize();
        self.operation_cancel.store(false, Ordering::Release);
        self.running = true;
        self.pending_export_at = None;
        self.status = "DEVICE STATE · SAVING".to_string();
        *self.progress.lock() = SyncProgress::phase(SyncStage::Preparing, "Preparing controller state archive");
        let (sender, receiver) = mpsc::channel();
        self.receiver = Some(receiver);
        let revision = self.revisions.begin_upload();
        let progress = self.progress.clone();
        let operation_cancel = self.operation_cancel.clone();
        std::thread::spawn(move || {
            let result = match DeviceArchive::from_session(&control_state) {
                Ok(archive) => {
                    let bytes = archive.len();
                    *progress.lock() = SyncProgress::transfer(SyncStage::Saving, 0, bytes);
                    let saving_progress = progress.clone();
                    let cancelled = || operation_cancel.load(Ordering::Acquire);
                    let sync_res = match lock_bus_with_cancel(&bus, || operation_cancel.load(Ordering::Acquire)) {
                        Err(_error) => DeviceSyncResult::Cancelled,
                        Ok(mut interface) => {
                            let expected_identity = archive_identity(&archive).ok();
                            let needs_transfer = match interface.load_device_archive() {
                                Ok(Some(current)) => expected_identity.is_none()
                                    || archive_identity(&current).ok() != expected_identity,
                                Ok(None) | Err(_) => true,
                            };
                            let sync_res = if !needs_transfer {
                                match interface.device_capabilities() {
                                    Ok(capabilities) => DeviceSyncResult::Uploaded {
                                        revision,
                                        initial: false,
                                        bytes,
                                        free_bytes: capabilities.free_bytes,
                                        firmware: None,
                                    },
                                    Err(error) => DeviceSyncResult::Failed { revision: Some(revision), error },
                                }
                            } else {
                                match interface.save_device_archive_with_progress_and_cancel(&archive, move |completed_bytes, total_bytes| {
                                    *saving_progress.lock() = SyncProgress::transfer(
                                        SyncStage::Saving,
                                        completed_bytes,
                                        total_bytes,
                                    );
                                }, &cancelled) {
                                Ok(capabilities) => {
                                    if cancelled() {
                                        DeviceSyncResult::Cancelled
                                    } else {
                                        match apply_hot_parameters_with_cancel(&mut interface, &control_state, &cancelled) {
                                            Ok(()) => DeviceSyncResult::Uploaded {
                                                revision,
                                                initial: false,
                                                bytes,
                                                free_bytes: capabilities.free_bytes,
                                                firmware: None,
                                            },
                                            Err(error) if error == OPERATION_CANCELLED => DeviceSyncResult::Cancelled,
                                            Err(error) => DeviceSyncResult::Failed { revision: Some(revision), error },
                                        }
                                    }
                                },
                                Err(error) if error == OPERATION_CANCELLED => DeviceSyncResult::Cancelled,
                                Err(error) => DeviceSyncResult::Failed {
                                    revision: Some(revision),
                                    error,
                                },
                                }
                            };
                            // Release the HID handle while still owning the
                            // mutex.  Re-acquiring it after publishing the
                            // result can deadlock with the next profile write.
                            interface.release_os_handle();
                            sync_res
                        },
                    };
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
    use crate::game_context::ProtocolContext;
    use crate::device_sync::{choose_connection_action, controller_profile_firmware, hot_parameters_for_control_state, ConnectionAction, RevisionState, SyncProgress, SyncStage};
    use crate::port_bus::DeviceCapabilities;
    use std::collections::BTreeMap;
    use std::sync::Arc;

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
    fn hot_parameter_queue_coalesces_by_key_without_marking_archive_dirty() {
        let mut controller = super::DeviceSyncController::new();
        controller.queue_hot_parameter_for_key(ProtocolContext::Primary, "crouch_enabled", "1", true);
        controller.queue_hot_parameter_for_key(ProtocolContext::Primary, "sensitivity", "1.0", true);
        controller.queue_hot_parameter_for_key(ProtocolContext::Primary, "crouch_enabled", "0", true);
        controller.queue_hot_parameter_for_key(ProtocolContext::Primary, "crouch_enabled", "0", true);

        assert_eq!(controller.pending_hot_parameters(), &[
            super::HotParameterChange { key: "crouch_enabled".to_string(), value: "0".to_string() },
            super::HotParameterChange { key: "sensitivity".to_string(), value: "1.0".to_string() },
        ]);
        assert!(!controller.revisions.needs_upload());
    }

    #[test]
    fn hot_parameter_shadow_ignores_a_value_already_confirmed_by_device() {
        let mut controller = super::DeviceSyncController::new();
        controller.seed_hot_parameters(&std::collections::BTreeMap::from([
            ("hipfire_en".to_string(), "0".to_string()),
        ]));
        controller.queue_hot_parameter_for_key(ProtocolContext::Primary, "hipfire_en", "0", true);
        assert!(controller.pending_hot_parameters().is_empty());
    }

    #[test]
    fn context_switch_clears_hot_shadow_so_same_value_is_replayed() {
        let mut controller = super::DeviceSyncController::new();
        controller.seed_hot_parameters(&std::collections::BTreeMap::from([
            ("toggle_bind".to_string(), "Left Ctrl".to_string()),
        ]));
        controller.reset_hot_parameter_shadow();
        controller.queue_hot_parameter_for_key(ProtocolContext::Primary, "toggle_bind", "Left Ctrl", true);
        assert_eq!(controller.pending_hot_parameters().len(), 1);
    }

    #[test]
    fn seeding_a_controller_snapshot_replaces_stale_context_keys() {
        let mut controller = super::DeviceSyncController::new();
        controller.seed_hot_parameters(&std::collections::BTreeMap::from([
            ("c1.f07".to_string(), "1".to_string()),
        ]));
        controller.seed_hot_parameters(&std::collections::BTreeMap::from([
            ("toggle_bind".to_string(), "Left Ctrl".to_string()),
        ]));
        controller.queue_hot_parameter_for_key(ProtocolContext::Secondary, "c1.f07", "1", true);
        assert_eq!(controller.pending_hot_parameters().len(), 1);
    }

    #[test]
    fn reconnect_merges_hot_parameters_over_an_older_archive() {
        let mut state = SavedControlState::default();
        state.control.sensitivity = 1.0;
        state.control.crouch_enabled = true;
        state.selected_weapon = Some("AK47".to_string());
        let parameters = BTreeMap::from([
            ("sensitivity".to_string(), "1.5".to_string()),
            ("crouch_enabled".to_string(), "0".to_string()),
            ("active_weapon".to_string(), "SAR".to_string()),
        ]);

        super::merge_hot_parameters_into_control_state(&mut state, &parameters);

        assert_eq!(state.control.sensitivity, 1.5);
        assert!(!state.control.crouch_enabled);
        assert_eq!(state.selected_weapon.as_deref(), Some("SAR"));
    }

    #[test]
    fn reconnect_keeps_archive_values_for_missing_hot_parameters() {
        let mut state = SavedControlState::default();
        state.control.ads_sensitivity = 0.8;
        let parameters = BTreeMap::from([("sensitivity".to_string(), "1.5".to_string())]);

        super::merge_hot_parameters_into_control_state(&mut state, &parameters);

        assert_eq!(state.control.sensitivity, 1.5);
        assert_eq!(state.control.ads_sensitivity, 0.8);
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
                hipfire_enabled: true,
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
        assert!(params.contains(&("hipfire_en".to_string(), "1".to_string())));
        assert!(!params.iter().any(|(key, _)| key == "hipfire_mult"));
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
        assert!(firmware.profiles.iter().any(|profile| profile.id == "T1_SMG"));
        assert_eq!(firmware.profiles.len(), 17);
    }

    #[test]
    fn context_firmware_fallback_exposes_the_complete_profile_catalog() {
        let bytes = super::bundled_profile_firmware();
        let firmware = crate::profile_firmware::ProfileFirmware::parse(&bytes)
            .expect("bundled context fallback must be valid PMFW");
        assert_eq!(firmware.profiles.len(), 17);
        assert!(firmware.profiles.iter().any(|profile| profile.id == "T1_SMG"));
    }

    #[test]
    fn queued_profile_activation_blocks_archive_sync_until_it_is_confirmed() {
        let mut controller = super::DeviceSyncController::new();
        controller.mark_changed(true);
        controller.request_profile_activation("SAR", true);
        controller.pending_export_at = Some(std::time::Instant::now() - std::time::Duration::from_secs(1));
        let bus = Arc::new(parking_lot::Mutex::new(crate::port_bus::BusInterface::create_instance()));

        controller.begin_pending_export(bus, SavedControlState::default(), true);

        assert_eq!(controller.pending_profile_activation.as_deref(), Some("SAR"));
        assert!(!controller.running, "the archive must not race ahead of the active-profile command");
    }

    #[test]
    fn pending_hot_parameter_prevents_a_full_archive_worker_from_starting() {
        let mut controller = super::DeviceSyncController::new();
        controller.mark_archive_changed(true);
        controller.queue_hot_parameter_for_key(ProtocolContext::Primary, "sensitivity", "1.25", true);
        controller.pending_export_at = Some(std::time::Instant::now() - std::time::Duration::from_secs(1));
        let bus = Arc::new(parking_lot::Mutex::new(crate::port_bus::BusInterface::create_instance()));

        controller.begin_pending_export(bus, SavedControlState::default(), true);

        assert!(!controller.running);
        assert_eq!(controller.pending_hot_parameters().len(), 1);
    }

    #[test]
    fn profile_activation_cancels_a_running_archive_before_waiting_for_the_bus() {
        let mut controller = super::DeviceSyncController::new();
        controller.running = true;

        controller.request_profile_activation("SAR", true);

        assert!(controller.operation_cancel.load(std::sync::atomic::Ordering::Acquire));
        assert_eq!(controller.pending_profile_activation.as_deref(), Some("SAR"));
    }

    #[test]
    fn a_new_profile_activation_clears_the_previous_cancellation_generation() {
        let mut controller = super::DeviceSyncController::new();
        controller.operation_cancel.store(true, std::sync::atomic::Ordering::Release);

        controller.request_profile_activation("AK47", true);

        assert!(!controller.operation_cancel.load(std::sync::atomic::Ordering::Acquire));
        assert_eq!(controller.pending_profile_activation.as_deref(), Some("AK47"));
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_profile_activation_worker_confirms_spaced_identifier() -> Result<(), String> {
        let bridge = crate::port_bus::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut direct_bus = crate::port_bus::BusInterface::create_instance();
        direct_bus.attach(&bridge)?;
        let original = direct_bus.runtime_status()?.active_profile;
        let bus = Arc::new(parking_lot::Mutex::new(direct_bus));
        let mut controller = super::DeviceSyncController::new();
        controller.request_profile_activation("Custom SMG", true);
        controller.poll_profile_activation(bus.clone(), true);
        let result = loop {
            if let Some(result) = controller.poll_profile_activation(bus.clone(), true) {
                break result;
            }
            std::thread::sleep(std::time::Duration::from_millis(5));
        }?;
        assert_eq!(result, "Custom SMG");
        let restore = bus.lock().set_hot_parameter("active_weapon", &original);
        bus.lock().detach();
        restore
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_accepts_the_full_saved_hot_parameter_batch() -> Result<(), String> {
        let bridge = crate::port_bus::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = crate::port_bus::BusInterface::create_instance();
        bus.attach(&bridge)?;
        let archive = bus
            .load_device_archive()?
            .ok_or_else(|| "The controller has no archive to export.".to_string())?;
        let restored = crate::device_state::DeviceArchive::restore_to_runtime(&archive)?;
        for (key, value) in hot_parameters_for_control_state(&restored.control_state) {
            bus.set_hot_parameter(&key, &value)?;
        }
        bus.detach();
        Ok(())
    }

}

pub fn merge_hot_parameters_into_control_state(
    state: &mut SavedControlState,
    parameters: &std::collections::BTreeMap<String, String>,
) {
    fn flag(value: &str) -> Option<bool> {
        match value.trim() {
            "1" | "true" | "on" => Some(true),
            "0" | "false" | "off" => Some(false),
            _ => None,
        }
    }

    for (key, value) in parameters {
        match key.as_str() {
            "sensitivity" => if let Ok(value) = value.parse() { state.control.sensitivity = value; },
            "ads_sensitivity" => if let Ok(value) = value.parse() { state.control.ads_sensitivity = value; },
            "fov" => if let Ok(value) = value.parse() { state.control.fov = value; },
            "crouch_enabled" => if let Some(value) = flag(value) { state.control.crouch_enabled = value; },
            "crouch_bind" => state.control.crouch_bind = crate::app_state::normalize_bind(value),
            "humanizer_enabled" => if let Some(value) = flag(value) { state.control.humanizer_enabled = value; },
            "humanizer_strength" => if let Ok(value) = value.parse() { state.control.humanizer_strength = value; },
            "hipfire_en" => if let Some(value) = flag(value) { state.control.hipfire_enabled = value; },
            "stp_crouch" => if let Ok(value) = value.parse() { state.control.crouch_timing_percent = value; },
            "stp_stand" => if let Ok(value) = value.parse() { state.control.stand_timing_percent = value; },
            "cycle_bind" => state.control.profile_cycle_bind = crate::app_state::normalize_bind(value),
            "toggle_bind" => state.control.macro_toggle_bind = crate::app_state::normalize_bind(value),
            "ads_only" => if let Some(value) = flag(value) { state.control.ads_only_enabled = value; },
            "ads_bind" => state.control.ads_bind = crate::app_state::normalize_bind(value),
            "active_weapon" => state.selected_weapon = Some(value.clone()),
            "profile_order" => if let Ok(order) = serde_json::from_str(value) { state.profile_order = order; },
            "profile_names" => if let Ok(names) = serde_json::from_str(value) { state.profile_names = names; },
            _ => merge_hot_weapon_parameter(state, key, value, flag),
        }
    }
}

fn merge_hot_weapon_parameter(
    state: &mut SavedControlState,
    key: &str,
    value: &str,
    flag: fn(&str) -> Option<bool>,
) {
    let Some(rest) = key.strip_prefix("w_") else { return; };
    let Some((encoded_profile, field)) = rest.rsplit_once('_') else { return; };
    let profile = state
        .weapons
        .keys()
        .find(|profile| profile.replace(' ', "_").eq_ignore_ascii_case(encoded_profile))
        .cloned()
        .unwrap_or_else(|| encoded_profile.replace('_', " "));
    let settings = state.weapons.entry(profile).or_default();
    match field {
        "bind" => settings.activation_bind = crate::app_state::normalize_bind(value),
        "sight" => settings.sight = value.to_string(),
        "muzzle" => {
            settings.muzzle = value.to_string();
            settings.silencer = value.eq_ignore_ascii_case("Silencer");
            settings.muzzle_boost = value.eq_ignore_ascii_case("Muzzle Boost");
        }
        "burst" => if let Some(value) = flag(value) {
            settings.burst = value;
            if value { settings.gas = false; }
        },
        "gas" => if let Some(value) = flag(value) {
            settings.gas = value;
            if value { settings.burst = false; }
        },
        "extmag" => if let Some(value) = flag(value) { settings.extended_mags = value; },
        "clicker" => if let Some(value) = flag(value) { settings.auto_clicker = value; },
        "firemode" => {
            settings.fire_mode = if value.eq_ignore_ascii_case("semi-auto") || value.eq_ignore_ascii_case("single") {
                "Semi-auto".to_string()
            } else {
                "Burst (3)".to_string()
            };
            // The controller stores the actual module bit in `burst`; mirror
            // it here so a snapshot from an older client cannot leave the UI
            // showing one mode while execution uses the other.
            settings.burst = settings.fire_mode == "Burst (3)";
        }
        "hipfire" => if let Ok(value) = value.parse() { settings.hipfire_multiplier = value; },
        "burst_delay" => if let Ok(value) = value.parse::<f32>() {
            settings.burst_delay_multiplier = value.clamp(0.5, 10.0);
        },
        _ => {},
    }
}

/// Convert the desktop's editable state into the ESP32 hot-parameter
/// namespace. Runtime execution state (`macro_enabled`) is intentionally
/// omitted: pause/running is owned by the controller and arrives as runtime
/// events on the long-lived transport session.
pub fn hot_parameters_for_weapon(state: &SavedControlState, profile: &str) -> Vec<(String, String)> {
    fn flag(value: bool) -> String {
        if value { "1" } else { "0" }.to_string()
    }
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

    let settings = state.weapons.get(profile).cloned().unwrap_or_default();
    let prefix = format!("w_{}", profile.replace(' ', "_"));
    let muzzle = if settings.muzzle != "None" {
        settings.muzzle
    } else if settings.silencer {
        "Silencer".to_string()
    } else if settings.muzzle_boost {
        "Muzzle Boost".to_string()
    } else {
        "None".to_string()
    };
    let burst = if profile.eq_ignore_ascii_case("PROTOTYPE 17") {
        settings.fire_mode == "Burst (3)"
    } else {
        settings.burst
    };
    let mut parameters = vec![
        (format!("{prefix}_bind"), settings.activation_bind),
        (format!("{prefix}_sight"), settings.sight),
        (format!("{prefix}_muzzle"), muzzle),
        (format!("{prefix}_burst"), flag(burst)),
        (format!("{prefix}_gas"), flag(settings.gas)),
        (format!("{prefix}_extmag"), flag(settings.extended_mags)),
        (format!("{prefix}_clicker"), flag(settings.auto_clicker)),
        (format!("{prefix}_hipfire"), number(settings.hipfire_multiplier)),
        (format!("{prefix}_burst_delay"), number(settings.burst_delay_multiplier.clamp(0.5, 10.0))),
    ];
    if profile.eq_ignore_ascii_case("PROTOTYPE 17") {
        parameters.push((format!("{prefix}_firemode"), settings.fire_mode));
    }
    parameters
}

/// Serialize exactly one weapon field for an interactive hot update.  The
/// controller applies each `S` immediately, so callers should not replay the
/// complete eight-field weapon record when only one checkbox or selector
/// changed.  Keeping this mapping beside the full serializer also prevents
/// the UI and the connection restore path from drifting apart.
pub fn hot_parameter_for_weapon_field(
    state: &SavedControlState,
    profile: &str,
    field: &str,
) -> Option<(String, String)> {
    fn flag(value: bool) -> String {
        if value { "1" } else { "0" }.to_string()
    }
    fn number(value: f32) -> String {
        let mut rendered = format!("{value:.6}");
        while rendered.ends_with('0') { rendered.pop(); }
        if rendered.ends_with('.') { rendered.pop(); }
        rendered
    }

    let settings = state.weapons.get(profile).cloned().unwrap_or_default();
    let prefix = format!("w_{}", profile.replace(' ', "_"));
    let value = match field {
        "bind" => settings.activation_bind,
        "sight" => settings.sight,
        "muzzle" => {
            if settings.muzzle != "None" { settings.muzzle }
            else if settings.silencer { "Silencer".to_string() }
            else if settings.muzzle_boost { "Muzzle Boost".to_string() }
            else { "None".to_string() }
        }
        "burst" => flag(settings.burst),
        "gas" => flag(settings.gas),
        "extmag" => flag(settings.extended_mags),
        "clicker" => flag(settings.auto_clicker),
        "firemode" if profile.eq_ignore_ascii_case("PROTOTYPE 17") => {
            if settings.fire_mode == "Semi-auto" { "Semi-auto".to_string() } else { "Burst (3)".to_string() }
        }
        "hipfire" => number(settings.hipfire_multiplier),
        "burst_delay" => number(settings.burst_delay_multiplier.clamp(0.5, 10.0)),
        _ => return None,
    };
    Some((format!("{prefix}_{field}"), value))
}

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
        ("stp_crouch".to_string(), number(state.control.crouch_timing_percent)),
        ("stp_stand".to_string(), number(state.control.stand_timing_percent)),
        ("cycle_bind".to_string(), state.control.profile_cycle_bind.clone()),
        ("toggle_bind".to_string(), state.control.macro_toggle_bind.clone()),
        ("ads_only".to_string(), flag(state.control.ads_only_enabled)),
        ("ads_bind".to_string(), state.control.ads_bind.clone()),
        ("joystick_enabled".to_string(), flag(state.control.joystick_enabled)),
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
    for profile in state.weapons.keys() {
        params.extend(hot_parameters_for_weapon(state, profile));
    }
    params
}

#[cfg(test)]
mod scoped_hot_parameter_tests {
    use super::*;
    use crate::app_state::WeaponSettings;

    #[test]
    fn weapon_hot_updates_are_scoped_to_the_changed_profile() {
        let mut state = SavedControlState::default();
        state.weapons.insert("SAR".to_string(), WeaponSettings {
            gas: true,
            auto_clicker: true,
            ..WeaponSettings::default()
        });
        let parameters = hot_parameters_for_weapon(&state, "SAR");
        assert_eq!(parameters.len(), 9);
        assert!(parameters.iter().all(|(key, _)| key.starts_with("w_SAR_")));
        assert!(parameters.iter().any(|(key, value)| key == "w_SAR_gas" && value == "1"));
        assert!(parameters.iter().any(|(key, value)| key == "w_SAR_clicker" && value == "1"));
        assert!(parameters.iter().any(|(key, value)| key == "w_SAR_burst_delay" && value == "1.43"));
        assert!(!parameters.iter().any(|(key, _)| key == "sensitivity"));
    }

    #[test]
    fn a_single_weapon_field_can_be_serialized_without_replaying_the_whole_profile() {
        let mut state = SavedControlState::default();
        state.weapons.insert("SAR".to_string(), WeaponSettings {
            gas: true,
            auto_clicker: true,
            hipfire_multiplier: 1.25,
            ..WeaponSettings::default()
        });

        let change = super::hot_parameter_for_weapon_field(&state, "SAR", "gas")
            .expect("gas is a supported hot field");
        assert_eq!(change, ("w_SAR_gas".to_string(), "1".to_string()));

        let delay = super::hot_parameter_for_weapon_field(&state, "SAR", "burst_delay")
            .expect("Burst delay is a supported hot field");
        assert_eq!(delay, ("w_SAR_burst_delay".to_string(), "1.43".to_string()));
    }

    #[test]
    fn profile_activation_queues_active_profile_and_its_module_state() {
        let mut controller = super::DeviceSyncController::new();
        let mut state = SavedControlState::default();
        state.weapons.insert("SAR".to_string(), WeaponSettings {
            gas: true,
            auto_clicker: true,
            hipfire_multiplier: 1.25,
            ..WeaponSettings::default()
        });

        controller.queue_profile_activation(ProtocolContext::Primary, &state, "SAR", true);
        let queued = controller.pending_hot_parameters();
        assert_eq!(queued.first().map(|change| change.key.as_str()), Some("active_weapon"));
        assert!(queued.iter().any(|change| change.key == "w_SAR_gas" && change.value == "1"));
        assert!(queued.iter().any(|change| change.key == "w_SAR_clicker" && change.value == "1"));
        assert!(queued.iter().any(|change| change.key == "w_SAR_hipfire" && change.value == "1.25"));
    }

    #[test]
    fn prototype_fire_mode_is_serialized_as_a_controller_mode_and_burst_bit() {
        let mut state = SavedControlState::default();
        state.weapons.insert("PROTOTYPE 17".to_string(), WeaponSettings {
            fire_mode: "Semi-auto".to_string(),
            burst: true, // the explicit mode must win over a stale legacy bit
            ..WeaponSettings::default()
        });

        let parameters = hot_parameters_for_weapon(&state, "PROTOTYPE 17");
        assert!(parameters.iter().any(|(key, value)| key == "w_PROTOTYPE_17_firemode" && value == "Semi-auto"));
        assert!(parameters.iter().any(|(key, value)| key == "w_PROTOTYPE_17_burst" && value == "0"));

        let change = hot_parameter_for_weapon_field(&state, "PROTOTYPE 17", "firemode")
            .expect("Prototype 17 mode is a supported hot field");
        assert_eq!(change, ("w_PROTOTYPE_17_firemode".to_string(), "Semi-auto".to_string()));
    }

    #[test]
    fn prototype_burst_queue_delay_is_a_persisted_hot_parameter() {
        let mut state = SavedControlState::default();
        state.weapons.insert("PROTOTYPE 17".to_string(), WeaponSettings {
            fire_mode: "Burst (3)".to_string(),
            burst: true,
            burst_delay_multiplier: 0.72,
            ..WeaponSettings::default()
        });

        let change = hot_parameter_for_weapon_field(&state, "PROTOTYPE 17", "burst_delay")
            .expect("Prototype 17 Burst queue delay is a supported hot field");
        assert_eq!(change, ("w_PROTOTYPE_17_burst_delay".to_string(), "0.72".to_string()));
    }
}

fn controller_profile_firmware(current: Option<Vec<u8>>) -> Result<Vec<u8>, String> {
    if let Some(bytes) = current {
        return Ok(bytes);
    }
    ProfileFirmware::parse(DEFAULT_PROFILE_FIRMWARE)
        .map_err(|error| format!("Bundled PMFW package is invalid: {error}"))?;
    Ok(DEFAULT_PROFILE_FIRMWARE.to_vec())
}

/// Return the checked-in Rust catalog for a context restore when the
/// controller has no usable PMFW archive. This is compile-time data, not a
/// desktop-side settings store; the controller remains the runtime authority
/// after the package is restored.
pub(crate) fn bundled_profile_firmware() -> Vec<u8> {
    controller_profile_firmware(None).expect("checked-in PMFW must remain valid")
}
