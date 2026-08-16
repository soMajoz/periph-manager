use std::io::{ErrorKind, Read, Write};
use std::collections::{BTreeMap, VecDeque};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, Sender};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::thread::JoinHandle;
use std::time::{Duration, Instant};
use base64::engine::general_purpose::STANDARD as BASE64_STANDARD;
use base64::Engine;
use hidapi::{HidApi, HidDevice};
use parking_lot::Mutex;
use serialport::{SerialPort, SerialPortType};

use crate::profile_firmware::ProfileFirmware;
use crate::game_context::{GameId, InputMode, ProtocolContext};
use crate::controller_events::{
    bind_capture_cancel_command, bind_capture_start_command, event_ack_command,
    gamepad_capture_start_command, parse_event_line, subscribe_command, ControllerEvent,
    EventCursor, EventSequenceTracker, SequenceObservation, OP_GAMEPAD_MAPPING_MUTATE,
    OP_GAMEPAD_MAPPING_QUERY,
};
use crate::console_log::{ConsoleKind, ConsoleLog, ConsoleSource};
use crate::gamepad_mapping::{
    decode_mapping_response, decode_mutation_ack, GamepadMappingModel,
    GamepadMappingSnapshot, GamepadMutation, MappingConfirmation, TargetId,
};

const PM1_CHUNK_RAW_BYTES: usize = 180;
const PM1_MAX_COMMAND_BYTES: usize = 512;
// Host diagnostics and full event snapshots legitimately exceed 512 bytes.
// The ESP/RP link fragments them, so the desktop must size the reassembly
// boundary to the controller's EVENT_LINE_MAX rather than to one HID burst.
const PM1_MAX_RESPONSE_BYTES: usize = 2_048;
const PM1_MAX_TRANSFER_BYTES: usize = 3_500_000;
const PM1_REPLY_TIMEOUT: Duration = Duration::from_secs(3);
const CONTEXT_EVENT_CONFIRM_TIMEOUT: Duration = Duration::from_millis(1500);
// MI_01's long vendor collection is Report ID 0x11: one report-ID byte plus
// the 19-byte interrupt payload declared by the RP2040 descriptor. Opening
// the short 0x10 collection or sending a 64-byte buffer makes Win32 reject
// HidD_SetOutputReport with ERROR_INVALID_PARAMETER (87).
const HID_REPORT_ID: u8 = 0x11;
const HID_REPORT_BYTES: usize = 20;
const HID_FRAGMENT_BYTES: usize = HID_REPORT_BYTES - 3;
const HID_FLAG_START: u8 = 0x80;
const HID_FLAG_END: u8 = 0x40;
const HID_RESET_FLAG: u8 = 0x80;

fn is_hidden_retryable_command(request: &str) -> bool {
    let command = request.trim_start();
    command == "Q"
        || command == "T"
        || command.starts_with("S ")
        || command.starts_with("RT ")
        || command.starts_with("RV ")
        || command.starts_with("ZD ")
        || command == "ZF"
        || command == OP_GAMEPAD_MAPPING_QUERY
}

pub fn format_context_command(context: ProtocolContext) -> String {
    format!("RT {}", context.wire_id())
}

pub fn parse_parameter_key(key: &str) -> Result<(ProtocolContext, u16), String> {
    let Some((context, field)) = key.strip_prefix('c').and_then(|key| key.split_once(".f")) else {
        return Err("Parameter key must use the neutral c<ctx>.f<id> form.".to_string());
    };
    let context = ProtocolContext::parse_wire_id(context)
        .ok_or_else(|| "Unknown neutral parameter context.".to_string())?;
    let field = field
        .parse::<u16>()
        .map_err(|_| "Neutral parameter field must be numeric.".to_string())?;
    Ok((context, field))
}

fn is_rp2040_hidden_bridge(device: &hidapi::DeviceInfo) -> bool {
    matches!(
        (device.vendor_id(), device.product_id()),
        (0xCAFE, 0x4001) | (0x046D, 0xC08B)
    ) && device.usage_page() == 0xFF00
        // Usage 2 is the long 19-byte MI_01 collection. Usage 1 is the
        // six-byte legacy collection and cannot carry PM1 fragments.
        && device.usage() == 0x0002
        && crate::buffer_norm::is_target_rp2040_bridge(device.serial_number())
}

enum ControllerTransport {
    Rp2040Hid(HidDevice),
    DirectEsp32(Box<dyn SerialPort>),
}

enum ReaderTransport {
    Rp2040Hid(HidDevice),
    DirectEsp32(Box<dyn SerialPort>),
}

