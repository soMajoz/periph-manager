use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::OnceLock;
use std::thread;

use once_cell::sync::Lazy;
use parking_lot::Mutex;

use crate::port_bus::SharedBus;

static MACRO_EXECUTION_ENABLED: AtomicBool = AtomicBool::new(true);
static NEXT_CAPTURE_TOKEN: AtomicU32 = AtomicU32::new(1);
static ACTIVE_CAPTURE_TOKEN: AtomicU32 = AtomicU32::new(0);
static CAPTURED_BIND: Lazy<Mutex<Option<String>>> = Lazy::new(|| Mutex::new(None));
static CAPTURE_ERROR: Lazy<Mutex<Option<String>>> = Lazy::new(|| Mutex::new(None));
static CONTROLLER_BUS: OnceLock<SharedBus> = OnceLock::new();

/// Coordinates controller-owned physical-key capture with the UI.
///
/// Keyboard and mouse state is deliberately not observed on Windows. The
/// ESP32-S3 sees the physical HID devices attached to its hub, applies runtime
/// bindings locally and emits a tokenized capture event only while a client
/// has armed capture.
pub struct EventDispatcher;

impl EventDispatcher {
    pub fn launch_engine(_state: crate::vector_profiles::SharedState, bus: SharedBus) {
        let _ = CONTROLLER_BUS.set(bus);
    }

    pub fn begin_bind_capture() -> Result<u32, String> {
        let bus = CONTROLLER_BUS
            .get()
            .cloned()
            .ok_or_else(|| "Controller communication is not initialized.".to_string())?;
        let token = next_nonzero_token();
        *CAPTURED_BIND.lock() = None;
        *CAPTURE_ERROR.lock() = None;
        ACTIVE_CAPTURE_TOKEN.store(token, Ordering::Release);

        thread::spawn(move || {
            let result = bus.lock().begin_bind_capture(token);
            if let Err(error) = result {
                if ACTIVE_CAPTURE_TOKEN
                    .compare_exchange(token, 0, Ordering::AcqRel, Ordering::Acquire)
                    .is_ok()
                {
                    *CAPTURE_ERROR.lock() = Some(error);
                }
            }
        });
        Ok(token)
    }

    pub fn accept_bind_capture(token: u32, label: String) {
        if token == 0 || label.is_empty() {
            return;
        }
        if ACTIVE_CAPTURE_TOKEN
            .compare_exchange(token, 0, Ordering::AcqRel, Ordering::Acquire)
            .is_ok()
        {
            *CAPTURED_BIND.lock() = Some(label);
            *CAPTURE_ERROR.lock() = None;
        }
    }

    pub fn cancel_bind_capture() {
        ACTIVE_CAPTURE_TOKEN.store(0, Ordering::Release);
        *CAPTURED_BIND.lock() = None;
        *CAPTURE_ERROR.lock() = None;
        let Some(bus) = CONTROLLER_BUS.get().cloned() else { return };
        thread::spawn(move || {
            let _ = bus.lock().cancel_bind_capture();
        });
    }

    pub fn take_captured_bind() -> Option<String> {
        CAPTURED_BIND.lock().take()
    }

    pub fn take_capture_error() -> Option<String> {
        CAPTURE_ERROR.lock().take()
    }

    pub fn macro_execution_enabled() -> bool {
        MACRO_EXECUTION_ENABLED.load(Ordering::Acquire)
    }

    pub fn set_macro_execution_enabled(enabled: bool) {
        MACRO_EXECUTION_ENABLED.store(enabled, Ordering::Release);
    }
}

fn next_nonzero_token() -> u32 {
    loop {
        let token = NEXT_CAPTURE_TOKEN.fetch_add(1, Ordering::Relaxed);
        if token != 0 {
            return token;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn capture_result_is_accepted_only_for_the_active_token() {
        *CAPTURED_BIND.lock() = None;
        ACTIVE_CAPTURE_TOKEN.store(77, Ordering::Release);
        EventDispatcher::accept_bind_capture(76, "F5".to_string());
        assert_eq!(EventDispatcher::take_captured_bind(), None);
        EventDispatcher::accept_bind_capture(77, "Caps Lock".to_string());
        assert_eq!(EventDispatcher::take_captured_bind(), Some("Caps Lock".to_string()));
        assert_eq!(ACTIVE_CAPTURE_TOKEN.load(Ordering::Acquire), 0);
    }
}
