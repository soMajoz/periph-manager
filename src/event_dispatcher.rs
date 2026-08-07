use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::mem::size_of;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, OnceLock};
use std::thread;

use windows::core::w;
use windows::Win32::Devices::HumanInterfaceDevice::{
    HidP_GetUsagesEx, HidP_Input, HIDP_STATUS_SUCCESS, PHIDP_PREPARSED_DATA, USAGE_AND_PAGE,
};
use windows::Win32::Foundation::*;
use windows::Win32::UI::Input::{
    GetRawInputData, GetRawInputDeviceInfoW, GetRawInputDeviceList, RegisterRawInputDevices,
    HRAWINPUT, RAWINPUT, RAWINPUTDEVICE, RAWINPUTDEVICELIST, RAWINPUTHEADER, RID_DEVICE_INFO,
    RIDI_DEVICEINFO, RIDI_PREPARSEDDATA, RID_INPUT, RIDEV_DEVNOTIFY, RIDEV_INPUTSINK,
    RIM_TYPEHID, RIM_TYPEMOUSE,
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
static RAW_MOUSE_BUTTON_STATES: Lazy<Mutex<BTreeMap<usize, u32>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));
static HID_BUTTON_STATES: Lazy<Mutex<BTreeMap<usize, BTreeSet<String>>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));
static HID_PREPARSED_DATA: Lazy<Mutex<BTreeMap<usize, Vec<u8>>>> = Lazy::new(|| Mutex::new(BTreeMap::new()));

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
        let mouse_listener = SetWindowsHookExW(WH_MOUSE_LL, Some(pointer_callback), None, 0);
        let kbd_listener = SetWindowsHookExW(WH_KEYBOARD_LL, Some(keystroke_callback), None, 0);
        let raw_input_window = create_raw_mouse_input_window();

        let mut msg: MSG = std::mem::zeroed();
        while GetMessageW(&mut msg, None, 0, 0).as_bool() {
            if msg.message == WM_INPUT {
                process_raw_mouse_input(HRAWINPUT(msg.lParam.0 as *mut _));
            }
            if msg.message == WM_INPUT_DEVICE_CHANGE {
                if let Some(window) = raw_input_window {
                    let _ = register_raw_input_collections(window);
                    HID_BUTTON_STATES.lock().clear();
                    HID_PREPARSED_DATA.lock().clear();
                }
            }
            let _ = TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if let Ok(h) = mouse_listener {
            let _ = UnhookWindowsHookEx(h);
        }
        if let Ok(h) = kbd_listener {
            let _ = UnhookWindowsHookEx(h);
        }
    }

}

unsafe fn create_raw_mouse_input_window() -> Option<HWND> {
    let window = CreateWindowExW(
        WINDOW_EX_STYLE::default(),
        w!("STATIC"),
        w!("PeripheralManagerRawInput"),
        WINDOW_STYLE::default(),
        0,
        0,
        0,
        0,
        HWND_MESSAGE,
        HMENU::default(),
        HINSTANCE::default(),
        None,
    )
    .ok()?;

    register_raw_input_collections(window).ok()?;
    Some(window)
}