enum TransportLine {
    Line(String),
    Error(String),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DeviceCapabilities {
    pub total_bytes: u64,
    pub free_bytes: u64,
    pub active_length: u64,
    pub active_crc32: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ControllerRuntimeStatus {
    pub game: Option<GameId>,
    pub input_mode: Option<InputMode>,
    pub macro_enabled: bool,
    pub streaming: bool,
    pub active_profile: String,
    pub crouching: bool,
    pub keyboard_crouch: bool,
    pub keyboard_ads: bool,
    pub kinematic_last_us: Option<u32>,
    pub kinematic_max_us: Option<u32>,
    pub kinematic_late_ticks: Option<u32>,
    pub kinematic_total_ticks: Option<u32>,
    pub randomization_prepare_last_us: Option<u32>,
    pub randomization_prepare_max_us: Option<u32>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ContextExpectation {
    Game(GameId),
    InputMode(InputMode),
}

impl ContextExpectation {
    fn matches_event(self, event: &ControllerEvent) -> bool {
        match self {
            Self::Game(game) => event_matches_context(event, Some(game), None),
            Self::InputMode(mode) => event_matches_context(event, None, Some(mode)),
        }
    }

    fn matches_runtime(self, runtime: &ControllerRuntimeStatus) -> bool {
        match self {
            Self::Game(game) => runtime.game == Some(game),
            Self::InputMode(mode) => runtime.input_mode == Some(mode),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DeviceSnapshot {
    pub game: Option<GameId>,
    pub input_mode: Option<InputMode>,
}

#[allow(dead_code)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct KinematicBenchmark {
    pub iterations: u32,
    pub total_us: u32,
    pub max_us: u32,
    pub over_budget: u32,
    pub prepare_512_us: u32,
    pub checksum: f32,
}

pub fn parse_pm1_caps(line: &str) -> Result<DeviceCapabilities, String> {
    let values: Vec<_> = line.split_whitespace().collect();
    if values.len() != 6 || values[0] != "PM1" || values[1] != "CAPS" {
        return Err(format!("Unexpected controller capability response: {line}"));
    }
    Ok(DeviceCapabilities {
        total_bytes: values[2].parse().map_err(|_| "Invalid controller storage size.".to_string())?,
        free_bytes: values[3].parse().map_err(|_| "Invalid controller free storage size.".to_string())?,
        active_length: values[4].parse().map_err(|_| "Invalid controller archive length.".to_string())?,
        active_crc32: values[5].parse().map_err(|_| "Invalid controller archive checksum.".to_string())?,
    })
}

pub fn check_capacity(bytes: u64, caps: DeviceCapabilities) -> Result<(), String> {
    if bytes > caps.free_bytes {
        return Err(format!("Controller storage is too small: archive needs {bytes} bytes, {} bytes are available.", caps.free_bytes));
    }
    Ok(())
}

fn clamp_transfer_progress(completed: usize, total: usize) -> (usize, usize) {
    (completed.min(total), total)
}

pub struct BusInterface {
    active_stream: Option<ControllerTransport>,
    device_path: String,
    abort: Arc<AtomicBool>,
    console_log: Option<ConsoleLog>,
    event_receiver: Option<Receiver<TransportLine>>,
    event_stop: Option<Arc<AtomicBool>>,
    event_thread: Option<JoinHandle<()>>,
    event_queue: VecDeque<ControllerEvent>,
    control_event_queue: VecDeque<ControllerEvent>,
    event_sequence: EventSequenceTracker,
    event_error: Option<String>,
    event_resync_required: bool,
    events_enabled: bool,
    authoritative_game: Option<GameId>,
    authoritative_input_mode: Option<InputMode>,
    gamepad_mapping: GamepadMappingModel,
}

#[derive(Clone)]
pub struct BusAbortHandle(Arc<AtomicBool>);

impl BusAbortHandle {
    pub fn request(&self) { self.0.store(true, Ordering::Release); }
    pub fn clear(&self) { self.0.store(false, Ordering::Release); }
    #[cfg(test)]
    pub fn is_requested(&self) -> bool { self.0.load(Ordering::Acquire) }
}

impl BusInterface {
    pub fn create_instance() -> Self {
        Self {
            active_stream: None,
            device_path: String::new(),
            abort: Arc::new(AtomicBool::new(false)),
            console_log: None,
            event_receiver: None,
            event_stop: None,
            event_thread: None,
            event_queue: VecDeque::new(),
            control_event_queue: VecDeque::new(),
            event_sequence: EventSequenceTracker::default(),
            event_error: None,
            event_resync_required: false,
            events_enabled: false,
            authoritative_game: None,
            authoritative_input_mode: None,
            gamepad_mapping: GamepadMappingModel::default(),
        }
    }

    pub fn set_console_log(&mut self, log: ConsoleLog) {
        self.console_log = Some(log);
    }

    fn console(&self, kind: ConsoleKind, text: impl Into<String>) {
        if let Some(log) = &self.console_log {
            let source = if matches!(self.active_stream, Some(ControllerTransport::Rp2040Hid(_))) {
                ConsoleSource::Hid
            } else {
                ConsoleSource::Serial
            };
            log.push(source, kind, text);
        }
    }

    pub fn abort_handle(&self) -> BusAbortHandle { BusAbortHandle(self.abort.clone()) }

    pub fn scan_controllers() -> Vec<String> {
        let mut usb_devices = Vec::new();
        let mut legacy_devices = Vec::new();

        if let Ok(api) = HidApi::new() {
            for device in api.device_list() {
                if is_rp2040_hidden_bridge(device) {
                    let serial_part = device.serial_number()
                        .map(|s| format!(" #{s}"))
                        .unwrap_or_default();
                    usb_devices.push(format!(
                        "HID:{:04x}:{:04x}{serial_part}",
                        device.vendor_id(),
                        device.product_id(),
                    ));
                }
            }
        }

        if let Ok(ports) = serialport::available_ports() {
            for p in ports {
                if p.port_name.to_uppercase() == "COM1" {
                    continue; // Skip static motherboard bus
                }
                match &p.port_type {
                    SerialPortType::UsbPort(info) => {
                        // Keep the hidden RP2040 bridge ahead of direct serial
                        // ports; COM11 remains available as a manual fallback.
                        if info.vid == 0x1A86 || info.vid == 0x303A || info.vid == 0x046D || info.vid == 0x2341 {
                            usb_devices.push(p.port_name.clone());
                        } else {
                            usb_devices.push(p.port_name.clone());
                        }
                    }
                    _ => {
                        legacy_devices.push(p.port_name.clone());
                    }
                }
            }
        }

        usb_devices.extend(legacy_devices);
        if usb_devices.is_empty() {
            usb_devices.push("COM11".to_string()); // Default target controller port
        }
        usb_devices
    }

    pub fn attach(&mut self, port: &str) -> Result<String, String> {
        self.console(ConsoleKind::Info, format!("attach requested: {port}"));
        // A new explicit attach starts a fresh transport generation.  Do this
        // before opening the port so an external disconnect request received
        // during the handshake is not accidentally cleared afterwards.
        self.abort.store(false, Ordering::Release);
        self.detach();
        if port.starts_with("HID:") || port.to_uppercase() == "RP2040_HID" {
            let api = HidApi::new().map_err(|error| format!("HID error: {error}"))?;
            for info in api.device_list() {
                if is_rp2040_hidden_bridge(info) {
                    let reader = info.open_device(&api)
                        .map_err(|error| format!("Could not open bridge: {error}"))?;
                    let device = api.open_path(info.path())
                        .map_err(|error| format!("Could not open bridge writer: {error}"))?;
                    // Start every HID session with the explicit MI_01 reset
                    // handshake. A zero-length probe is not a protocol
                    // frame and leaves stale RP2040/ESP32 UART fragments in
                    // the queue, which later appears as a sync timeout.
                    Self::hid_reset_link(&device)?;
                    self.active_stream = Some(ControllerTransport::Rp2040Hid(device));
                    self.device_path = port.to_string();
                    self.start_reader(ReaderTransport::Rp2040Hid(reader));
                    if let Err(error) = self.subscribe_events(None) {
                        self.console(ConsoleKind::Warn, format!("event mode unavailable: {error}"));
                    }
                    self.console(ConsoleKind::Info, format!("HID bridge synchronized: {port}"));
                    return Ok(format!("Controller synchronized on {port}"));
                }
            }
            let error = "Bridge device disconnected.".to_string();
            self.console(ConsoleKind::Error, error.clone());
            return Err(error);
        }
        match serialport::new(port, 115200)
            .timeout(Duration::from_millis(50))
            .open()
        {
            Ok(mut p) => {
                let _ = p.write_data_terminal_ready(false);
                let _ = p.write_request_to_send(false);
                // Opening COM11 toggles the ESP32 reset lines on many USB
                // bridges.  Its PMFW mount can take a little over one second;
                // clearing the input earlier leaves the tail of boot output
                // in front of the first PM1 frame and causes a false timeout.
                std::thread::sleep(Duration::from_millis(2000));
                let _ = p.clear(serialport::ClearBuffer::Input);
                let reader = p.try_clone().map_err(|error| format!("Could not clone serial reader: {error}"))?;
                self.active_stream = Some(ControllerTransport::DirectEsp32(p));
                self.device_path = port.to_string();
                self.start_reader(ReaderTransport::DirectEsp32(reader));
                if let Err(error) = self.subscribe_events(None) {
                    self.console(ConsoleKind::Warn, format!("event mode unavailable: {error}"));
                }
                self.console(ConsoleKind::Info, format!("serial synchronized: {port}"));
                Ok(format!("Controller synchronized on {}", port))
            }
            Err(e) => {
                let error = format!("Interface failure on {}: {}", port, e);
                self.console(ConsoleKind::Error, error.clone());
                Err(error)
            }
        }
    }

    pub fn detach(&mut self) {
        self.console(ConsoleKind::Info, "transport detached");
        self.stop_reader();
        self.active_stream = None;
        self.device_path.clear();
        self.event_queue.clear();
        self.control_event_queue.clear();
        self.event_error = None;
        self.event_sequence = EventSequenceTracker::default();
        self.event_resync_required = false;
        self.events_enabled = false;
        self.authoritative_game = None;
        self.authoritative_input_mode = None;
        self.gamepad_mapping.replace_session();
    }

    /// Releases persistent operating system handles to eliminate open-handle traces in kernel monitoring tables
    /// while preserving device coordinates for automatic transactional re-attachment upon next transmission.
    /// Note: COM port (DirectEsp32) handles remain open to avoid DTR/RTS assertions from triggering ESP32 hardware resets.
    pub fn release_os_handle(&mut self) {
        // An event-capable HID session owns a long-lived reader.  Dropping it
        // after every sync/profile transaction silently unsubscribes the
        // controller and forces the next UI frame through a reset/attach
        // handshake, which is the source of the apparent Apex timeouts and
        // stale pause/profile state.  Keep that session alive; only release a
        // legacy non-event handle where re-attachment is safe.
        if matches!(self.active_stream, Some(ControllerTransport::Rp2040Hid(_))) && !self.events_enabled {
            self.stop_reader();
            self.active_stream = None;
        }
    }

    pub fn is_active(&self) -> bool {
        self.active_stream.is_some() || !self.device_path.is_empty()
    }

    fn ensure_attached(&mut self) -> Result<(), String> {
        if self.active_stream.is_none() && !self.device_path.is_empty() {
            let path = self.device_path.clone();
            let _ = self.attach(&path);
        }
        if self.active_stream.is_some() {
            Ok(())
        } else {
            Err("Controller disconnected".to_string())
        }
    }

    pub fn transmit_packet(&mut self, payload: &str) -> Result<(), String> {
        let mut buf = payload.to_string();
        if !buf.ends_with('\n') && !buf.ends_with('\r') {
            buf.push('\n');
        }
        self.ensure_not_aborted()?;
        self.ensure_attached()?;
        self.console(ConsoleKind::Tx, buf.trim_end().to_string());
        match self.active_stream.as_mut() {
            Some(ControllerTransport::Rp2040Hid(device)) => {
                if let Err(error) = Self::hid_send_line(device, buf.as_bytes()) {
                    self.fail_transport(error.clone());
                    self.console(ConsoleKind::Error, error.clone());
                    return Err(error);
                }
                Ok(())
            }
            Some(ControllerTransport::DirectEsp32(stream)) => {
                if let Err(e) = stream.write_all(buf.as_bytes()) {
                    let error = format!("Stream fault: {}", e);
                    self.fail_transport(error.clone());
                    self.console(ConsoleKind::Error, error.clone());
                    return Err(error);
                }
                let _ = stream.flush();
                Ok(())
            }
            None => Err("Controller disconnected".to_string()),
        }
    }

    pub fn subscribe_events(&mut self, cursor: Option<EventCursor>) -> Result<(), String> {
        // A resubscribe is a synchronization boundary.  Drop frames queued
        // before the gap so the UI cannot apply stale runtime state after the
        // fresh snapshot arrives.  The queue is cleared both before and
        // after the request: a misbehaving bridge may deliver buffered event
        // fragments while SUBSCRIBE is in flight.
        let resyncing = self.event_resync_required;
        if resyncing {
            self.event_queue.clear();
        }
        let response = self.request_line_matching(&subscribe_command(cursor), |line| {
            line.starts_with("PM1 EVENTS READY") || line.starts_with("PM1 ERROR")
        })?;
        if response.starts_with("PM1 EVENTS READY") {
            if resyncing {
                self.event_queue.clear();
            }
            if let Some(cursor) = parse_event_ready_cursor(&response) {
                self.event_sequence.seed(cursor);
            }
            self.event_resync_required = false;
            self.events_enabled = true;
            self.console(ConsoleKind::Info, response);
            Ok(())
        } else {
            Err(format!("Controller rejected event subscription: {response}"))
        }
    }

    pub fn drain_events(&mut self) -> Vec<ControllerEvent> {
        self.drain_transport_lines();
        let mut events = Vec::with_capacity(self.control_event_queue.len() + self.event_queue.len());
        events.extend(self.control_event_queue.drain(..));
        events.extend(self.event_queue.drain(..));
        events
    }

    pub fn event_resync_required(&self) -> bool { self.event_resync_required }

    pub fn authoritative_snapshot(&mut self) -> Result<DeviceSnapshot, String> {
        self.drain_transport_lines();
        if self.authoritative_game.is_none() || self.authoritative_input_mode.is_none() {
            return Err("Controller has not emitted a complete context snapshot.".to_string());
        }
        Ok(DeviceSnapshot {
            game: self.authoritative_game,
            input_mode: self.authoritative_input_mode,
        })
    }

    fn start_reader(&mut self, transport: ReaderTransport) {
        self.stop_reader();
        let (sender, receiver) = mpsc::channel();
        let stop = Arc::new(AtomicBool::new(false));
        let stop_thread = stop.clone();
        let repaint = self.console_log.clone();
        let handle = std::thread::spawn(move || reader_loop(transport, stop_thread, sender, repaint));
        self.event_receiver = Some(receiver);
        self.event_stop = Some(stop);
        self.event_thread = Some(handle);
    }

    fn stop_reader(&mut self) {
        if let Some(stop) = self.event_stop.take() {
            stop.store(true, Ordering::Release);
        }
        if let Some(handle) = self.event_thread.take() {
            let _ = handle.join();
        }
        self.event_receiver = None;
    }

    fn fail_transport(&mut self, error: String) {
        self.stop_reader();
        self.active_stream = None;
        self.device_path.clear();
        self.event_error = Some(error);
        self.events_enabled = false;
        self.gamepad_mapping.replace_session();
    }

    pub fn device_capabilities(&mut self) -> Result<DeviceCapabilities, String> {
        parse_pm1_caps(&self.request_line_matching("Q", |line| line.starts_with("PM1 CAPS"))?)
    }

    /// Legacy/manual recovery command. Normal UI state arrives through the
    /// subscribed event stream and never calls this from its frame loop.
    #[allow(dead_code)]
    pub fn runtime_status(&mut self) -> Result<ControllerRuntimeStatus, String> {
        parse_runtime_status(&self.request_line_matching("T", |line| line.starts_with("PM1 RUNTIME"))?)
    }

    /// Runs the controller-side kinematic calculation without emitting HID
    /// movement. This is intentionally an explicit diagnostic command rather
    /// than part of the event/polling path.
    #[allow(dead_code)]
    pub fn kinematic_benchmark(&mut self, iterations: u32) -> Result<KinematicBenchmark, String> {
        parse_kinematic_benchmark(&self.request_line_matching(
            &format!("WK {iterations}"),
            |line| line.starts_with("PM1 KIN BENCH") || line.starts_with("PM1 ERROR"),
        )?)
    }

    pub fn set_hot_parameter(&mut self, key: &str, value: &str) -> Result<(), String> {
        if key.is_empty() || key.len() > 48 || value.len() > 512 || value.contains(['\r', '\n']) {
            return Err("Controller parameter is unsafe.".to_string());
        }
        let expected = format!("PM1 PARAM_OK {key}");
        let response = self.request_line_matching(&format!("S {key} {value}"), |line| {
            line == expected || line.starts_with("PM1 ERROR")
        })?;
        if response == expected {
            Ok(())
        } else {
            Err(format!("Controller rejected parameter {key}: {response}"))
        }
    }

    pub fn load_profile_firmware(&mut self) -> Result<Option<Vec<u8>>, String> {
        self.load_profile_firmware_with_progress(|_, _| {})
    }

    pub fn load_profile_firmware_with_progress<F: FnMut(usize, usize)>(
        &mut self,
        mut progress: F,
    ) -> Result<Option<Vec<u8>>, String> {
        let header = self.request_line("F")?;
        let Some((expected_length, expected_crc)) = parse_pmfw_data_header(&header)? else {
            return Ok(None);
        };
        let mut bytes = Vec::with_capacity(expected_length);
        progress(0, expected_length);
        loop {
            let line = self.read_response_line()?;
            if line == "PM1 FWEND" {
                break;
            }
            let encoded = line
                .strip_prefix("F ")
                .ok_or_else(|| format!("Unexpected profile firmware data line: {line}"))?;
            let chunk = BASE64_STANDARD
                .decode(encoded)
                .map_err(|_| "Controller sent invalid profile firmware data.".to_string())?;
            if bytes.len().saturating_add(chunk.len()) > expected_length {
                return Err("Profile firmware exceeds its announced length.".to_string());
            }
            bytes.extend_from_slice(&chunk);
            progress(clamp_transfer_progress(bytes.len(), expected_length).0, expected_length);
        }
        if bytes.len() != expected_length {
            return Err(format!(
                "Profile firmware length mismatch: expected {expected_length}, received {}.",
                bytes.len()
            ));
        }
        if crc32fast::hash(&bytes) != expected_crc {
            return Err("Profile firmware checksum mismatch.".to_string());
        }
        ProfileFirmware::parse(&bytes).map_err(|error| format!("Invalid profile firmware: {error}"))?;
        Ok(Some(bytes))
    }

    pub fn save_profile_firmware(&mut self, bytes: &[u8]) -> Result<(), String> {
        self.save_profile_firmware_with_progress(bytes, |_, _| {})
    }

    pub fn save_profile_firmware_with_progress<F: FnMut(usize, usize)>(
        &mut self,
        bytes: &[u8],
        mut progress: F,
    ) -> Result<(), String> {
        if bytes.is_empty() || bytes.len() > PM1_MAX_TRANSFER_BYTES {
            return Err("Profile firmware size is unsafe.".to_string());
        }
        ProfileFirmware::parse(bytes).map_err(|error| format!("Invalid profile firmware: {error}"))?;
        let checksum = crc32fast::hash(bytes);
        let ready = self.request_line(&format!("U {} {checksum}", bytes.len()))?;
        self.expect_prefix(&ready, "PM1 FW_READY")?;
        progress(0, bytes.len());
        let mut completed = 0;
        for chunk in bytes.chunks(PM1_CHUNK_RAW_BYTES) {
            let accepted = self.request_line(&format!("X {}", BASE64_STANDARD.encode(chunk)))?;
            self.expect_prefix(&accepted, "PM1 FW_NEXT")?;
            completed += chunk.len();
            progress(clamp_transfer_progress(completed, bytes.len()).0, bytes.len());
        }
        let saved = self.request_line("Y")?;
        let expected = format!("PM1 FW_SAVED {} {checksum}", bytes.len());
        if saved != expected {
            return Err(format!("Controller did not confirm profile firmware save: {saved}"));
        }
        Ok(())
    }

    #[allow(dead_code)]
    pub fn save_device_archive(&mut self, bytes: &[u8]) -> Result<DeviceCapabilities, String> {
        self.save_device_archive_with_progress(bytes, |_, _| {})
    }

    /// Selects the controller-owned context through an opaque wire opcode.
    pub fn set_active_context(&mut self, context: ProtocolContext) -> Result<(), String> {
        let game = match context {
            ProtocolContext::Primary => GameId::Rust,
            ProtocolContext::Secondary => GameId::Apex,
        };
        if self.authoritative_game == Some(game) && !self.event_resync_required {
            return Ok(());
        }
        // Consume and ACK every frame that predates this command, then remove
        // it from the UI queue. Otherwise a delayed Apex snapshot can be
        // applied immediately after a successful switch to Rust and make the
        // interface visibly roll back before the new metadata arrives.
        self.drain_transport_lines();
        self.event_queue.clear();
        let expected = format!("PM1 PARAM_OK ctx {}", context.wire_id());
        let response = self.request_line_matching(&format_context_command(context), |line| {
            line == expected || line.starts_with("PM1 ERROR")
        })?;
        if response == expected {
            if self.event_resync_required {
                self.subscribe_events(None)?;
            }
            self.confirm_context_with_runtime(
                ContextExpectation::Game(game),
                CONTEXT_EVENT_CONFIRM_TIMEOUT,
                |bus| bus.runtime_status(),
            )
        } else {
            Err(format!("Controller rejected context: {response}"))
        }
    }

    /// Writes a neutral numeric field scoped to a controller-owned context.
    pub fn begin_bind_capture(&mut self, token: u32) -> Result<(), String> {
        if token == 0 {
            return Err("Binding capture token must be nonzero.".to_string());
        }
        let expected = format!("PM1 ZD {token}");
        let response = self.request_line_matching(&bind_capture_start_command(token), |line| {
            line == expected || line.starts_with("PM1 ERROR")
        })?;
        if response == expected {
            Ok(())
        } else {
            Err(format!("Controller rejected binding capture: {response}"))
        }
    }

    pub fn gamepad_mapping_snapshot(&mut self) -> Result<GamepadMappingSnapshot, String> {
        let response = self.request_line_matching(OP_GAMEPAD_MAPPING_QUERY, |line| {
            line.starts_with("PM1 ZJ ") || line.starts_with("PM1 ERROR")
        })?;
        if response.starts_with("PM1 ERROR") {
            return Err(format!("Controller rejected gamepad mapping query: {response}"));
        }
        let snapshot = decode_mapping_response(&response)?;
        self.gamepad_mapping.accept_snapshot(snapshot.clone());
        Ok(snapshot)
    }

    pub fn confirmed_gamepad_mapping(&self) -> Option<&GamepadMappingSnapshot> {
        self.gamepad_mapping.confirmed()
    }

    pub fn gamepad_mapping_confirmation(&self) -> &MappingConfirmation {
        self.gamepad_mapping.confirmation()
    }

    pub fn gamepad_mapping_refresh_required(&self) -> bool {
        self.gamepad_mapping.needs_refresh()
    }

    pub fn mutate_gamepad_mapping(&mut self, mutation: GamepadMutation) -> Result<u32, String> {
        let expected_next = self.gamepad_mapping.begin_mutation(mutation.expected_revision)?;
        let response = match self.request_line_matching(&mutation.command(), |line| {
            line.split_whitespace().nth(1) == Some(OP_GAMEPAD_MAPPING_MUTATE)
                || line.starts_with("PM1 ERROR")
        }) {
            Ok(response) => response,
            Err(error) => {
                self.gamepad_mapping.transient_timeout();
                return Err(error);
            }
        };
        if response.starts_with("PM1 ERROR") {
            self.gamepad_mapping.reject_pending(response.clone());
            return Err(format!("Controller rejected gamepad mapping mutation: {response}"));
        }
        let acknowledged = match decode_mutation_ack(&response) {
            Ok(revision) => revision,
            Err(error) => {
                self.gamepad_mapping.reject_pending(error.clone());
                return Err(error);
            }
        };
        if acknowledged != expected_next {
            let error = format!(
                "Controller acknowledged gamepad mapping revision {acknowledged}, expected {expected_next}."
            );
            self.gamepad_mapping.reject_pending(error.clone());
            return Err(error);
        }
        self.wait_for_gamepad_mapping_revision(acknowledged, CONTEXT_EVENT_CONFIRM_TIMEOUT)?;
        Ok(acknowledged)
    }

    pub fn begin_gamepad_capture(&mut self, token: u32, target: TargetId) -> Result<(), String> {
        if token == 0 {
            return Err("Gamepad capture token must be nonzero.".to_string());
        }
        let expected = format!("PM1 ZD {token} {}", target.get());
        let response = self.request_line_matching(
            &gamepad_capture_start_command(token, target),
            |line| line == expected || line.starts_with("PM1 ERROR"),
        )?;
        if response == expected {
            Ok(())
        } else {
            Err(format!("Controller rejected gamepad capture: {response}"))
        }
    }

    pub fn cancel_bind_capture(&mut self) -> Result<(), String> {
        let response = self.request_line_matching(&bind_capture_cancel_command(), |line| {
            line == "PM1 ZF" || line.starts_with("PM1 ERROR")
        })?;
        if response == "PM1 ZF" {
            Ok(())
        } else {
            Err(format!("Controller rejected binding capture cancel: {response}"))
        }
    }

    fn wait_for_gamepad_mapping_revision(
        &mut self,
        revision: u32,
        timeout: Duration,
    ) -> Result<(), String> {
        let deadline = Instant::now() + timeout;
        loop {
            if self.gamepad_mapping.confirmed()
                .is_some_and(|snapshot| snapshot.revision == revision)
            {
                return Ok(());
            }
            if let Some(snapshot) = self.gamepad_mapping.confirmed() {
                if snapshot.revision != revision
                    && matches!(self.gamepad_mapping.confirmation(), MappingConfirmation::Rejected { .. })
                {
                    return Err(format!(
                        "Gamepad mapping revision {revision} was superseded by {}.",
                        snapshot.revision
                    ));
                }
            }
            if self.event_resync_required {
                self.subscribe_events(None)?;
                let snapshot = self.gamepad_mapping_snapshot()?;
                if snapshot.revision == revision {
                    return Ok(());
                }
                let error = format!(
                    "Gamepad mapping revision {revision} was superseded by {} during recovery.",
                    snapshot.revision
                );
                self.gamepad_mapping.reject_pending(error.clone());
                return Err(error);
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                self.gamepad_mapping.transient_timeout();
                return Err("Controller did not confirm the gamepad mapping in time.".to_string());
            }
            match self.receive_transport_line(remaining) {
                Ok(line) if line.starts_with("PM1 EVENT ") => self.accept_event_line(&line),
                Ok(line) if line.starts_with("PM1 ERROR") => {
                    self.gamepad_mapping.reject_pending(line.clone());
                    return Err(format!("Controller rejected gamepad mapping confirmation: {line}"));
                }
                Ok(_) => {}
                Err(error) if error == "Controller did not answer in time." => {
                    self.gamepad_mapping.transient_timeout();
                    return Err("Controller did not confirm the gamepad mapping in time.".to_string());
                }
                Err(error) => return Err(error),
            }
        }
    }

    pub fn set_input_mode(&mut self, mode: InputMode) -> Result<(), String> {
        if self.authoritative_input_mode == Some(mode) {
            return Ok(());
        }
        let expected = format!("PM1 PARAM_OK input_mode {}", mode.as_wire());
        let response = self.request_line_matching(&format!("RV {}", mode.as_wire()), |line| {
            line == expected || line.starts_with("PM1 ERROR")
        })?;
        if response != expected {
            return Err(format!("Controller rejected input mode: {response}"));
        }
        self.confirm_context_with_runtime(
            ContextExpectation::InputMode(mode),
            CONTEXT_EVENT_CONFIRM_TIMEOUT,
            |bus| bus.runtime_status(),
        )
    }

    fn confirm_context_with_runtime<F>(
        &mut self,
        expected: ContextExpectation,
        event_timeout: Duration,
        mut runtime_query: F,
    ) -> Result<(), String>
    where
        F: FnMut(&mut Self) -> Result<ControllerRuntimeStatus, String>,
    {
        let deadline = Instant::now() + event_timeout;
        loop {
            if let Some(index) = self
                .event_queue
                .iter()
                .position(|event| expected.matches_event(event))
            {
                self.event_queue.drain(..=index);
                match expected {
                    ContextExpectation::Game(game) => self.authoritative_game = Some(game),
                    ContextExpectation::InputMode(mode) => {
                        self.authoritative_input_mode = Some(mode)
                    }
                }
                return Ok(());
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                break;
            }
            match self.receive_transport_line(remaining) {
                Ok(line) if line.starts_with("PM1 EVENT ") => self.accept_event_line(&line),
                Ok(line) if line.starts_with("PM1 ERROR") => {
                    return Err(format!("Controller rejected context confirmation: {line}"));
                }
                Ok(_) => {}
                Err(error) if error == "Controller did not answer in time." => break,
                Err(error) => return Err(error),
            }
        }

        let runtime = runtime_query(self)?;
        if !expected.matches_runtime(&runtime) {
            return Err(match expected {
                ContextExpectation::Game(game) => format!(
                    "Controller runtime mismatch: requested {}, reported {}.",
                    game.as_wire(),
                    runtime.game.map(GameId::as_wire).unwrap_or("UNKNOWN"),
                ),
                ContextExpectation::InputMode(mode) => format!(
                    "Controller runtime mismatch: requested {}, reported {}.",
                    mode.as_wire(),
                    runtime
                        .input_mode
                        .map(InputMode::as_wire)
                        .unwrap_or("UNKNOWN"),
                ),
            });
        }
        self.authoritative_game = runtime.game.or(self.authoritative_game);
        self.authoritative_input_mode = runtime.input_mode.or(self.authoritative_input_mode);
        Ok(())
    }

    pub fn save_device_archive_with_progress<F: FnMut(usize, usize)>(
        &mut self,
        bytes: &[u8],
        progress: F,
    ) -> Result<DeviceCapabilities, String> {
        self.save_device_archive_with_progress_and_cancel(bytes, progress, || false)
    }

    pub fn save_device_archive_with_progress_and_cancel<F: FnMut(usize, usize), C: Fn() -> bool>(
        &mut self,
        bytes: &[u8],
        mut progress: F,
        cancelled: C,
    ) -> Result<DeviceCapabilities, String> {
        if cancelled() {
            return Err("Controller operation cancelled.".to_string());
        }
        let capabilities = self.device_capabilities()?;
        if cancelled() {
            return Err("Controller operation cancelled.".to_string());
        }
        check_capacity(bytes.len() as u64, capabilities)?;
        let checksum = crate::device_state::crc32(bytes);
        let ready = self.request_line_matching(&format!("W {} {checksum}", bytes.len()), |line| {
            line.starts_with("PM1 READY") || line.starts_with("PM1 ERROR")
        })?;
        self.expect_prefix(&ready, "PM1 READY")?;
        progress(0, bytes.len());
        let mut completed_bytes = 0;
        for chunk in bytes.chunks(PM1_CHUNK_RAW_BYTES) {
            if cancelled() {
                return Err("Controller operation cancelled.".to_string());
            }
            let accepted = self.request_line_matching(&format!("D {}", BASE64_STANDARD.encode(chunk)), |line| {
                line.starts_with("PM1 NEXT") || line.starts_with("PM1 ERROR")
            })?;
            self.expect_prefix(&accepted, "PM1 NEXT")?;
            completed_bytes += chunk.len();
            progress(clamp_transfer_progress(completed_bytes, bytes.len()).0, bytes.len());
        }
        if cancelled() {
            return Err("Controller operation cancelled.".to_string());
        }
        let completed = self.request_line_matching("E", |line| {
            line.starts_with("PM1 SAVED") || line.starts_with("PM1 ERROR")
        })?;
        let expected = format!("PM1 SAVED {} {checksum}", bytes.len());
        if completed != expected {
            return Err(format!("Controller did not confirm archive save: {completed}"));
        }
        Ok(capabilities)
    }

    #[allow(dead_code)]
    pub fn load_device_archive(&mut self) -> Result<Option<Vec<u8>>, String> {
        self.load_device_archive_with_progress(|_, _| {})
    }

    pub fn load_device_archive_with_progress<F: FnMut(usize, usize)>(
        &mut self,
        progress: F,
    ) -> Result<Option<Vec<u8>>, String> {
        self.load_device_archive_with_progress_and_cancel(progress, || false)
    }

    pub fn load_device_archive_with_progress_and_cancel<F: FnMut(usize, usize), C: Fn() -> bool>(
        &mut self,
        mut progress: F,
        cancelled: C,
    ) -> Result<Option<Vec<u8>>, String> {
        if cancelled() {
            return Err("Controller operation cancelled.".to_string());
        }
        let header = self.request_line_matching("G", |line| {
            line == "PM1 EMPTY" || line.starts_with("PM1 DATA") || line.starts_with("PM1 ERROR")
        })?;
        if header == "PM1 EMPTY" {
            return Ok(None);
        }
        let values: Vec<_> = header.split_whitespace().collect();
        if values.len() != 4 || values[0] != "PM1" || values[1] != "DATA" {
            return Err(format!("Unexpected controller archive response: {header}"));
        }
        let expected_length: usize = values[2].parse().map_err(|_| "Invalid controller archive length.".to_string())?;
        let expected_crc: u32 = values[3].parse().map_err(|_| "Invalid controller archive checksum.".to_string())?;
        let mut bytes = Vec::with_capacity(expected_length);
        progress(0, expected_length);
        loop {
            if cancelled() {
                return Err("Controller operation cancelled.".to_string());
            }
            let line = self.read_response_line()?;
            if line == "PM1 END" { break; }
            let encoded = line.strip_prefix("D ").ok_or_else(|| format!("Unexpected archive data line: {line}"))?;
            let chunk = BASE64_STANDARD.decode(encoded).map_err(|_| "Controller sent invalid archive data.".to_string())?;
            if bytes.len().saturating_add(chunk.len()) > expected_length {
                return Err("Controller archive exceeds its announced length.".to_string());
            }
            bytes.extend_from_slice(&chunk);
            progress(clamp_transfer_progress(bytes.len(), expected_length).0, expected_length);
        }
        if bytes.len() != expected_length {
            return Err(format!("Controller archive length mismatch: expected {expected_length}, received {}.", bytes.len()));
        }
        if crate::device_state::crc32(&bytes) != expected_crc {
            return Err("Controller archive checksum mismatch.".to_string());
        }
        Ok(Some(bytes))
    }

    fn request_line(&mut self, request: &str) -> Result<String, String> {
        self.ensure_not_aborted()?;
        self.transmit_packet(request)?;
        self.read_response_line()
    }

    fn request_line_matching<F: Fn(&str) -> bool>(
        &mut self,
        request: &str,
        matches: F,
    ) -> Result<String, String> {
        self.ensure_not_aborted()?;
        self.transmit_packet(request)?;
        let mut deadline = Instant::now() + Duration::from_secs(5);
        let mut recovered_hidden_session = false;
        loop {
            self.ensure_not_aborted()?;
            let line = match self.read_response_line() {
                Ok(line) => line,
                Err(error)
                    if !recovered_hidden_session
                        && error == "Controller did not answer in time."
                        && is_hidden_retryable_command(request) =>
                {
                    // A lost MI_01 ACK can leave the RP2040 waiting on one
                    // unsolicited event fragment while the ESP32 already
                    // has the command queued.  Re-establish the HID session
                    // once and retry only idempotent single-line commands;
                    // archive/PMFW chunk writes are deliberately excluded.
                    let path = self.device_path.clone();
                    self.console(ConsoleKind::Warn, "HID response timed out; resetting the event session and retrying the command");
                    self.attach(&path)?;
                    self.transmit_packet(request)?;
                    recovered_hidden_session = true;
                    deadline = Instant::now() + Duration::from_secs(5);
                    continue;
                }
                Err(error) => return Err(error),
            };
            if matches(&line) {
                return Ok(line);
            }
            if line.starts_with("PM1 ERROR") || Instant::now() >= deadline {
                return Ok(line);
            }
        }
    }

    pub fn load_hot_parameters(&mut self) -> Result<BTreeMap<String, String>, String> {
        let header = self.request_line_matching("L", |line| {
            line.starts_with("PM1 PARAMS") || line.starts_with("PM1 ERROR")
        })?;
        let expected = parse_hot_parameters_header(&header)?;
        let mut lines = Vec::with_capacity(expected);
        loop {
            let line = self.read_hot_parameter_line()?;
            if is_hot_parameter_end(&line) {
                break;
            }
            if line.starts_with("PM1 PARAMS") || line.starts_with("PM1 ERROR") {
                return Err(format!("Unexpected controller hot-parameter response: {line}"));
            }
            lines.push(line);
            if lines.len() > expected {
                return Err("Controller returned more hot parameters than announced.".to_string());
            }
        }
        if lines.len() != expected {
            return Err(format!(
                "Controller hot-parameter count mismatch: expected {expected}, received {}.",
                lines.len()
            ));
        }
        parse_hot_parameters_lines(&lines)
    }

    fn read_hot_parameter_line(&mut self) -> Result<String, String> {
        self.ensure_not_aborted()?;
        self.ensure_attached()?;
        let deadline = Instant::now() + Duration::from_secs(4);
        loop {
            self.ensure_not_aborted()?;
            if let Some(error) = self.event_error.take() {
                return Err(error);
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err("Controller did not answer in time.".to_string());
            }
            let line = self.receive_transport_line(remaining.min(PM1_REPLY_TIMEOUT))?;
            if line.starts_with("PM1 EVENT ") {
                self.accept_event_line(&line);
                continue;
            }
            self.console(ConsoleKind::Rx, line.clone());
            return Ok(line);
        }
    }

    fn ensure_not_aborted(&self) -> Result<(), String> {
        if self.abort.load(Ordering::Acquire) {
            Err("Controller operation cancelled.".to_string())
        } else {
            Ok(())
        }
    }

    fn expect_prefix(&self, line: &str, prefix: &str) -> Result<(), String> {
        if line.starts_with(prefix) {
            Ok(())
        } else {
            Err(format!("Unexpected controller reply: {line}"))
        }
    }

    fn read_response_line(&mut self) -> Result<String, String> {
        self.ensure_not_aborted()?;
        self.ensure_attached()?;
        let deadline = Instant::now() + Duration::from_secs(4);
        loop {
            self.ensure_not_aborted()?;
            if let Some(error) = self.event_error.take() {
                return Err(error);
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err("Controller did not answer in time.".to_string());
            }
            let line = self.receive_transport_line(remaining.min(PM1_REPLY_TIMEOUT))?;
            if line.starts_with("PM1 EVENT ") {
                self.accept_event_line(&line);
                continue;
            }
            let trimmed = line.trim_start();
            if trimmed.is_empty()
                || trimmed.starts_with('\x1b')
                || (trimmed.len() > 2 && trimmed.as_bytes()[1] == b' ' && trimmed.as_bytes()[2] == b'(' && matches!(trimmed.as_bytes()[0], b'I' | b'W' | b'E' | b'D' | b'V'))
                || (!trimmed.starts_with("PM1")
                    && !trimmed.starts_with("F ")
                    && !trimmed.starts_with("D ")
                    && !trimmed.starts_with("USBH STATUS"))
            {
                if Instant::now() >= deadline {
                    self.console(ConsoleKind::Rx, line.clone());
                    return Ok(line);
                }
                continue;
            }
            self.console(ConsoleKind::Rx, line.clone());
            return Ok(line);
        }
    }

    fn receive_transport_line(&mut self, timeout: Duration) -> Result<String, String> {
        let receiver = self.event_receiver.as_ref().ok_or_else(|| "Controller reader is not running".to_string())?;
        match receiver.recv_timeout(timeout) {
            Ok(TransportLine::Line(line)) => Ok(line),
            Ok(TransportLine::Error(error)) => Err(error),
            Err(RecvTimeoutError::Timeout) => Err("Controller did not answer in time.".to_string()),
            Err(RecvTimeoutError::Disconnected) => Err("Controller reader disconnected".to_string()),
        }
    }

    fn drain_transport_lines(&mut self) {
        loop {
            let item = self.event_receiver.as_ref().and_then(|receiver| receiver.try_recv().ok());
            let Some(item) = item else { break };
            match item {
                TransportLine::Line(line) if line.starts_with("PM1 EVENT ") => self.accept_event_line(&line),
                TransportLine::Line(line) => self.console(ConsoleKind::Rx, line),
                TransportLine::Error(error) => self.event_error = Some(error),
            }
        }
    }

    fn accept_event_line(&mut self, line: &str) {
        match parse_event_line(line) {
            Ok(event) => {
                let cursor = event.cursor();
                let control_event = matches!(
                    &event,
                    ControllerEvent::BindCapture(_) | ControllerEvent::GamepadCapture(_)
                );
                let observation = self.event_sequence.observe(cursor);
                // Once a gap or a reboot has been observed, no subsequent
                // unsolicited frame is authoritative until the opaque event
                // subscription command establishes a new synchronization boundary
                // returns a fresh READY cursor and snapshot.  We still ACK
                // every frame so the controller's bounded retry queue can
                // make progress, but keep stale data out of both the
                // authority mirror and UI event queue.
                if self.event_resync_required {
                    if control_event && !matches!(observation, SequenceObservation::Duplicate) {
                        self.control_event_queue.push_back(event);
                    }
                    let _ = self.transmit_packet(&event_ack_command(cursor));
                    return;
                }
                match observation {
                    SequenceObservation::Gap | SequenceObservation::BootChanged => {
                        let already_resyncing = self.event_resync_required;
                        self.event_resync_required = true;
                        // The frame that exposed the gap is not safe to
                        // apply.  Clear any earlier queued frames as they
                        // belong to the same incomplete stream.
                        self.event_queue.clear();
                        self.authoritative_game = None;
                        self.authoritative_input_mode = None;
                        self.gamepad_mapping.mark_event_gap();
                        if control_event {
                            // A tokenized capture result is self-contained and
                            // cannot be reconstructed by a state snapshot.
                            // Preserve it across the state-stream resync.
                            self.control_event_queue.push_back(event.clone());
                        }
                        if !already_resyncing {
                            self.console(ConsoleKind::Error, format!("event sequence gap at {}:{}", cursor.boot_id, cursor.sequence));
                        }
                    }
                    SequenceObservation::Duplicate => {}
                    SequenceObservation::First | SequenceObservation::Contiguous => {}
                }
                if !self.event_resync_required && !matches!(observation, SequenceObservation::Duplicate) {
                    if control_event {
                        self.control_event_queue.push_back(event);
                    } else {
                        match &event {
                        ControllerEvent::Runtime(runtime) => {
                            if runtime.game.is_some() {
                                self.authoritative_game = runtime.game;
                            }
                            if runtime.input_mode.is_some() {
                                self.authoritative_input_mode = runtime.input_mode;
                            }
                        }
                        ControllerEvent::ApexRuntime(event) => {
                            self.authoritative_game = Some(GameId::Apex);
                            if event.input_mode.is_some() {
                                self.authoritative_input_mode = event.input_mode;
                            }
                        }
                        ControllerEvent::Metadata { game, input_mode, .. } => {
                            if game.is_some() {
                                self.authoritative_game = *game;
                            }
                            if input_mode.is_some() {
                                self.authoritative_input_mode = *input_mode;
                            }
                        }
                        ControllerEvent::GamepadMapping(mapping) => {
                            self.gamepad_mapping.accept_snapshot(mapping.snapshot.clone());
                        }
                        _ => {}
                        }
                        self.event_queue.push_back(event);
                    }
                }
                let _ = self.transmit_packet(&event_ack_command(cursor));
            }
            Err(error) => {
                let detailed = format!("{error}: {line}");
                self.event_error = Some(detailed.clone());
                self.console(ConsoleKind::Error, detailed);
            }
        }
    }

    fn serial_read_line_with_timeout(stream: &mut Box<dyn SerialPort>, timeout: Duration, abort: &AtomicBool) -> Result<String, String> {
        let mut deadline = Instant::now() + timeout;
        let mut output = Vec::with_capacity(512); // PMFW lines can be large
        
        let mut in_log = false;
        let mut match_end = 0;
        let mut expect_newline = false;

        while Instant::now() < deadline {
            if abort.load(Ordering::Acquire) {
                return Err("Controller operation cancelled.".to_string());
            }
            let mut byte = [0_u8; 1];
            match stream.read(&mut byte) {
                Ok(1) => {
                    let b = byte[0];
                    deadline = Instant::now() + Duration::from_millis(500);

                    if expect_newline {
                        if b == b'\n' {
                            expect_newline = false;
                            continue;
                        } else if b != b'\r' {
                            expect_newline = false;
                            // Fall through to process normally
                        } else {
                            continue;
                        }
                    }

                    if in_log {
                        if b == b'\x1b' { match_end = 1; }
                        else if match_end == 1 && b == b'[' { match_end = 2; }
                        else if match_end == 2 && b == b'0' { match_end = 3; }
                        else if match_end == 3 && b == b'm' { 
                            match_end = 0; 
                            in_log = false; 
                            expect_newline = true; 
                        }
                        else { match_end = 0; }
                        continue;
                    }

                    if b == b'\x1b' {
                        in_log = true;
                        match_end = 1;
                        continue;
                    }

                    if b == b'\n' || b == b'\r' {
                        if !output.is_empty() {
                            return String::from_utf8(output)
                                .map_err(|_| "Controller sent a non-text response.".to_string());
                        }
                    } else {
                        if output.len() >= PM1_MAX_RESPONSE_BYTES {
                            return Err("Controller response is too long.".to_string());
                        }
                        output.push(b);
                    }
                }
                Ok(_) => {}
                Err(error) if matches!(error.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock) => {}
                Err(error) => return Err(format!("Controller read fault: {error}")),
            }
        }
        Err("Controller did not answer in time.".to_string())
    }

    fn hid_send_line(device: &HidDevice, bytes: &[u8]) -> Result<(), String> {
        if bytes.len() > PM1_MAX_COMMAND_BYTES {
            return Err("Controller command is too long.".to_string());
        }
        for (index, part) in bytes.chunks(HID_FRAGMENT_BYTES).enumerate() {
            let mut report = [0_u8; HID_REPORT_BYTES];
            report[0] = HID_REPORT_ID;
            report[1] = (if index == 0 { HID_FLAG_START } else { 0 })
                | (if (index + 1) * HID_FRAGMENT_BYTES >= bytes.len() { HID_FLAG_END } else { 0 });
            report[2] = part.len() as u8;
            report[3..3 + part.len()].copy_from_slice(part);
            // Use HIDAPI's control SET_REPORT path. On Windows, WriteFile
            // can report success for this RP2040 interrupt OUT endpoint while
            // TinyUSB never delivers the packet to the callback. The bridge
            // exposes an equal-sized feature report so hidapi can use this
            // reliable control path instead.
            device.send_output_report(&report)
                .map_err(|error| format!("RP2040 HID output report failed: {error}"))?;
        }
        Ok(())
    }

    #[allow(dead_code)]
    fn hid_reset_link(device: &HidDevice) -> Result<(), String> {
        let mut report = [0_u8; HID_REPORT_BYTES];
        report[0] = HID_REPORT_ID;
        report[1] = HID_RESET_FLAG;
        report[2] = 0;
        device.send_output_report(&report)
            .map_err(|error| format!("RP2040 HID reset output report failed: {error}"))?;
        let deadline = Instant::now() + Duration::from_millis(600);
        while Instant::now() < deadline {
            let mut read_buf = [0_u8; HID_REPORT_BYTES + 1];
            if let Ok(received) = device.read_timeout(&mut read_buf, 50) {
                if received == 0 {
                    continue;
                }
                if let Ok(response) = crate::buffer_norm::normalize_hid_read(&read_buf, received) {
                    if response.len() >= 3 && response[0] == HID_REPORT_ID &&
                        response[1] == HID_RESET_FLAG && response[2] == 0 {
                        return Ok(());
                    }
                }
            }
        }
        // Do not abort connection if the bridge firmware did not confirm session reset within timeout;
        // proceed with active session.
        Ok(())
    }

    fn hid_read_line_with_timeout(device: &HidDevice, timeout: Duration, abort: &AtomicBool) -> Result<String, String> {
        let mut deadline = Instant::now() + timeout;
        let mut output = Vec::with_capacity(96);
        let mut started = false;
        while Instant::now() < deadline {
            if abort.load(Ordering::Acquire) {
                return Err("Controller operation cancelled.".to_string());
            }
            let remaining_ms = (deadline.saturating_duration_since(Instant::now()).as_millis() as i32).max(1);
            let mut read_buf = [0_u8; HID_REPORT_BYTES + 1];
            let received = device.read_timeout(&mut read_buf, remaining_ms)
                .map_err(|error| format!("RP2040 HID read failed: {error}"))?;
            if received == 0 {
                continue;
            }
            let report = match crate::buffer_norm::normalize_hid_read(&read_buf, received) {
                Ok(norm) => norm,
                Err(_) => continue,
            };
            if report.len() < 3 || report[0] != HID_REPORT_ID {
                continue;
            }
            let flags = report[1];
            let count = report[2] as usize;
            if count > HID_FRAGMENT_BYTES || 3 + count > report.len() {
                return Err("RP2040 returned a malformed control response.".to_string());
            }
            if flags == 0 && count == 0 {
                continue;
            }
            if flags & HID_FLAG_START != 0 {
                output.clear();
                started = true;
                // `timeout` is the idle poll interval used by the long-lived
                // reader, not the budget for a whole fragmented line. Once a
                // START report arrives, allow the reliable ESP->RP->USB
                // stop-and-wait transport to deliver every remaining
                // fragment of a 1 KiB snapshot or host diagnostic.
                deadline = Instant::now() + PM1_REPLY_TIMEOUT;
            }
            if !started {
                continue;
            }
            if output.len() + count > PM1_MAX_RESPONSE_BYTES {
                return Err("Controller response is too long.".to_string());
            }
            output.extend_from_slice(&report[3..3 + count]);
            if flags & HID_FLAG_END != 0 {
                while matches!(output.last(), Some(b'\n' | b'\r')) {
                    output.pop();
                }
                match String::from_utf8(output) {
                    Ok(line) => return Ok(line),
                    Err(_) => {
                        // A reset can leave one stale binary MI_01 fragment
                        // in the Windows HID read queue.  It is not a PM1
                        // response and must not terminate the long-lived
                        // reader; discard this frame and wait for the next
                        // START fragment.  Sequence tracking will request a
                        // fresh snapshot if the discarded frame was an event.
                        output = Vec::with_capacity(96);
                        started = false;
                    }
                }
            }
        }
        Err("Controller did not answer in time.".to_string())
    }
}

fn event_matches_context(
    event: &ControllerEvent,
    game: Option<GameId>,
    mode: Option<InputMode>,
) -> bool {
    match event {
        ControllerEvent::Runtime(runtime) => {
            game.map_or(true, |expected| runtime.game == Some(expected))
                && mode.map_or(true, |expected| runtime.input_mode == Some(expected))
        }
        ControllerEvent::ApexRuntime(event) => {
            game.map_or(true, |expected| expected == GameId::Apex)
                && mode.map_or(true, |expected| event.input_mode == Some(expected))
        }
        ControllerEvent::Metadata {
            game: event_game,
            input_mode,
            ..
        } => {
            game.map_or(true, |expected| *event_game == Some(expected))
                && mode.map_or(true, |expected| *input_mode == Some(expected))
        }
        _ => false,
    }
}

fn parse_event_ready_cursor(line: &str) -> Option<EventCursor> {
    let fields = line.split_whitespace().collect::<Vec<_>>();
    if fields.len() < 5 || fields[0] != "PM1" || fields[1] != "EVENTS" || fields[2] != "READY" {
        return None;
    }
    let boot_id = fields.iter().find_map(|field| field.strip_prefix("boot=")?.parse().ok())?;
    let sequence = fields.iter().find_map(|field| field.strip_prefix("seq=")?.parse().ok())?;
    Some(EventCursor { boot_id, sequence })
}

fn reader_loop(
    transport: ReaderTransport,
    stop: Arc<AtomicBool>,
    sender: Sender<TransportLine>,
    repaint: Option<ConsoleLog>,
) {
    let mut transport = transport;
    loop {
        if stop.load(Ordering::Acquire) {
            break;
        }
        let result = match &mut transport {
            ReaderTransport::Rp2040Hid(device) => BusInterface::hid_read_line_with_timeout(device, Duration::from_millis(100), &stop),
            ReaderTransport::DirectEsp32(stream) => {
                BusInterface::serial_read_line_with_timeout(stream, Duration::from_millis(100), &stop)
            }
        };
        match result {
            Ok(line) => {
                if sender.send(TransportLine::Line(line)).is_err() {
                    break;
                }
                if let Some(log) = &repaint {
                    log.request_repaint();
                }
            }
            Err(error) if error == "Controller did not answer in time." => continue,
            Err(_error) if stop.load(Ordering::Acquire) => break,
            Err(error) => {
                let _ = sender.send(TransportLine::Error(error));
                if let Some(log) = &repaint {
                    log.request_repaint();
                }
                break;
            }
        }
    }
}

pub type SharedBus = Arc<Mutex<BusInterface>>;

#[cfg(test)]
mod tests {
    use base64::Engine;
    use crate::game_context::{GameId, InputMode, ProtocolContext};
    use super::{
        check_capacity, clamp_transfer_progress, parse_pm1_caps, parse_pmfw_data_header,
        parse_hot_parameters_header, parse_hot_parameters_lines, parse_runtime_status,
        parse_kinematic_benchmark,
        DeviceCapabilities,
    };

    #[test]
    fn event_gap_starts_one_resync_epoch_and_discards_stale_events() {
        let mut bus = super::BusInterface::create_instance();
        let diagnostics = crate::console_log::ConsoleLog::new();
        bus.set_console_log(diagnostics.clone());

        bus.accept_event_line(
            "PM1 EVENT boot=7 seq=10 type=runtime mode=change enabled=1 streaming=0 active_b64=QUs0Nw== crouch=0 k_crouch=0 k_ads=0",
        );
        assert_eq!(bus.drain_events().len(), 1);

        // A dropped event enters a resync epoch.  The dropped frame itself
        // and later stale frames must not reach the UI while the snapshot is
        // being reacquired.
        bus.accept_event_line(
            "PM1 EVENT boot=7 seq=12 type=runtime mode=change game=APEX enabled=1 streaming=0 active_b64=QUs0Nw== crouch=0 k_crouch=0 k_ads=0",
        );
        bus.accept_event_line(
            "PM1 EVENT boot=7 seq=14 type=runtime mode=change enabled=0 streaming=0 active_b64=QUs0Nw== crouch=0 k_crouch=0 k_ads=0",
        );
        assert!(bus.event_resync_required());
        assert!(bus.drain_events().is_empty());
        assert!(bus.authoritative_game.is_none(), "a gap frame must not update authority");

        let gap_logs = diagnostics
            .snapshot(crate::console_log::ConsoleFilter::All)
            .into_iter()
            .filter(|entry| entry.text.contains("event sequence gap"))
            .count();
        assert_eq!(gap_logs, 1, "a resync epoch should emit one diagnostic");
    }

    #[test]
    fn mapping_gap_retains_confirmation_and_target_capture_survives_recovery() {
        fn mapping_event(sequence: u32, revision: u32) -> String {
            let mut payload = vec![2];
            payload.extend_from_slice(&revision.to_le_bytes());
            payload.push(0);
            payload.extend_from_slice(&256_u16.to_le_bytes());
            payload.extend_from_slice(&2048_u16.to_le_bytes());
            payload.extend_from_slice(&256_u16.to_le_bytes());
            payload.extend_from_slice(&32767_u16.to_le_bytes());
            payload.extend_from_slice(&[0, 0]);
            payload.extend_from_slice(&[1, 2, 0, 0, 0, 0, 0, 0]);
            format!(
                "PM1 EVENT boot=7 seq={sequence} type=ZL a={revision} b={} d={}",
                crc32fast::hash(&payload),
                base64::engine::general_purpose::STANDARD.encode(payload),
            )
        }

        let mut bus = super::BusInterface::create_instance();
        bus.accept_event_line(&mapping_event(10, 7));
        assert_eq!(bus.confirmed_gamepad_mapping().unwrap().revision, 7);
        assert!(!bus.gamepad_mapping_refresh_required());
        let _ = bus.drain_events();

        bus.accept_event_line(&mapping_event(12, 8));
        assert!(bus.event_resync_required());
        assert_eq!(bus.confirmed_gamepad_mapping().unwrap().revision, 7);
        assert!(bus.gamepad_mapping_refresh_required());

        bus.accept_event_line("PM1 EVENT boot=7 seq=13 type=ZG a=77 b=260 c=6 d=");
        assert!(matches!(
            bus.drain_events().as_slice(),
            [crate::controller_events::ControllerEvent::GamepadCapture(capture)]
                if capture.token == 77 && capture.target.get() == 6 && capture.source.get() == 260
        ));

        bus.detach();
        assert!(bus.confirmed_gamepad_mapping().is_none());
        assert!(bus.gamepad_mapping_refresh_required());
    }

    #[test]
    fn tokenized_binding_capture_survives_a_state_stream_gap() {
        let mut bus = super::BusInterface::create_instance();
        bus.accept_event_line(
            "PM1 EVENT boot=7 seq=10 type=runtime mode=change ctx=0 game=rust input=mouse enabled=1 streaming=0 active_b64=QUs0Nw== crouch=0 k_crouch=0 k_ads=0",
        );
        let _ = bus.drain_events();

        bus.accept_event_line(
            "PM1 EVENT boot=7 seq=12 type=ZG a=41 b=57 c=0 d=Q2FwcyBMb2Nr",
        );

        assert!(bus.event_resync_required());
        let events = bus.drain_events();
        assert!(matches!(
            events.as_slice(),
            [crate::controller_events::ControllerEvent::BindCapture(capture)]
                if capture.token == 41 && capture.label == "Caps Lock"
        ));
    }

    #[test]
    fn context_confirmation_matches_apex_runtime_only_to_apex() {
        let event = super::parse_event_line(
            "PM1 EVENT boot=8 seq=21 type=runtime mode=change ctx=1 input=mouse enabled=1 streaming=0 active_b64= crouch=0 k_crouch=0 k_ads=0 phase=1 jitter=0 armor_armed=0 lmb=0 rmb=0 shift=0 e=0 space=0 w=0 keys_released=1",
        )
        .unwrap();

        assert!(super::event_matches_context(&event, Some(GameId::Apex), None));
        assert!(!super::event_matches_context(&event, Some(GameId::Rust), None));
    }

    #[test]
    fn missing_context_event_uses_matching_runtime_as_authority() {
        let mut bus = super::BusInterface::create_instance();
        let mut fallback_calls = 0;

        bus.confirm_context_with_runtime(
            super::ContextExpectation::Game(GameId::Rust),
            std::time::Duration::ZERO,
            |_| {
                fallback_calls += 1;
                Ok(super::ControllerRuntimeStatus {
                    game: Some(GameId::Rust),
                    input_mode: Some(InputMode::Mouse),
                    macro_enabled: true,
                    streaming: false,
                    active_profile: "AK47".to_string(),
                    crouching: false,
                    keyboard_crouch: false,
                    keyboard_ads: false,
                    kinematic_last_us: None,
                    kinematic_max_us: None,
                    kinematic_late_ticks: None,
                    kinematic_total_ticks: None,
                    randomization_prepare_last_us: None,
                    randomization_prepare_max_us: None,
                })
            },
        ).expect("matching runtime must recover a lost context event");

        assert_eq!(fallback_calls, 1);
        assert_eq!(bus.authoritative_game, Some(GameId::Rust));
    }

    #[test]
    fn mismatching_runtime_does_not_confirm_requested_context() {
        let mut bus = super::BusInterface::create_instance();

        let error = bus.confirm_context_with_runtime(
            super::ContextExpectation::Game(GameId::Rust),
            std::time::Duration::ZERO,
            |_| {
                Ok(super::ControllerRuntimeStatus {
                    game: Some(GameId::Apex),
                    input_mode: Some(InputMode::Mouse),
                    macro_enabled: true,
                    streaming: false,
                    active_profile: String::new(),
                    crouching: false,
                    keyboard_crouch: false,
                    keyboard_ads: false,
                    kinematic_last_us: None,
                    kinematic_max_us: None,
                    kinematic_late_ticks: None,
                    kinematic_total_ticks: None,
                    randomization_prepare_last_us: None,
                    randomization_prepare_max_us: None,
                })
            },
        ).expect_err("a stale Apex runtime must not confirm Rust");

        assert!(error.contains("requested RUST"), "{error}");
        assert!(error.contains("reported APEX"), "{error}");
        assert_eq!(bus.authoritative_game, None);
    }

    #[test]
    fn missing_input_mode_event_uses_matching_runtime_as_authority() {
        let mut bus = super::BusInterface::create_instance();

        bus.confirm_context_with_runtime(
            super::ContextExpectation::InputMode(InputMode::Joystick),
            std::time::Duration::ZERO,
            |_| {
                Ok(super::ControllerRuntimeStatus {
                    game: Some(GameId::Rust),
                    input_mode: Some(InputMode::Joystick),
                    macro_enabled: true,
                    streaming: false,
                    active_profile: "AK47".to_string(),
                    crouching: false,
                    keyboard_crouch: false,
                    keyboard_ads: false,
                    kinematic_last_us: None,
                    kinematic_max_us: None,
                    kinematic_late_ticks: None,
                    kinematic_total_ticks: None,
                    randomization_prepare_last_us: None,
                    randomization_prepare_max_us: None,
                })
            },
        ).expect("matching runtime must recover a lost input-mode event");

        assert_eq!(bus.authoritative_input_mode, Some(InputMode::Joystick));
    }

    #[test]
    fn capabilities_identify_an_empty_device() {
        let caps = parse_pm1_caps("PM1 CAPS 3145728 3145728 0 0").expect("caps parse");

        assert_eq!(caps.total_bytes, 3_145_728);
        assert_eq!(caps.free_bytes, 3_145_728);
        assert_eq!(caps.active_length, 0);
        assert_eq!(caps.active_crc32, 0);
    }

    #[test]
    fn capacity_uses_free_space_after_the_active_archive() {
        let caps = DeviceCapabilities { total_bytes: 1_200, free_bytes: 1_000, active_length: 200, active_crc32: 7 };

        assert!(check_capacity(1_000, caps).is_ok());
        assert!(check_capacity(1_001, caps).is_err());
    }

    #[test]
    fn malformed_capability_line_is_rejected() {
        assert!(parse_pm1_caps("PM1 CAPS 1 not-a-number 0 0").is_err());
        assert!(parse_pm1_caps("OK_SAKURA_V2").is_err());
    }

    #[test]
    fn archive_progress_clamps_completed_bytes_to_the_announced_total() {
        assert_eq!(clamp_transfer_progress(600, 540), (540, 540));
    }

    #[test]
    fn transactional_handle_hygiene_preserves_active_status() {
        let mut bus = super::BusInterface::create_instance();
        assert!(!bus.is_active());
        bus.device_path = "COM_TEST".to_string();
        assert!(bus.is_active());
        bus.release_os_handle();
        assert!(bus.is_active());
        bus.detach();
        assert!(!bus.is_active());
    }

    #[test]
    fn abort_handle_is_safe_to_use_while_the_bus_mutex_is_busy() {
        let bus = super::BusInterface::create_instance();
        let abort = bus.abort_handle();
        abort.request();
        assert!(abort.is_requested());
        abort.clear();
        assert!(!abort.is_requested());
    }

    #[test]
    fn parses_profile_firmware_header_and_empty_reply() {
        assert_eq!(parse_pmfw_data_header("PM1 FW_EMPTY").unwrap(), None);
        assert_eq!(
            parse_pmfw_data_header("PM1 FWDATA 6156 1234").unwrap(),
            Some((6156, 1234))
        );
        assert!(parse_pmfw_data_header("PM1 DATA 6156 1234").is_err());
    }

    #[test]
    fn parses_controller_runtime_status_as_the_authoritative_state() {
        let status = parse_runtime_status(
            "PM1 RUNTIME enabled=0 streaming=1 active=SAR crouch=1 k_crouch=1 k_ads=0",
        )
        .expect("runtime status");

        assert!(!status.macro_enabled);
        assert!(status.streaming);
        assert_eq!(status.active_profile, "SAR");
        assert!(status.crouching);
        assert!(status.keyboard_crouch);
        assert!(!status.keyboard_ads);
    }

    #[test]
    fn runtime_status_keeps_spaces_in_pmfw_profile_identifiers() {
        let status = parse_runtime_status(
            "PM1 RUNTIME enabled=1 streaming=0 active=Custom SMG crouch=0 k_crouch=0 k_ads=0",
        )
        .expect("runtime status with a spaced profile id");
        assert_eq!(status.active_profile, "Custom SMG");
    }

    #[test]
    fn parses_apex_runtime_status_without_a_rust_profile() {
        let status = parse_runtime_status(
            "PM1 RUNTIME game=APEX input=MOUSE enabled=1 streaming=0 active= crouch=0 k_crouch=0 k_ads=0",
        )
        .expect("Apex runtime does not own a Rust profile");
        assert_eq!(status.game, Some(GameId::Apex));
        assert_eq!(status.input_mode, Some(InputMode::Mouse));
        assert!(status.active_profile.is_empty());
    }

    #[test]
    fn runtime_status_exposes_optional_kinematic_metrics() {
        let status = parse_runtime_status(
            "PM1 RUNTIME enabled=1 streaming=1 active=AK47 crouch=0 k_crouch=0 k_ads=0 kin_last_us=14 kin_max_us=31 kin_late=0 kin_ticks=512 rand_prepare_us=41 rand_prepare_max_us=57",
        )
        .expect("runtime status with kinematic metrics");
        assert_eq!(status.kinematic_last_us, Some(14));
        assert_eq!(status.kinematic_max_us, Some(31));
        assert_eq!(status.kinematic_late_ticks, Some(0));
        assert_eq!(status.kinematic_total_ticks, Some(512));
        assert_eq!(status.randomization_prepare_last_us, Some(41));
        assert_eq!(status.randomization_prepare_max_us, Some(57));
    }

    #[test]
    fn parses_controller_kinematic_benchmark_metrics() {
        let benchmark = parse_kinematic_benchmark(
            "PM1 KIN BENCH iterations=512 total_us=431 max_us=4 over_100us=0 prepare_512_us=37 checksum=12.500",
        )
        .expect("benchmark response");
        assert_eq!(benchmark.iterations, 512);
        assert_eq!(benchmark.total_us, 431);
        assert_eq!(benchmark.max_us, 4);
        assert_eq!(benchmark.over_budget, 0);
        assert_eq!(benchmark.prepare_512_us, 37);
        assert!((benchmark.checksum - 12.5).abs() < 0.001);
    }

    #[test]
    fn parse_hot_parameters_preserves_spaces_and_last_duplicate_value() {
        let lines = vec![
            "sensitivity 1.25".to_string(),
            "crouch_bind Left Ctrl".to_string(),
            "active_weapon Custom SMG".to_string(),
            "sensitivity 1.50".to_string(),
        ];
        let parameters = parse_hot_parameters_lines(&lines).expect("hot parameters");
        assert_eq!(parameters.get("sensitivity").map(String::as_str), Some("1.50"));
        assert_eq!(parameters.get("crouch_bind").map(String::as_str), Some("Left Ctrl"));
        assert_eq!(parameters.get("active_weapon").map(String::as_str), Some("Custom SMG"));
    }

    #[test]
    fn parse_hot_parameters_rejects_malformed_lines_and_headers() {
        assert_eq!(parse_hot_parameters_header("PM1 PARAMS 3").unwrap(), 3);
        assert!(parse_hot_parameters_header("PM1 PARAMS nope").is_err());
        assert!(parse_hot_parameters_header("PM1 CAPS 1 1 0 0").is_err());
        assert!(parse_hot_parameters_lines(&["missing-value".to_string()]).is_err());
        let empty_active = parse_hot_parameters_lines(&["active_weapon ".to_string()]).expect("empty active profile is valid");
        assert_eq!(empty_active.get("active_weapon").map(String::as_str), Some(""));
        assert!(super::is_hot_parameter_end("PM1 PARAMS END"));
        assert!(super::is_hot_parameter_end("M1 PARAMS END"));
    }

    #[test]
    #[ignore = "requires ESP32 controller on COM11"]
    fn direct_com_session_subscribes_to_events_without_runtime_polling() -> Result<(), String> {
        let diagnostics = crate::console_log::ConsoleLog::new();
        let mut bus = super::BusInterface::create_instance();
        bus.set_console_log(diagnostics.clone());
        bus.attach("COM11")?;
        std::thread::sleep(std::time::Duration::from_millis(100));
        let entries = diagnostics.snapshot(crate::console_log::ConsoleFilter::All);
        assert!(entries.iter().any(|entry| entry.kind == crate::console_log::ConsoleKind::Tx
            && entry.text == "QS"));
        assert!(!entries.iter().any(|entry| entry.kind == crate::console_log::ConsoleKind::Tx
            && entry.text == "T"));
        bus.detach();
        Ok(())
    }

    #[test]
    #[ignore = "requires ESP32 controller on COM11"]
    fn direct_com_session_reports_kinematic_budget_metrics() -> Result<(), String> {
        let mut bus = super::BusInterface::create_instance();
        bus.attach("COM11")?;
        let benchmark = bus.kinematic_benchmark(512)?;
        eprintln!(
            "ESP32-S3 kinematic benchmark: iterations={} total_us={} max_us={} over_100us={} prepare_512_us={} checksum={:.3}",
            benchmark.iterations, benchmark.total_us, benchmark.max_us,
            benchmark.over_budget, benchmark.prepare_512_us, benchmark.checksum
        );
        assert_eq!(benchmark.iterations, 512);
        assert_eq!(benchmark.over_budget, 0, "kinematic calculation exceeded the 100 us budget");
        assert!(benchmark.max_us < 100, "kinematic max tick exceeded the 100 us budget");
        let status = bus.runtime_status()?;
        assert!(status.kinematic_last_us.is_some(), "ESP32 did not expose kin_last_us");
        assert!(status.kinematic_max_us.is_some(), "ESP32 did not expose kin_max_us");
        assert!(status.kinematic_late_ticks.is_some(), "ESP32 did not expose kin_late");
        assert!(status.kinematic_total_ticks.is_some(), "ESP32 did not expose kin_ticks");
        bus.detach();
        Ok(())
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_answers_caps_after_runtime_event() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        let diagnostics = crate::console_log::ConsoleLog::new();
        bus.set_console_log(diagnostics.clone());
        if let Err(error) = bus.attach(&bridge) {
            for entry in diagnostics.snapshot(crate::console_log::ConsoleFilter::All) {
                eprintln!("[{} {}] {}", entry.source.label(), entry.kind.label(), entry.text);
            }
            return Err(format!("attach: {error}"));
        }
        let original = bus.runtime_status()?.active_profile;
        let result = (|| -> Result<(), String> {
            for index in 0..10 {
                bus.set_hot_parameter("active_weapon", "THOMPSON")
                    .map_err(|error| format!("set {index}: {error}"))?;
                let capabilities = bus.device_capabilities()
                    .map_err(|error| format!("Q {index}: {error}"))?;
                assert!(capabilities.total_bytes > 0);
            }
            Ok(())
        })();
        let restore = bus.set_hot_parameter("active_weapon", &original);
        if let Err(error) = &result {
            for entry in diagnostics.snapshot(crate::console_log::ConsoleFilter::All) {
                eprintln!("[{} {}] {}", entry.source.label(), entry.kind.label(), entry.text);
            }
            eprintln!("sequence failure: {error}");
        }
        bus.detach();
        result?;
        restore
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_accepts_opaque_binding_capture_lifecycle() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        bus.attach(&bridge)?;
        let result = (|| {
            bus.begin_bind_capture(0x1357)?;
            bus.cancel_bind_capture()
        })();
        bus.detach();
        result
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_reassembles_full_host_diagnostics() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        bus.attach(&bridge)?;
        let status = bus.request_line("H");
        bus.detach();
        let status = status?;
        eprintln!("{status}");
        assert!(status.starts_with("USBH STATUS "));
        assert!(status.contains("kbd_reports="));
        assert!(status.contains("reset_reason="));
        Ok(())
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge and one physical keyboard press"]
    fn hidden_bridge_captures_next_physical_keyboard_binding() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        bus.attach(&bridge)?;
        const TOKEN: u32 = 0x2468;
        bus.begin_bind_capture(TOKEN)?;
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(60);
        let mut captured = None;
        while std::time::Instant::now() < deadline {
            for event in bus.drain_events() {
                if let crate::controller_events::ControllerEvent::BindCapture(event) = event {
                    if event.token == TOKEN {
                        captured = Some(event.label);
                        break;
                    }
                }
            }
            if captured.is_some() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
        if captured.is_none() {
            let _ = bus.cancel_bind_capture();
        }
        bus.detach();
        let label = captured.ok_or_else(|| "No physical keyboard edge reached the controller in 60 seconds.".to_string())?;
        eprintln!("captured physical binding: {label}");
        Ok(())
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge and physical HID hub"]
    fn hidden_bridge_context_switches_do_not_replay_stale_game_or_overrun_events() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        let diagnostics = crate::console_log::ConsoleLog::new();
        bus.set_console_log(diagnostics.clone());
        bus.attach(&bridge)?;
        let original_game = bus.runtime_status()?.game.unwrap_or(GameId::Rust);

        let outcome = (|| -> Result<(), String> {
            for context in [
                ProtocolContext::Secondary,
                ProtocolContext::Primary,
                ProtocolContext::Secondary,
                ProtocolContext::Primary,
            ] {
                let expected = if context == ProtocolContext::Secondary {
                    GameId::Apex
                } else {
                    GameId::Rust
                };
                bus.set_active_context(context)?;
                for event in bus.drain_events() {
                    if let Some(actual) = match event {
                        crate::controller_events::ControllerEvent::Runtime(event) => event.game,
                        crate::controller_events::ControllerEvent::ApexRuntime(_) => Some(GameId::Apex),
                        crate::controller_events::ControllerEvent::Metadata { game, .. } => game,
                        _ => None,
                    } {
                        if actual != expected {
                            return Err(format!("stale {actual:?} event followed switch to {expected:?}"));
                        }
                    }
                }
            }

            // Re-enter Apex and intentionally leave the host idle longer than
            // the former 32-frame overflow window. A stationary 1000 Hz mouse
            // must not create PM1 runtime events from coordinate reports.
            bus.set_active_context(ProtocolContext::Secondary)?;
            let settle_until = std::time::Instant::now() + std::time::Duration::from_millis(250);
            while std::time::Instant::now() < settle_until {
                let _ = bus.drain_events();
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
            std::thread::sleep(std::time::Duration::from_millis(1200));
            let verify_until = std::time::Instant::now() + std::time::Duration::from_millis(500);
            while std::time::Instant::now() < verify_until {
                let _ = bus.drain_events();
                if bus.event_resync_required() {
                    return Err("Apex HID reports overran the controller event stream".to_string());
                }
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
            Ok(())
        })();

        let restore_context = if original_game == GameId::Apex {
            ProtocolContext::Secondary
        } else {
            ProtocolContext::Primary
        };
        let restore = bus.set_active_context(restore_context);
        if let Err(error) = &outcome {
            for entry in diagnostics.snapshot(crate::console_log::ConsoleFilter::All) {
                eprintln!("[{} {}] {}", entry.source.label(), entry.kind.label(), entry.text);
            }
            eprintln!("context/event regression: {error}");
        }
        bus.detach();
        outcome?;
        restore
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_switches_and_reports_active_profiles() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        bus.attach(&bridge)?;
        let firmware = bus
            .load_profile_firmware()
            .map_err(|error| format!("load PMFW: {error}"))?
            .ok_or_else(|| "The hidden bridge has no PMFW package.".to_string())?;
        let parsed = crate::profile_firmware::ProfileFirmware::parse(&firmware)?;
        let ak47 = parsed.profile("AK47").ok_or_else(|| "AK47 is missing from controller PMFW.".to_string())?;
        let sar = parsed.profile("SAR").ok_or_else(|| "SAR is missing from controller PMFW.".to_string())?;
        if ak47.points == sar.points {
            return Err("AK47 and SAR contain the same trajectory on the controller.".to_string());
        }
        let original = bus.runtime_status()?.active_profile;

        let outcome = (|| -> Result<(), String> {
            for profile in ["SAR", "AK47"] {
                bus.set_hot_parameter("active_weapon", profile)?;
                let reported = bus.runtime_status()?.active_profile;
                if reported != profile {
                    return Err(format!("Expected {profile} after activation, controller reports {reported}."));
                }
            }
            Ok(())
        })();
        let restore = bus.set_hot_parameter("active_weapon", &original);
        bus.detach();
        outcome?;
        restore
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_switches_and_reports_input_modes() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        let diagnostics = crate::console_log::ConsoleLog::new();
        bus.set_console_log(diagnostics.clone());
        if let Err(error) = bus.attach(&bridge) {
            for entry in diagnostics.snapshot(crate::console_log::ConsoleFilter::All) {
                eprintln!("[{} {}] {}", entry.source.label(), entry.kind.label(), entry.text);
            }
            return Err(format!("attach: {error}"));
        }
        let original = match bus.runtime_status() {
            Ok(status) => status.input_mode.unwrap_or(crate::game_context::InputMode::Mouse),
            Err(error) => {
                for entry in diagnostics.snapshot(crate::console_log::ConsoleFilter::All) {
                    eprintln!("[{} {}] {}", entry.source.label(), entry.kind.label(), entry.text);
                }
                return Err(format!("initial runtime: {error}"));
            }
        };
        let outcome = (|| -> Result<(), String> {
            for mode in [crate::game_context::InputMode::Joystick, crate::game_context::InputMode::Mouse] {
                bus.set_input_mode(mode)?;
                let reported = bus.runtime_status()?.input_mode;
                if reported != Some(mode) {
                    return Err(format!("Expected {mode:?}, controller reports {reported:?}."));
                }
            }
            Ok(())
        })();
        let restore = bus.set_input_mode(original);
        if let Err(error) = &outcome {
            for entry in diagnostics.snapshot(crate::console_log::ConsoleFilter::All) {
                eprintln!("[{} {}] {}", entry.source.label(), entry.kind.label(), entry.text);
            }
            eprintln!("input mode failure: {error}");
        }
        bus.detach();
        outcome?;
        restore
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_accepts_every_pmfw_profile_identifier() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        let diagnostics = crate::console_log::ConsoleLog::new();
        bus.set_console_log(diagnostics.clone());
        let dump_diagnostics = || {
            for entry in diagnostics.snapshot(crate::console_log::ConsoleFilter::All) {
                eprintln!("[{} {}] {}", entry.source.label(), entry.kind.label(), entry.text);
            }
        };
        if let Err(error) = bus.attach(&bridge) {
            dump_diagnostics();
            return Err(format!("attach: {error}"));
        }
        let firmware = match bus.load_profile_firmware() {
            Ok(firmware) => firmware,
            Err(error) => {
                dump_diagnostics();
                return Err(format!("load PMFW: {error}"));
            }
        }
        .ok_or_else(|| "The hidden bridge has no PMFW package.".to_string())?;
        let parsed = crate::profile_firmware::ProfileFirmware::parse(&firmware)?;
        let original = bus.runtime_status()?.active_profile;
        let outcome = (|| -> Result<(), String> {
            for profile in &parsed.profiles {
                bus.set_hot_parameter("active_weapon", &profile.id)
                    .map_err(|error| format!("set {}: {error}", profile.id))?;
                let reported = bus
                    .runtime_status()
                    .map_err(|error| format!("read {}: {error}", profile.id))?
                    .active_profile;
                if reported != profile.id {
                    return Err(format!(
                        "Expected {} after activation, controller reports {}.",
                        profile.id, reported
                    ));
                }
            }
            Ok(())
        })();
        let restore = bus.set_hot_parameter("active_weapon", &original);
        bus.detach();
        outcome?;
        restore
    }

    #[test]
    #[ignore = "requires the connected RP2040 hidden bridge"]
    fn hidden_bridge_can_complete_an_archive_round_trip() -> Result<(), String> {
        let bridge = super::BusInterface::scan_controllers()
            .into_iter()
            .find(|port| port.starts_with("HID:"))
            .ok_or_else(|| "RP2040 hidden bridge was not found.".to_string())?;
        let mut bus = super::BusInterface::create_instance();
        bus.attach(&bridge)?;
        let archive = bus
            .load_device_archive()?
            .ok_or_else(|| "The controller has no archive to round-trip.".to_string())?;
        bus.save_device_archive(&archive)?;
        bus.detach();
        Ok(())
    }

}

fn parse_pmfw_data_header(line: &str) -> Result<Option<(usize, u32)>, String> {
    if line == "PM1 FW_EMPTY" {
        return Ok(None);
    }
    let values: Vec<_> = line.split_whitespace().collect();
    if values.len() != 4 || values[0] != "PM1" || values[1] != "FWDATA" {
        return Err(format!("Unexpected profile firmware response: {line}"));
    }
    let length = values[2]
        .parse::<usize>()
        .map_err(|_| "Invalid profile firmware length.".to_string())?;
    let checksum = values[3]
        .parse::<u32>()
        .map_err(|_| "Invalid profile firmware checksum.".to_string())?;
    if length == 0 || length > PM1_MAX_TRANSFER_BYTES {
        return Err(format!("Unsafe profile firmware length: {length}"));
    }
    Ok(Some((length, checksum)))
}

fn parse_hot_parameters_header(line: &str) -> Result<usize, String> {
    let fields: Vec<_> = line.split_whitespace().collect();
    if fields.len() != 3 || fields[0] != "PM1" || fields[1] != "PARAMS" {
        return Err(format!("Unexpected controller hot-parameter response: {line}"));
    }
    fields[2]
        .parse::<usize>()
        .map_err(|_| "Invalid controller hot-parameter count.".to_string())
}

fn is_hot_parameter_end(line: &str) -> bool {
    matches!(line, "PM1 PARAMS END" | "M1 PARAMS END")
}

fn parse_hot_parameters_lines(lines: &[String]) -> Result<BTreeMap<String, String>, String> {
    let mut parameters = BTreeMap::new();
    for line in lines {
        let Some((key, value)) = line.split_once(char::is_whitespace) else {
            return Err(format!("Malformed controller hot parameter: {line}"));
        };
        let key = key.trim();
        let value = value.trim_start();
        let empty_value_allowed = matches!(key, "active_weapon" | "profile_order" | "profile_names");
        if key.is_empty() || (value.is_empty() && !empty_value_allowed) {
            return Err(format!("Malformed controller hot parameter: {line}"));
        }
        parameters.insert(key.to_string(), value.to_string());
    }
    Ok(parameters)
}

#[allow(dead_code)]
fn parse_runtime_status(line: &str) -> Result<ControllerRuntimeStatus, String> {
    let payload = line
        .strip_prefix("PM1 RUNTIME ")
        .ok_or_else(|| format!("Unexpected runtime response: {line}"))?;
    // Profile identifiers are PMFW data, not tokens: `Custom SMG` and
    // `PROTOTYPE 17` legitimately contain spaces.  Parse the fixed status
    // fields by their separators and keep the complete active identifier
    // between `active=` and ` crouch=` instead of splitting the whole line.
    let token_field = |key: &str| {
        payload
            .split_whitespace()
            .find_map(|field| field.strip_prefix(key))
            .ok_or_else(|| format!("Missing runtime field {key}"))
    };
    let bool_field = |key: &str| match token_field(key)? {
        "0" => Ok(false),
        "1" => Ok(true),
        value => Err(format!("Invalid runtime flag {key}{value}")),
    };
    let optional_u32_field = |key: &str| -> Result<Option<u32>, String> {
        let Some(value) = payload
            .split_whitespace()
            .find_map(|field| field.strip_prefix(key))
        else {
            return Ok(None);
        };
        value
            .parse::<u32>()
            .map(Some)
            .map_err(|_| format!("Invalid runtime metric {key}{value}"))
    };
    let optional_game = payload
        .split_whitespace()
        .find_map(|field| field.strip_prefix("game="))
        .map(|value| GameId::parse(value).ok_or_else(|| format!("Invalid runtime game {value}")))
        .transpose()?;
    let optional_input_mode = payload
        .split_whitespace()
        .find_map(|field| field.strip_prefix("input="))
        .map(|value| InputMode::parse(value).ok_or_else(|| format!("Invalid runtime input mode {value}")))
        .transpose()?;
    let active_start = payload
        .find("active=")
        .map(|index| index + "active=".len())
        .ok_or_else(|| "Missing runtime field active".to_string())?;
    let active_end = payload[active_start..]
        .find(" crouch=")
        .map(|index| active_start + index)
        .ok_or_else(|| "Missing runtime field crouch".to_string())?;
    let active_profile = payload[active_start..active_end].trim();
    // Apex has no Rust PMFW profile.  The controller deliberately reports an
    // empty `active=` field in that context; game/input state is still a
    // complete runtime snapshot.  Keep the empty value instead of rejecting
    // the whole snapshot (which used to make every reconnect in Apex fail
    // before the input-mode control could be exercised).
    if active_profile.is_empty() && optional_game != Some(GameId::Apex) {
        return Err("Missing runtime field active".to_string());
    }
    Ok(ControllerRuntimeStatus {
        game: optional_game,
        input_mode: optional_input_mode,
        macro_enabled: bool_field("enabled=")?,
        streaming: bool_field("streaming=")?,
        active_profile: active_profile.to_string(),
        crouching: bool_field("crouch=")?,
        keyboard_crouch: bool_field("k_crouch=")?,
        keyboard_ads: bool_field("k_ads=")?,
        kinematic_last_us: optional_u32_field("kin_last_us=")?,
        kinematic_max_us: optional_u32_field("kin_max_us=")?,
        kinematic_late_ticks: optional_u32_field("kin_late=")?,
        kinematic_total_ticks: optional_u32_field("kin_ticks=")?,
        randomization_prepare_last_us: optional_u32_field("rand_prepare_us=")?,
        randomization_prepare_max_us: optional_u32_field("rand_prepare_max_us=")?,
    })
}

#[allow(dead_code)]
fn parse_kinematic_benchmark(line: &str) -> Result<KinematicBenchmark, String> {
    let fields = line.split_whitespace().collect::<Vec<_>>();
    if fields.len() != 9 || fields[0] != "PM1" || fields[1] != "KIN" || fields[2] != "BENCH" {
        return Err(format!("Unexpected kinematic benchmark response: {line}"));
    }
    let field = |prefix: &str| -> Result<&str, String> {
        fields
            .iter()
            .find_map(|value| value.strip_prefix(prefix))
            .ok_or_else(|| format!("Missing kinematic benchmark field {prefix}"))
    };
    Ok(KinematicBenchmark {
        iterations: field("iterations=")?.parse().map_err(|_| "Invalid benchmark iterations".to_string())?,
        total_us: field("total_us=")?.parse().map_err(|_| "Invalid benchmark total_us".to_string())?,
        max_us: field("max_us=")?.parse().map_err(|_| "Invalid benchmark max_us".to_string())?,
        over_budget: field("over_100us=")?.parse().map_err(|_| "Invalid benchmark over_100us".to_string())?,
        prepare_512_us: field("prepare_512_us=")?.parse().map_err(|_| "Invalid benchmark prepare_512_us".to_string())?,
        checksum: field("checksum=")?.parse().map_err(|_| "Invalid benchmark checksum".to_string())?,
    })
}
