use std::collections::{BTreeMap, VecDeque};
use std::mem::size_of;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, OnceLock};
use std::thread;

use windows::core::w;
use windows::Win32::Foundation::*;
use windows::Win32::UI::Input::{
    GetRawInputData, RegisterRawInputDevices, HRAWINPUT, RAWINPUT, RAWINPUTDEVICE,
    RAWINPUTHEADER, RID_INPUT, RIDEV_DEVNOTIFY, RIDEV_INPUTSINK, RIM_TYPEKEYBOARD,
};
use windows::Win32::UI::WindowsAndMessaging::*;
use once_cell::sync::Lazy;
use parking_lot::Mutex;

use crate::app_state::ControlSettings;
use crate::port_bus::SharedBus;

static CYCLE_HELD: AtomicBool = AtomicBool::new(false);
static MACRO_EXECUTION_ENABLED: AtomicBool = AtomicBool::new(true);
static CONTROLLER_CONTEXT: std::sync::atomic::AtomicU8 = std::sync::atomic::AtomicU8::new(0);
static PROFILE_BINDINGS: Lazy<Mutex<BTreeMap<String, String>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));
static APEX_BINDINGS: Lazy<Mutex<BTreeMap<String, u16>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));
static CAPTURED_BIND: Lazy<Mutex<Option<String>>> = Lazy::new(|| Mutex::new(None));
static CAPTURING_BIND: AtomicBool = AtomicBool::new(false);
static RUNTIME_CONTROLS: Lazy<Mutex<RuntimeControls>> = Lazy::new(|| Mutex::new(RuntimeControls::default()));
static KEYBOARD_BIND_STATES: Lazy<Mutex<BTreeMap<String, bool>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));

static KEYBOARD_FORWARDER: OnceLock<Arc<KeyboardForwarder>> = OnceLock::new();

#[derive(Clone)]
struct RuntimeControls {
    crouch_bind: String,
    ads_bind: String,
    cycle_bind: String,
    macro_toggle_bind: String,
}

impl Default for RuntimeControls {
    fn default() -> Self {
        Self {
            crouch_bind: "Left Ctrl".to_string(),
            ads_bind: "Mouse Right".to_string(),
            cycle_bind: "Left Alt".to_string(),
            macro_toggle_bind: "Unbound".to_string(),
        }
    }
}

struct KeyboardForwarder {
    pending: Mutex<VecDeque<(String, bool)>>,
    wake: parking_lot::Condvar,
    bus: SharedBus,
}

impl KeyboardForwarder {
    fn new(bus: SharedBus) -> Self {
        Self {
            pending: Mutex::new(VecDeque::new()),
            wake: parking_lot::Condvar::new(),
            bus,
        }
    }

    fn enqueue(&self, bind: &str, pressed: bool) {
        self.pending.lock().push_back((bind.to_string(), pressed));
        self.wake.notify_one();
    }

    fn run(self: Arc<Self>) {
        loop {
            let pending = {
                let mut pending = self.pending.lock();
                while pending.is_empty() {
                    self.wake.wait(&mut pending);
                }
                std::mem::take(&mut *pending)
            };

            for (bind, pressed) in pending {
                let Some(payload) = controller_keyboard_payload(&bind, pressed) else { continue; };
                let _ = self.bus.lock().transmit_packet(&payload);
            }
        }
    }
}

pub struct EventDispatcher;

impl EventDispatcher {
    pub fn launch_engine(_state: crate::vector_profiles::SharedState, bus: SharedBus) {
        let forwarder = Arc::new(KeyboardForwarder::new(bus));
        let _ = KEYBOARD_FORWARDER.set(forwarder.clone());
        thread::spawn(move || forwarder.run());

        thread::spawn(|| {
            unsafe {
                Self::message_monitor();
            }
        });
    }

    pub fn synchronize_profile_bindings(bindings: BTreeMap<String, String>) {
        *PROFILE_BINDINGS.lock() = bindings
            .into_iter()
            .filter(|(_, bind)| bind != "Unbound")
            .collect();
    }