unsafe fn register_raw_input_collections(window: HWND) -> windows::core::Result<()> {
    let mut collection_count = 0;
    let result = GetRawInputDeviceList(
        None,
        &mut collection_count,
        size_of::<RAWINPUTDEVICELIST>() as u32,
    );
    if result == u32::MAX {
        return RegisterRawInputDevices(
            &[RAWINPUTDEVICE {
                usUsagePage: 0x01,
                usUsage: 0x02,
                dwFlags: RIDEV_INPUTSINK | RIDEV_DEVNOTIFY,
                hwndTarget: window,
            }],
            size_of::<RAWINPUTDEVICE>() as u32,
        );
    }

    let mut devices = vec![RAWINPUTDEVICELIST::default(); collection_count as usize];
    let actual_count = GetRawInputDeviceList(
        Some(devices.as_mut_ptr()),
        &mut collection_count,
        size_of::<RAWINPUTDEVICELIST>() as u32,
    );
    if actual_count == u32::MAX {
        return Ok(());
    }
    devices.truncate(actual_count as usize);

    let mut usage_collections = BTreeSet::from([(0x01_u16, 0x02_u16)]);
    for device in devices {
        if device.dwType != RIM_TYPEHID {
            continue;
        }
        let mut info = RID_DEVICE_INFO {
            cbSize: size_of::<RID_DEVICE_INFO>() as u32,
            ..Default::default()
        };
        let mut info_size = info.cbSize;
        if GetRawInputDeviceInfoW(
            device.hDevice,
            RIDI_DEVICEINFO,
            Some((&mut info as *mut RID_DEVICE_INFO).cast()),
            &mut info_size,
        ) == u32::MAX
        {
            continue;
        }
        let hid = info.Anonymous.hid;
        if hid.usUsagePage != 0 && hid.usUsage != 0 {
            usage_collections.insert((hid.usUsagePage, hid.usUsage));
        }
    }

    let registrations: Vec<RAWINPUTDEVICE> = usage_collections
        .into_iter()
        .map(|(usage_page, usage)| RAWINPUTDEVICE {
            usUsagePage: usage_page,
            usUsage: usage,
            dwFlags: RIDEV_INPUTSINK | RIDEV_DEVNOTIFY,
            hwndTarget: window,
        })
        .collect();
    RegisterRawInputDevices(&registrations, size_of::<RAWINPUTDEVICE>() as u32)
}

unsafe fn process_raw_mouse_input(handle: HRAWINPUT) {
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
    if raw.header.dwType == RIM_TYPEMOUSE.0 {
        let mouse = raw.data.mouse;
        let previous = RAW_MOUSE_BUTTON_STATES
            .lock()
            .insert(raw.header.hDevice.0 as usize, mouse.ulRawButtons)
            .unwrap_or(mouse.ulRawButtons);

        for (bind, pressed) in raw_mouse_button_transitions(previous, mouse.ulRawButtons) {
            dispatch_pointer_binding(&bind, pressed);
        }
    } else if raw.header.dwType == RIM_TYPEHID.0 {
        process_raw_hid_input(raw, buffer.len());
    }
}

unsafe fn process_raw_hid_input(raw: &RAWINPUT, raw_buffer_len: usize) {
    let hid = &raw.data.hid;
    let report_size = hid.dwSizeHid as usize;
    let report_count = hid.dwCount as usize;
    let reports_len = report_size.saturating_mul(report_count);
    let reports_start = hid.bRawData.as_ptr();
    let reports_start_address = reports_start as usize;
    let raw_end_address = (raw as *const RAWINPUT as usize).saturating_add(raw_buffer_len);
    if report_size == 0
        || report_count == 0
        || reports_start_address > raw_end_address
        || reports_len > raw_end_address - reports_start_address
    {
        return;
    }

    let Some(preparsed_data) = hid_preparsed_data(raw.header.hDevice) else {
        return;
    };
    for report_index in 0..report_count {
        let report = std::slice::from_raw_parts(
            reports_start.add(report_index * report_size),
            report_size,
        );
        let current = hid_pressed_bindings(&preparsed_data, report);
        let previous = HID_BUTTON_STATES
            .lock()
            .insert(raw.header.hDevice.0 as usize, current.clone())
            .unwrap_or_default();
        for (bind, pressed) in hid_button_transitions(&previous, current) {
            dispatch_pointer_binding(&bind, pressed);
        }
    }
}

