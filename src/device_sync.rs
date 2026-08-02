use std::sync::mpsc::{self, Receiver, TryRecvError};
use std::time::{Duration, Instant};

use crate::app_state::SavedControlState;
use crate::device_state::{DeviceArchive, RestoredState};
use crate::port_bus::{DeviceCapabilities, SharedBus};

const EXPORT_DEBOUNCE: Duration = Duration::from_millis(300);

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
    Restored(RestoredState),
    Uploaded {
        revision: u64,
        initial: bool,
        bytes: usize,
        free_bytes: u64,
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
        }
    }

    pub fn status(&self) -> &str {
        &self.status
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
        }
    }

    pub fn on_disconnected(&mut self) {
        self.pending_export_at = None;
        self.status = if self.revisions.needs_upload() {
            "DEVICE STATE · CONNECT TO SAVE".to_string()
        } else {
            "DEVICE STATE · TEMPORARY SESSION".to_string()
        };
    }

    pub fn begin_connection_sync(&mut self, bus: SharedBus, control_state: SavedControlState) {
        if self.running {
            return;
        }

        self.running = true;
        self.pending_export_at = None;
        self.status = "DEVICE STATE · CHECKING CONTROLLER".to_string();
        let (sender, receiver) = mpsc::channel();
        self.receiver = Some(receiver);
        let revision = self.revisions.begin_upload();
        std::thread::spawn(move || {
            let result = {
                let mut interface = bus.lock();
                match interface.device_capabilities() {
                    Ok(capabilities) => match choose_connection_action(capabilities) {
                        ConnectionAction::Restore => match interface.load_device_archive() {
                            Ok(Some(bytes)) => match DeviceArchive::restore_to_runtime(&bytes) {
                                Ok(restored) => DeviceSyncResult::Restored(restored),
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
                        },
                        ConnectionAction::FirstUpload => match DeviceArchive::from_session(&control_state) {
                            Ok(archive) => match interface.save_device_archive(&archive) {
                                Ok(saved_capabilities) => DeviceSyncResult::Uploaded {
                                    revision,
                                    initial: true,
                                    bytes: archive.len(),
                                    free_bytes: saved_capabilities.free_bytes,
                                },
                                Err(error) => DeviceSyncResult::Failed {
                                    revision: Some(revision),
                                    error,
                                },
                            },
                            Err(error) => DeviceSyncResult::Failed {
                                revision: Some(revision),
                                error,
                            },
                        },
                    },
                    Err(error) => DeviceSyncResult::Failed {
                        revision: None,
                        error,
                    },
                }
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
            DeviceSyncResult::Restored(_) => {
                self.revisions.reset_to_device();
                self.status = "DEVICE STATE · RESTORED FROM CONTROLLER".to_string();
            }
            DeviceSyncResult::Uploaded {
                revision,
                initial,
                bytes,
                free_bytes,
            } => {
                self.revisions.complete_upload(*revision);
                self.status = format!(
                    "DEVICE STATE · {} {} B / {} B FREE",
                    if *initial { "INITIALIZED" } else { "SAVED" },
                    bytes,
                    free_bytes.saturating_sub(*bytes as u64),
                );
            }
            DeviceSyncResult::Failed { revision, error } => {
                self.status = match revision {
                    Some(revision) => format!("DEVICE STATE · SAVE {revision} FAILED: {error}"),
                    None => format!("DEVICE STATE · ERROR: {error}"),
                };
            }
        }
        Some(result)
    }

    pub fn begin_pending_export(&mut self, bus: SharedBus, control_state: SavedControlState, connected: bool) {
        if self.running || !connected || !self.revisions.needs_upload() {
            return;
        }
        let Some(when) = self.pending_export_at else { return; };
        if Instant::now() < when {
            return;
        }

        self.running = true;
        self.pending_export_at = None;
        self.status = "DEVICE STATE · SAVING".to_string();
        let (sender, receiver) = mpsc::channel();
        self.receiver = Some(receiver);
        let revision = self.revisions.begin_upload();
        std::thread::spawn(move || {
            let result = match DeviceArchive::from_session(&control_state) {
                Ok(archive) => {
                    let bytes = archive.len();
                    match bus.lock().save_device_archive(&archive) {
                        Ok(capabilities) => DeviceSyncResult::Uploaded {
                            revision,
                            initial: false,
                            bytes,
                            free_bytes: capabilities.free_bytes,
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
            };
            let _ = sender.send(result);
        });
    }
}

#[cfg(test)]
mod tests {
    use crate::device_sync::{choose_connection_action, ConnectionAction, RevisionState};
    use crate::port_bus::DeviceCapabilities;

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
}