    pub fn synchronize_runtime_controls(control: &ControlSettings) {
        *RUNTIME_CONTROLS.lock() = RuntimeControls {
            crouch_bind: control.crouch_bind.clone(),
            ads_bind: control.ads_bind.clone(),
            cycle_bind: control.profile_cycle_bind.clone(),
            macro_toggle_bind: control.macro_toggle_bind.clone(),
        };
    }

    pub fn set_protocol_context(context: crate::game_context::ProtocolContext) {
        CONTROLLER_CONTEXT.store(context.wire_id(), Ordering::Release);
        KEYBOARD_BIND_STATES.lock().clear();
    }

    pub fn synchronize_apex_bindings(bindings: BTreeMap<String, u16>) {
        *APEX_BINDINGS.lock() = bindings;
        KEYBOARD_BIND_STATES.lock().clear();
    }

    pub fn begin_bind_capture() {
        *CAPTURED_BIND.lock() = None;
        CAPTURING_BIND.store(true, Ordering::Relaxed);
    }

    pub fn macro_execution_enabled() -> bool {
        MACRO_EXECUTION_ENABLED.load(Ordering::Relaxed)
    }

    pub fn set_macro_execution_enabled(enabled: bool) {
        MACRO_EXECUTION_ENABLED.store(enabled, Ordering::Relaxed);
        if !enabled {
            clear_runtime_holds();
        }
    }

    pub fn take_captured_bind() -> Option<String> {
        CAPTURED_BIND.lock().take()
    }

    unsafe fn message_monitor() {
        // Keyboard actions are sourced exclusively from RAWINPUT.  The
        // desktop never installs a mouse hook: button and wheel state belongs
        // to the ESP32 host path and must not be duplicated or suppressed by
        // the PC application.
        let kbd_listener = SetWindowsHookExW(WH_KEYBOARD_LL, Some(keyboard_suppression_callback), None, 0);
        let _raw_input_window = create_raw_input_window();

        let mut msg: MSG = std::mem::zeroed();
        while GetMessageW(&mut msg, None, 0, 0).as_bool() {
            if msg.message == WM_INPUT {
                process_raw_input(HRAWINPUT(msg.lParam.0 as *mut _));
            }
            if msg.message == WM_INPUT_DEVICE_CHANGE {
                // Registration is process-wide and remains valid across
                // device arrival/removal. Re-registering from this message
                // callback emits another WM_INPUT_DEVICE_CHANGE notification
                // on Windows, creating a tight notification loop.
                KEYBOARD_BIND_STATES.lock().clear();
            }
            let _ = TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if let Ok(h) = kbd_listener {
            let _ = UnhookWindowsHookEx(h);
        }
    }
}

unsafe fn create_raw_input_window() -> Option<HWND> {
    let window = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        w!("STATIC"),
        w!("PeripheralManagerRawInput"),
        WS_POPUP,
        0,
        0,
        0,
        0,
        None,
        HMENU::default(),
        HINSTANCE::default(),
        None,
    )
    .ok()?;

    // A hidden top-level window is required for reliable RIDEV_INPUTSINK
    // delivery.  Message-only windows work for ordinary messages but can be
    // skipped by the keyboard raw-input path on some Windows builds.
    let _ = ShowWindow(window, SW_HIDE);

    register_raw_input_collections(window).ok()?;
    Some(window)
}

unsafe fn register_raw_input_collections(window: HWND) -> windows::core::Result<()> {
    RegisterRawInputDevices(
        &[RAWINPUTDEVICE {
            usUsagePage: 0x01,
            usUsage: 0x06,
            dwFlags: RIDEV_INPUTSINK | RIDEV_DEVNOTIFY,
            hwndTarget: window,
        }],
        size_of::<RAWINPUTDEVICE>() as u32,
    )
}