unsafe fn hid_preparsed_data(device: HANDLE) -> Option<Vec<u8>> {
    let device_id = device.0 as usize;
    if let Some(cached) = HID_PREPARSED_DATA.lock().get(&device_id).cloned() {
        return Some(cached);
    }

    let mut byte_count = 0;
    if GetRawInputDeviceInfoW(device, RIDI_PREPARSEDDATA, None, &mut byte_count) == u32::MAX
        || byte_count == 0
    {
        return None;
    }
    let mut data = vec![0_u8; byte_count as usize];
    if GetRawInputDeviceInfoW(
        device,
        RIDI_PREPARSEDDATA,
        Some(data.as_mut_ptr().cast()),
        &mut byte_count,
    ) == u32::MAX
    {
        return None;
    }
    data.truncate(byte_count as usize);
    HID_PREPARSED_DATA.lock().insert(device_id, data.clone());
    Some(data)
}

unsafe fn hid_pressed_bindings(preparsed_data: &[u8], report: &[u8]) -> BTreeSet<String> {
    let mut usages = vec![USAGE_AND_PAGE::default(); 128];
    let mut usage_count = usages.len() as u32;
    let status = HidP_GetUsagesEx(
        HidP_Input,
        0,
        usages.as_mut_ptr(),
        &mut usage_count,
        PHIDP_PREPARSED_DATA(preparsed_data.as_ptr() as isize),
        report,
    );
    if status != HIDP_STATUS_SUCCESS {
        return BTreeSet::new();
    }
    usages
        .into_iter()
        .take(usage_count as usize)
        .filter_map(|usage| hid_button_label(usage.UsagePage, usage.Usage))
        .collect()
}

unsafe extern "system" fn pointer_callback(n_code: i32, w_param: WPARAM, l_param: LPARAM) -> LRESULT {
    if n_code >= 0 {
        let event_type = w_param.0 as u32;
        let p_struct = &*(l_param.0 as *const MSLLHOOKSTRUCT);

        let pointer_bind = match event_type {
            WM_LBUTTONDOWN => Some(("Mouse Left", true)),
            WM_LBUTTONUP => Some(("Mouse Left", false)),
            WM_RBUTTONDOWN => Some(("Mouse Right", true)),
            WM_RBUTTONUP => Some(("Mouse Right", false)),
            WM_MBUTTONDOWN => Some(("Mouse Middle", true)),
            WM_MBUTTONUP => Some(("Mouse Middle", false)),
            WM_XBUTTONDOWN => Some((if (p_struct.mouseData >> 16) == 1 { "Mouse 4" } else { "Mouse 5" }, true)),
            WM_XBUTTONUP => Some((if (p_struct.mouseData >> 16) == 1 { "Mouse 4" } else { "Mouse 5" }, false)),
            _ => None,
        };

        if let Some((bind, pressed)) = pointer_bind {
            if dispatch_pointer_binding(bind, pressed) {
                return LRESULT(1);
            }
        }

        match event_type {
            WM_MOUSEWHEEL => {
                if MACRO_EXECUTION_ENABLED.load(Ordering::Relaxed) && CYCLE_HELD.load(Ordering::Relaxed) {
                    // The ESP32 owns profile rotation.  The desktop only
                    // suppresses the wheel while the cycle bind is held; the
                    // physical wheel report is already visible to the chip.
                    return LRESULT(1);
                }
            }
            _ => {}
        }
    }
    CallNextHookEx(None, n_code, w_param, l_param)
}

fn dispatch_pointer_binding(bind: &str, pressed: bool) -> bool {
    if pressed && complete_bind_capture(bind) {
        // The press chooses the bind, but must continue through the normal
        // Windows input chain. Otherwise the next input message can be lost
        // while the low-level hook unwinds.
        return false;
    }
    if toggle_macro_execution(bind, pressed) {
        return false;
    }
    if !MACRO_EXECUTION_ENABLED.load(Ordering::Relaxed) {
        return false;
    }
    update_runtime_hold(bind, pressed);
    false
}

fn is_controller_keyboard_bind(bind: &str) -> bool {
    if CONTROLLER_CONTEXT.load(Ordering::Acquire) == 1 {
        return APEX_BINDINGS.lock().contains_key(bind);
    }
    let controls = RUNTIME_CONTROLS.lock().clone();
    if [
        controls.crouch_bind.as_str(),
        controls.ads_bind.as_str(),
        controls.cycle_bind.as_str(),
        controls.macro_toggle_bind.as_str(),
    ]
    .contains(&bind)
    {
        return true;
    }
    PROFILE_BINDINGS.lock().values().any(|candidate| candidate == bind)
}