unsafe fn process_raw_input(handle: HRAWINPUT) {
    let mut byte_count = 0;
    if GetRawInputData(
        handle,
        RID_INPUT,
        None,
        &mut byte_count,
        size_of::<RAWINPUTHEADER>() as u32,
    ) == u32::MAX
        || byte_count < size_of::<RAWINPUT>() as u32
    {
        return;
    }

    let mut buffer = vec![0_u8; byte_count as usize];
    if GetRawInputData(
        handle,
        RID_INPUT,
        Some(buffer.as_mut_ptr().cast()),
        &mut byte_count,
        size_of::<RAWINPUTHEADER>() as u32,
    ) == u32::MAX
    {
        return;
    }

    let raw = &*(buffer.as_ptr().cast::<RAWINPUT>());
    if raw.header.dwType == RIM_TYPEKEYBOARD.0 {
        process_raw_keyboard_input(raw);
    }
}

unsafe fn process_raw_keyboard_input(raw: &RAWINPUT) {
    let keyboard = raw.data.keyboard;
    let Some((bind, pressed)) = raw_keyboard_transition(keyboard.VKey, keyboard.Flags) else {
        return;
    };
    process_keyboard_transition(&bind, pressed);
}

fn is_controller_keyboard_bind(bind: &str) -> bool {
    if CONTROLLER_CONTEXT.load(Ordering::Acquire) == 1 {
        return APEX_BINDINGS
            .lock()
            .keys()
            .any(|candidate| keyboard_bind_matches(bind, candidate));
    }
    let controls = RUNTIME_CONTROLS.lock().clone();
    if [
        controls.crouch_bind.as_str(),
        controls.ads_bind.as_str(),
        controls.cycle_bind.as_str(),
        controls.macro_toggle_bind.as_str(),
    ]
    .iter()
    .any(|candidate| keyboard_bind_matches(bind, candidate))
    {
        return true;
    }
    PROFILE_BINDINGS
        .lock()
        .values()
        .any(|candidate| keyboard_bind_matches(bind, candidate))
}

fn controller_keyboard_payload(bind: &str, pressed: bool) -> Option<String> {
    let state = if pressed { 1 } else { 0 };
    if CONTROLLER_CONTEXT.load(Ordering::Acquire) == 1 {
        let bind_id = APEX_BINDINGS
            .lock()
            .iter()
            .find(|(candidate, _)| keyboard_bind_matches(bind, candidate))
            .map(|(_, bind_id)| *bind_id)?;
        Some(format!("K {bind_id} {state}"))
    } else {
        Some(format!("K {bind} {state}"))
    }
}

fn keyboard_bind_matches(received: &str, configured: &str) -> bool {
    canonical_keyboard_bind(received) == canonical_keyboard_bind(configured)
}

fn canonical_keyboard_bind(bind: &str) -> String {
    let compact = bind
        .split_whitespace()
        .collect::<String>()
        .to_ascii_lowercase();
    match compact.as_str() {
        "leftctrl" | "leftcontrol" | "lctrl" => "leftctrl".to_string(),
        "rightctrl" | "rightcontrol" | "rctrl" => "rightctrl".to_string(),
        "leftalt" | "lalt" => "leftalt".to_string(),
        "rightalt" | "ralt" => "rightalt".to_string(),
        "leftshift" | "lshift" => "leftshift".to_string(),
        "rightshift" | "rshift" => "rightshift".to_string(),
        _ => compact,
    }
}

/// Keyboard state is not visible to the ESP32 through the mouse HID report.
/// Only forward keys that are actually assigned to controller actions. The
/// raw-input callback must never perform HID I/O: it appends transitions to a
/// FIFO queue while the worker owns the bus mutex. Press and release must not
/// be coalesced because the controller treats some bindings as edge-triggered.
fn forward_keyboard_binding(bind: &str, pressed: bool) {
    if !is_controller_keyboard_bind(bind) {
        return;
    }
    if !keyboard_binding_transition(bind, pressed) {
        return;
    }
    if let Some(forwarder) = KEYBOARD_FORWARDER.get() {
        forwarder.enqueue(bind, pressed);
    }
}