fn controller_keyboard_payload(bind: &str, pressed: bool) -> Option<String> {
    let state = if pressed { 1 } else { 0 };
    if CONTROLLER_CONTEXT.load(Ordering::Acquire) == 1 {
        let bind_id = APEX_BINDINGS.lock().get(bind).copied()?;
        Some(format!("K {bind_id} {state}"))
    } else {
        Some(format!("K {bind} {state}"))
    }
}

/// Keyboard state is not visible to the ESP32 through the mouse HID report.
/// Only forward keys that are actually assigned to controller actions. The
/// low-level hook must never perform HID I/O: it appends transitions to a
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

/// Low-level keyboard hooks repeat `WM_KEYDOWN` while a key is held.  The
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

unsafe extern "system" fn keystroke_callback(n_code: i32, w_param: WPARAM, l_param: LPARAM) -> LRESULT {
    if n_code >= 0 {
        let k_struct = &*(l_param.0 as *const KBDLLHOOKSTRUCT);
        let vk_val = k_struct.vkCode;
        let event_type = w_param.0 as u32;

        if let Some(bind) = bind_from_virtual_key(vk_val) {
            let pressed = event_type == WM_KEYDOWN || event_type == WM_SYSKEYDOWN;
            let released = event_type == WM_KEYUP || event_type == WM_SYSKEYUP;
            if pressed && complete_bind_capture(&bind) {
                // Capture is complete, but do not swallow the Windows input
                // message. The bound action is deliberately skipped here;
                // it becomes available on the following physical press.
                return CallNextHookEx(None, n_code, w_param, l_param);
            }
            if pressed || released {
                forward_keyboard_binding(&bind, pressed);
            }
            if toggle_macro_execution(&bind, pressed) {
                return CallNextHookEx(None, n_code, w_param, l_param);
            }
            if !MACRO_EXECUTION_ENABLED.load(Ordering::Relaxed) {
                return CallNextHookEx(None, n_code, w_param, l_param);
            }
            if pressed || released {
                update_runtime_hold(&bind, pressed);
            }
        }
    }
    CallNextHookEx(None, n_code, w_param, l_param)
}

fn raw_mouse_button_transitions(previous: u32, current: u32) -> Vec<(String, bool)> {
    let pressed = current & !previous;
    let released = previous & !current;
    let mut transitions = Vec::new();

    // Windows' low-level mouse hook exposes only XBUTTON1 and XBUTTON2.
    // Raw Input exposes the remaining state bits as Mouse 6 through Mouse 32.
    for button_index in 5..32 {
        let mask = 1_u32 << button_index;
        let label = format!("Mouse {}", button_index + 1);
        if pressed & mask != 0 {
            transitions.push((label.clone(), true));
        }
        if released & mask != 0 {
            transitions.push((label, false));
        }
    }

    transitions
}

fn hid_button_label(usage_page: u16, usage: u16) -> Option<String> {
    if usage == 0 {
        return None;
    }
    if usage_page == 0x09 {
        return Some(match usage {
            1 => "Mouse Left".to_string(),
            2 => "Mouse Right".to_string(),
            3 => "Mouse Middle".to_string(),
            4..=5 => format!("Mouse {usage}"),
            _ => format!("Mouse {usage}"),
        });
    }
    Some(format!("Mouse HID {usage_page:04X}:{usage:04X}"))
}