/// RAWINPUT can report repeated make codes while a key is held. The
/// controller consumes transitions, not repeats, so only forward an actual
/// edge and always allow the matching release edge through.
fn keyboard_binding_transition(bind: &str, pressed: bool) -> bool {
    let mut states = KEYBOARD_BIND_STATES.lock();
    match states.get(bind).copied() {
        Some(previous) if previous == pressed => false,
        _ => {
            states.insert(bind.to_string(), pressed);
            true
        }
    }
}

/// Convert a RAWKEYBOARD virtual-key/flags pair to one logical transition.
/// RAWINPUT delivers repeats as additional make codes; the shared edge map
/// below removes those repeats before any controller packet is queued.
fn raw_keyboard_transition(vkey: u16, flags: u16) -> Option<(String, bool)> {
    let bind = bind_from_virtual_key(vkey as u32)?;
    let pressed = (flags & RI_KEY_BREAK as u16) == 0;
    Some((bind, pressed))
}

fn process_keyboard_transition(bind: &str, pressed: bool) {
    if pressed && complete_bind_capture(bind) {
        // The capture consumes this edge for binding selection; the physical
        // key remains untouched because RAWINPUT is observational.
        return;
    }
    forward_keyboard_binding(bind, pressed);
    if toggle_macro_execution(bind, pressed) || !MACRO_EXECUTION_ENABLED.load(Ordering::Relaxed) {
        return;
    }
    update_runtime_hold(bind, pressed);
}

/// The low-level hook is deliberately not an input dispatcher.  It exists
/// only to prevent Windows' Caps Lock toggle when that key is assigned to a
/// controller action; RAWINPUT remains the sole source of controller edges.
unsafe extern "system" fn keyboard_suppression_callback(n_code: i32, w_param: WPARAM, l_param: LPARAM) -> LRESULT {
    if n_code >= 0 {
        let k_struct = &*(l_param.0 as *const KBDLLHOOKSTRUCT);
        let event_type = w_param.0 as u32;
        let keyboard_edge = matches!(event_type, WM_KEYDOWN | WM_SYSKEYDOWN | WM_KEYUP | WM_SYSKEYUP);
        if keyboard_edge
            && k_struct.vkCode == 0x14
            && is_controller_keyboard_bind("Caps Lock")
        {
            return LRESULT(1);
        }
    }
    CallNextHookEx(None, n_code, w_param, l_param)
}

fn complete_bind_capture(bind: &str) -> bool {
    if !CAPTURING_BIND.swap(false, Ordering::Relaxed) {
        return false;
    }
    *CAPTURED_BIND.lock() = Some(if bind == "Escape" { "__clear__" } else { bind }.to_string());
    true
}

fn update_runtime_hold(bind: &str, pressed: bool) {
    let controls = RUNTIME_CONTROLS.lock().clone();
    if controls.cycle_bind == bind {
        CYCLE_HELD.store(pressed, Ordering::Relaxed);
    }
}

fn toggle_macro_execution(bind: &str, pressed: bool) -> bool {
    let toggle_bind = RUNTIME_CONTROLS.lock().macro_toggle_bind.clone();
    if !pressed || toggle_bind == "Unbound" || toggle_bind != bind {
        return false;
    }
    // The ESP32 applies the toggle and reports the resulting state through
    // the subscribed runtime event; the desktop must not invent a second
    // pause authority.
    true
}

fn clear_runtime_holds() {
    CYCLE_HELD.store(false, Ordering::Relaxed);
}

fn bind_from_virtual_key(vk: u32) -> Option<String> {
    match vk {
        0x30..=0x39 | 0x41..=0x5A => char::from_u32(vk).map(|key| key.to_string()),
        0x70..=0x87 => Some(format!("F{}", vk - 0x6f)),
        0x08 => Some("Backspace".to_string()),
        0x09 => Some("Tab".to_string()),
        0x0d => Some("Enter".to_string()),
        0x13 => Some("Pause".to_string()),
        0x14 => Some("Caps Lock".to_string()),
        0x20 => Some("Space".to_string()),
        0x21 => Some("PageUp".to_string()),
        0x22 => Some("PageDown".to_string()),
        0x23 => Some("End".to_string()),
        0x24 => Some("Home".to_string()),
        0x25 => Some("Left".to_string()),
        0x26 => Some("Up".to_string()),
        0x27 => Some("Right".to_string()),
        0x28 => Some("Down".to_string()),
        0x2d => Some("Insert".to_string()),
        0x2e => Some("Delete".to_string()),
        0x1b => Some("Escape".to_string()),
        0x10 | 0xa0 => Some("Left Shift".to_string()),
        0xa1 => Some("Right Shift".to_string()),
        0x11 | 0xa2 => Some("Left Ctrl".to_string()),
        0xa3 => Some("Right Ctrl".to_string()),
        0x12 | 0xa4 => Some("Left Alt".to_string()),
        0xa5 => Some("Right Alt".to_string()),
        0x60..=0x69 => Some(format!("NumPad {}", vk - 0x60)),
        0x6a => Some("NumPad Multiply".to_string()),
        0x6b => Some("NumPad Add".to_string()),
        0x6d => Some("NumPad Subtract".to_string()),
        0x6e => Some("NumPad Decimal".to_string()),
        0x6f => Some("NumPad Divide".to_string()),
        0x90 => Some("Num Lock".to_string()),
        0x91 => Some("Scroll Lock".to_string()),
        0xba => Some("Semicolon".to_string()),
        0xbb => Some("Equals".to_string()),
        0xbc => Some("Comma".to_string()),
        0xbd => Some("Minus".to_string()),
        0xbe => Some("Period".to_string()),
        0xbf => Some("Slash".to_string()),
        0xc0 => Some("Backtick".to_string()),
        0xdb => Some("OpenBracket".to_string()),
        0xdc => Some("Backslash".to_string()),
        0xdd => Some("CloseBracket".to_string()),
        0xde => Some("Quote".to_string()),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use std::sync::{Arc, Mutex};
    use std::collections::BTreeMap;

    use crate::app_state::ControlSettings;
    use crate::port_bus::BusInterface;
    use super::{
        bind_from_virtual_key, keyboard_binding_transition, controller_keyboard_payload,
        keyboard_bind_matches, process_keyboard_transition, raw_keyboard_transition,
        EventDispatcher, KeyboardForwarder,
    };

    static GLOBAL_INPUT_TEST_LOCK: Mutex<()> = Mutex::new(());

    #[test]
    fn virtual_keys_match_the_labels_used_by_capture() {
        assert_eq!(bind_from_virtual_key(0x41), Some("A".to_string()));
        assert_eq!(bind_from_virtual_key(0x74), Some("F5".to_string()));
        assert_eq!(bind_from_virtual_key(0xa2), Some("Left Ctrl".to_string()));
        assert_eq!(bind_from_virtual_key(0x11), Some("Left Ctrl".to_string()));
    }

    #[test]
    fn virtual_keys_cover_navigation_and_punctuation_bindings() {
        assert_eq!(bind_from_virtual_key(0x25), Some("Left".to_string()));
        assert_eq!(bind_from_virtual_key(0x2e), Some("Delete".to_string()));
        assert_eq!(bind_from_virtual_key(0xbd), Some("Minus".to_string()));
    }

    #[test]
    fn keyboard_bind_capture_queues_the_bind_without_blocking_the_next_input_path() {
        let _guard = GLOBAL_INPUT_TEST_LOCK.lock().expect("test lock is available");
        let _ = EventDispatcher::take_captured_bind();
        EventDispatcher::begin_bind_capture();
        process_keyboard_transition("F5", true);
        assert_eq!(EventDispatcher::take_captured_bind(), Some("F5".to_string()));
    }

    #[test]
    fn escape_during_bind_capture_requests_clearing_the_current_bind() {
        let _guard = GLOBAL_INPUT_TEST_LOCK.lock().expect("test lock is available");
        let _ = EventDispatcher::take_captured_bind();
        EventDispatcher::begin_bind_capture();
        process_keyboard_transition("Escape", true);
        assert_eq!(EventDispatcher::take_captured_bind(), Some("__clear__".to_string()));
    }

    #[test]
    fn keyboard_macro_toggle_keeps_the_key_in_the_windows_input_stream() {
        let _guard = GLOBAL_INPUT_TEST_LOCK.lock().expect("test lock is available");
        let mut controls = ControlSettings::default();
        controls.macro_toggle_bind = "F6".to_string();
        EventDispatcher::synchronize_runtime_controls(&controls);
        EventDispatcher::set_macro_execution_enabled(true);

        process_keyboard_transition("F6", true);
        assert!(EventDispatcher::macro_execution_enabled(), "pause state is updated from the controller T snapshot");
        EventDispatcher::set_macro_execution_enabled(true);
    }

    #[test]
    fn raw_keyboard_edges_map_capslock_to_controller_transition() {
        assert_eq!(
            raw_keyboard_transition(0x14, 0),
            Some(("Caps Lock".to_string(), true)),
        );
        assert_eq!(
            raw_keyboard_transition(0x14, 1),
            Some(("Caps Lock".to_string(), false)),
        );
    }

    #[test]
    fn keyboard_bind_aliases_are_forwarded_as_the_same_controller_key() {
        assert!(keyboard_bind_matches("Left Ctrl", "Left Control"));
        assert!(keyboard_bind_matches("LCtrl", "Left Ctrl"));
        assert!(keyboard_bind_matches("Right Alt", "RAlt"));
        assert!(!keyboard_bind_matches("Left Ctrl", "Right Ctrl"));
    }

    #[test]
    fn apex_keyboard_edges_use_neutral_numeric_bind_ids() {
        let _guard = GLOBAL_INPUT_TEST_LOCK.lock().unwrap();
        EventDispatcher::set_protocol_context(crate::game_context::ProtocolContext::Secondary);
        EventDispatcher::synchronize_apex_bindings(BTreeMap::from([("E".to_string(), 6)]));
        assert_eq!(controller_keyboard_payload("E", true).as_deref(), Some("K 6 1"));
        assert_eq!(controller_keyboard_payload("E", false).as_deref(), Some("K 6 0"));
        assert!(controller_keyboard_payload("F", true).is_none());
        EventDispatcher::set_protocol_context(crate::game_context::ProtocolContext::Primary);
    }

    #[test]
    fn queued_macro_toggle_preserves_press_and_release_while_worker_is_busy() {
        let bus = Arc::new(parking_lot::Mutex::new(BusInterface::create_instance()));
        let forwarder = KeyboardForwarder::new(bus);

        forwarder.enqueue("F6", true);
        forwarder.enqueue("F6", false);

        let queued = forwarder
            .pending
            .lock()
            .iter()
            .map(|(bind, pressed)| (bind.clone(), *pressed))
            .collect::<Vec<_>>();
        assert_eq!(queued, vec![("F6".to_string(), true), ("F6".to_string(), false)]);
    }

    #[test]
    fn repeated_keyboard_down_is_filtered_to_one_press_and_one_release() {
        let _guard = GLOBAL_INPUT_TEST_LOCK.lock().expect("test lock is available");
        let bind = "Left Ctrl";
        // Start from the released edge in case another input test used this
        // process-global binding before this test.
        let _ = keyboard_binding_transition(bind, false);
        assert!(keyboard_binding_transition(bind, true));
        assert!(!keyboard_binding_transition(bind, true));
        assert!(!keyboard_binding_transition(bind, true));
        assert!(keyboard_binding_transition(bind, false));
        assert!(!keyboard_binding_transition(bind, false));
    }

}