fn hid_button_transitions(
    previous: &BTreeSet<String>,
    current: BTreeSet<String>,
) -> Vec<(String, bool)> {
    let mut transitions = current
        .difference(previous)
        .cloned()
        .map(|bind| (bind, true))
        .collect::<Vec<_>>();
    transitions.extend(
        previous
            .difference(&current)
            .cloned()
            .map(|bind| (bind, false)),
    );
    transitions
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
    use windows::Win32::Foundation::{LPARAM, WPARAM};
    use windows::Win32::UI::WindowsAndMessaging::{KBDLLHOOKSTRUCT, WM_KEYDOWN};

    use super::{
        bind_from_virtual_key, hid_button_label, hid_button_transitions, keystroke_callback,
        keyboard_binding_transition, raw_mouse_button_transitions, controller_keyboard_payload,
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
        let mut event = KBDLLHOOKSTRUCT {
            vkCode: 0x74, // F5
            ..Default::default()
        };

        let hook_result = unsafe {
            keystroke_callback(
                0,
                WPARAM(WM_KEYDOWN as usize),
                LPARAM((&mut event as *mut KBDLLHOOKSTRUCT).cast::<()>() as isize),
            )
        };

        assert_eq!(hook_result.0, 0, "capturing a bind must not swallow the input message");
        assert_eq!(EventDispatcher::take_captured_bind(), Some("F5".to_string()));
    }

    #[test]
    fn escape_during_bind_capture_requests_clearing_the_current_bind() {
        let _guard = GLOBAL_INPUT_TEST_LOCK.lock().expect("test lock is available");
        let _ = EventDispatcher::take_captured_bind();
        EventDispatcher::begin_bind_capture();
        let mut event = KBDLLHOOKSTRUCT {
            vkCode: 0x1b, // Escape
            ..Default::default()
        };

        let hook_result = unsafe {
            keystroke_callback(
                0,
                WPARAM(WM_KEYDOWN as usize),
                LPARAM((&mut event as *mut KBDLLHOOKSTRUCT).cast::<()>() as isize),
            )
        };

        assert_eq!(hook_result.0, 0);
        assert_eq!(EventDispatcher::take_captured_bind(), Some("__clear__".to_string()));
    }

    #[test]
    fn keyboard_macro_toggle_keeps_the_key_in_the_windows_input_stream() {
        let _guard = GLOBAL_INPUT_TEST_LOCK.lock().expect("test lock is available");
        let mut controls = ControlSettings::default();
        controls.macro_toggle_bind = "F6".to_string();
        EventDispatcher::synchronize_runtime_controls(&controls);
        EventDispatcher::set_macro_execution_enabled(true);

        let mut event = KBDLLHOOKSTRUCT {
            vkCode: 0x75, // F6
            ..Default::default()
        };
        let hook_result = unsafe {
            keystroke_callback(
                0,
                WPARAM(WM_KEYDOWN as usize),
                LPARAM((&mut event as *mut KBDLLHOOKSTRUCT).cast::<()>() as isize),
            )
        };

        assert_eq!(hook_result.0, 0, "a macro-toggle bind must never block normal keyboard input");
        assert!(EventDispatcher::macro_execution_enabled(), "pause state is updated from the controller T snapshot");
        EventDispatcher::set_macro_execution_enabled(true);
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

    #[test]
    fn raw_mouse_state_exposes_buttons_six_and_higher() {
        assert_eq!(
            raw_mouse_button_transitions(0, 1 << 5),
            vec![("Mouse 6".to_string(), true)]
        );
        assert_eq!(
            raw_mouse_button_transitions(1 << 5, (1 << 5) | (1 << 7)),
            vec![("Mouse 8".to_string(), true)]
        );
        assert_eq!(
            raw_mouse_button_transitions(1 << 7, 0),
            vec![("Mouse 8".to_string(), false)]
        );
    }

    #[test]
    fn hid_reports_support_standard_and_vendor_mouse_buttons() {
        assert_eq!(hid_button_label(0x09, 6), Some("Mouse 6".to_string()));
        assert_eq!(hid_button_label(0xff00, 0x0012), Some("Mouse HID FF00:0012".to_string()));
        assert_eq!(
            hid_button_transitions(&Default::default(), ["Mouse HID FF00:0012".to_string()].into()),
            vec![("Mouse HID FF00:0012".to_string(), true)]
        );
    }

}
