use std::io::{ErrorKind, Read, Write};
use std::sync::Arc;
use std::time::{Duration, Instant};
use base64::engine::general_purpose::STANDARD as BASE64_STANDARD;
use base64::Engine;
use hidapi::{HidApi, HidDevice};
use parking_lot::Mutex;
use serialport::{ClearBuffer, SerialPort, SerialPortType};

const PM1_CHUNK_RAW_BYTES: usize = 180;
const PM1_MAX_LINE_BYTES: usize = 512;
const PM1_REPLY_TIMEOUT: Duration = Duration::from_secs(3);
// Interrupt transfers can be paused briefly by Windows while it services the
// composite mouse collection. Keep the direct COM timeout unchanged, but give
// the hidden bridge a bounded grace period for a single fragment.
const PM1_HID_REPLY_TIMEOUT: Duration = Duration::from_secs(10);
const RP2040_HID_ID: &str = "RP2040 HID BRIDGE";
const HID_REPORT_ID: u8 = 2;
const HID_REPORT_BYTES: usize = 64;
const HID_FRAGMENT_BYTES: usize = 61;
const HID_FLAG_START: u8 = 1 << 0;
const HID_FLAG_END: u8 = 1 << 1;
const HID_FLAG_RESET: u8 = 1 << 7;

fn is_rp2040_hidden_bridge(device: &hidapi::DeviceInfo) -> bool {
    // The Interrupt IN/OUT collection distinguishes the bridge from normal
    // mouse interfaces. Both firmware identities already used by this setup
    // are supported, and this entry is listed before all COM ports.
    matches!(
        (device.vendor_id(), device.product_id()),
        (0xCAFE, 0x4001) | (0x046D, 0xC08B)
    ) && device.usage_page() == 0xFF00
        && device.usage() == 0x0001
        && periph_manager::buffer_norm::is_target_rp2040_bridge(device.serial_number())
}

enum ControllerTransport {
    DirectEsp32(Box<dyn SerialPort>),
    Rp2040Hid(HidDevice),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DeviceCapabilities {
    pub total_bytes: u64,
    pub free_bytes: u64,
    pub active_length: u64,
    pub active_crc32: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ProfileFirmwareCapabilities {
    pub length: u64,
    pub crc32: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RuntimeState {
    pub macro_enabled: bool,
    pub active_profile: String,
    pub streaming: bool,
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

fn parse_profile_firmware_caps(line: &str) -> Result<ProfileFirmwareCapabilities, String> {
    let values: Vec<_> = line.split_whitespace().collect();
    if values.len() != 4 || values[0] != "PM1" || values[1] != "FW" {
        return Err(format!("Unexpected profile firmware capability response: {line}"));
    }
    Ok(ProfileFirmwareCapabilities {
        length: values[2].parse().map_err(|_| "Invalid profile firmware length.".to_string())?,
        crc32: values[3].parse().map_err(|_| "Invalid profile firmware checksum.".to_string())?,
    })
}

fn parse_runtime_state(line: &str) -> Result<RuntimeState, String> {
    let enabled = line
        .split_whitespace()
        .find_map(|part| part.strip_prefix("enabled="))
        .ok_or_else(|| format!("Unexpected controller runtime response: {line}"))?;
    let macro_enabled = match enabled {
        "1" => true,
        "0" => false,
        _ => return Err(format!("Invalid controller runtime state: {line}")),
    };
    let streaming = line
        .split_whitespace()
        .find_map(|part| part.strip_prefix("streaming="))
        .map(|value| value == "1")
        .unwrap_or(false);
    let active_profile = line
        .split_once(" active=")
        .map(|(_, value)| value.split_once(" crouch=").map(|(profile, _)| profile).unwrap_or(value).trim().to_string())
        .unwrap_or_default();
    Ok(RuntimeState { macro_enabled, active_profile, streaming })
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
}

impl BusInterface {
    pub fn create_instance() -> Self {
        Self {
            active_stream: None,
            device_path: String::new(),
        }
    }

    pub fn scan_controllers() -> Vec<String> {
        let mut controllers = Vec::new();

        // The hidden RP2040 HID channel takes highest priority for security and stability.
        if let Ok(api) = HidApi::new() {
            if api.device_list().any(is_rp2040_hidden_bridge) {
                controllers.push(RP2040_HID_ID.to_string());
            }
        }

        // Direct ESP32 COM ports remain available as secondary debug/programming options.
        if let Ok(ports) = serialport::available_ports() {
            for port in ports {
                if let SerialPortType::UsbPort(info) = port.port_type {
                    if matches!(info.vid, 0x1A86 | 0x10C4 | 0x303A) {
                        controllers.push(port.port_name);
                    }
                }
            }
        }
        controllers
    }

    pub fn attach(&mut self, port: &str) -> Result<String, String> {
        self.detach();
        if port != RP2040_HID_ID {
            let stream = serialport::new(port, 115200)
                .timeout(Duration::from_millis(50))
                .open()
                .map_err(|error| format!("Cannot open ESP32 interface {port}: {error}"))?;
            self.active_stream = Some(ControllerTransport::DirectEsp32(stream));
            self.device_path = port.to_string();
            return Ok(format!("Controller synchronized directly on ESP32 {port}"));
        }
        let api = HidApi::new().map_err(|error| format!("Cannot enumerate the RP2040 HID bridge: {error}"))?;
        let device = api.device_list()
            .filter(|device| is_rp2040_hidden_bridge(device))
            .find_map(|device_info| device_info.open_device(&api).ok())
            .ok_or_else(|| "RP2040 HID bridge was not found. Connect the RP2040 USB cable.".to_string())?;
        Self::hid_reset_link(&device)?;
        self.active_stream = Some(ControllerTransport::Rp2040Hid(device));
        self.device_path = port.to_string();
        Ok("Controller synchronized through RP2040 HID bridge".to_string())
    }

    pub fn detach(&mut self) {
        self.active_stream = None;
        self.device_path.clear();
    }

    pub fn is_active(&self) -> bool {
        self.active_stream.is_some()
    }

    pub fn transmit_packet(&mut self, payload: &str) -> Result<(), String> {
        let mut buf = payload.to_string();
        if !buf.ends_with('\n') && !buf.ends_with('\r') {
            buf.push('\n');
        }
        match self.active_stream.as_mut() {
            Some(ControllerTransport::Rp2040Hid(device)) => {
                if let Err(error) = Self::hid_send_line(device, buf.as_bytes()) {
                    self.active_stream = None;
                    return Err(error);
                }
                Ok(())
            }
            Some(ControllerTransport::DirectEsp32(stream)) => {
                stream.write_all(buf.as_bytes())
                    .map_err(|error| format!("ESP32 serial write failed: {error}"))?;
                stream.flush().map_err(|error| format!("ESP32 serial flush failed: {error}"))?;
                Ok(())
            }
            None => Err("Controller disconnected".to_string()),
        }
    }

    #[allow(dead_code)]
    pub fn dispatch_vector(&mut self, delta_x: i32, delta_y: i32) -> Result<(), String> {
        if delta_x != 0 || delta_y != 0 {
            let cmd = format!("M {} {}\n", delta_x, delta_y);
            self.transmit_packet(&cmd)?;
        }
        Ok(())
    }

    /// Writes a single hot parameter to NVS on the device.
    /// Sends `S key value\n` and expects `PM1 PARAM_OK key` back.
    /// Takes ~1-2 ms - suitable for background fire-and-forget writes.
    pub fn set_hot_param(&mut self, key: &str, value: &str) -> Result<(), String> {
        let cmd = format!("S {} {}\n", key, value);
        let reply = self.request_line(&cmd)?;
        let expected = format!("PM1 PARAM_OK {}", key);
        if reply.trim() != expected {
            return Err(format!("Unexpected hot-param reply for {key}: {reply}"));
        }
        Ok(())
    }

    /// Loads all hot parameters stored in NVS on the device.
    /// Sends `L\n` and parses the `PM1 PARAMS n ... PM1 PARAMS END` response.
    pub fn load_hot_params(&mut self) -> Result<std::collections::BTreeMap<String, String>, String> {
        self.load_hot_params_with_timeout(PM1_REPLY_TIMEOUT)
    }

    pub fn load_hot_params_fast(&mut self) -> Result<std::collections::BTreeMap<String, String>, String> {
        self.load_hot_params_with_timeout(Duration::from_millis(350))
    }

    fn load_hot_params_with_timeout(&mut self, timeout: Duration) -> Result<std::collections::BTreeMap<String, String>, String> {
        let header = self.request_line_timeout("L", timeout)?;
        let count: usize = header
            .strip_prefix("PM1 PARAMS ")
            .and_then(|rest| rest.trim().parse().ok())
            .ok_or_else(|| format!("Unexpected hot-params header: {header}"))?;

        let mut params = std::collections::BTreeMap::new();
        for _ in 0..count {
            let line = self.read_response_line_timeout(timeout)?;
            let (key, value) = line
                .split_once(' ')
                .ok_or_else(|| format!("Malformed hot-param line: {line}"))?;
            params.insert(key.to_string(), value.to_string());
        }
        let end = self.read_response_line_timeout(timeout)?;
        if end.trim() != "PM1 PARAMS END" {
            return Err(format!("Missing PM1 PARAMS END, got: {end}"));
        }
        Ok(params)
    }

    /// Reads the execution state that is currently active in ESP32 RAM.  It
    /// can differ from an older archive when Macro pause was pressed while the
    /// desktop was closed, so this is deliberately separate from `L`.
    pub fn runtime_macro_enabled(&mut self) -> Result<bool, String> {
        Ok(self.runtime_state()?.macro_enabled)
    }

    /// Reads the live execution state owned by the ESP32.  This is separate
    /// from the persisted `L` parameters because a profile bind or pause can
    /// change RAM state without changing the stored configuration.
    pub fn runtime_state(&mut self) -> Result<RuntimeState, String> {
        parse_runtime_state(&self.request_line("T")?)
    }

    pub fn runtime_state_fast(&mut self) -> Result<RuntimeState, String> {
        parse_runtime_state(&self.request_line_timeout("T", Duration::from_millis(350))?)
    }

    pub fn device_capabilities(&mut self) -> Result<DeviceCapabilities, String> {
        parse_pm1_caps(&self.request_line("Q")?)
    }

    pub fn save_profile_firmware(&mut self, bytes: &[u8]) -> Result<(), String> {
        if bytes.is_empty() {
            return Err("Profile firmware package is empty.".to_string());
        }
        let checksum = crate::device_state::crc32(bytes);
        let current = parse_profile_firmware_caps(&self.request_line("V")?)?;
        if current.length == bytes.len() as u64 && current.crc32 == checksum {
            return Ok(());
        }
        let ready = self.request_line(&format!("U {} {checksum}", bytes.len()))?;
        self.expect_prefix(&ready, "PM1 FW_READY")?;
        for chunk in bytes.chunks(PM1_CHUNK_RAW_BYTES) {
            let accepted = self.request_line(&format!("X {}", BASE64_STANDARD.encode(chunk)))?;
            self.expect_prefix(&accepted, "PM1 FW_NEXT")?;
        }
        let completed = self.request_line("Y")?;
        let expected = format!("PM1 FW_SAVED {} {checksum}", bytes.len());
        if completed != expected {
            return Err(format!("Controller did not confirm profile firmware save: {completed}"));
        }
        Ok(())
    }

    /// Discards a partially delivered response before a new archive transfer.
    /// HID sessions use the bridge reset handshake; direct serial sessions
    /// clear only bytes already waiting in the input buffer.
    pub fn recover_transport(&mut self) -> Result<(), String> {
        match self.active_stream.as_mut() {
            Some(ControllerTransport::Rp2040Hid(device)) => Self::hid_reset_link(device),
            Some(ControllerTransport::DirectEsp32(stream)) => stream
                .clear(ClearBuffer::Input)
                .map_err(|error| format!("ESP32 serial buffer reset failed: {error}")),
            None => Err("Controller disconnected".to_string()),
        }
    }

    /// Reads the active prepared package directly from the ESP32. This is
    /// deliberately independent from the cold settings archive, so profiles
    /// survive a configuration reset without a PC-side cache.
    pub fn load_profile_firmware(&mut self) -> Result<Option<Vec<u8>>, String> {
        let header = self.request_line("F")?;
        if header == "PM1 FW_EMPTY" {
            return Ok(None);
        }
        let values: Vec<_> = header.split_whitespace().collect();
        if values.len() != 4 || values[0] != "PM1" || values[1] != "FWDATA" {
            return Err(format!("Unexpected profile firmware response: {header}"));
        }
        let expected_length: usize = values[2]
            .parse()
            .map_err(|_| "Invalid controller profile firmware length.".to_string())?;
        let expected_crc: u32 = values[3]
            .parse()
            .map_err(|_| "Invalid controller profile firmware checksum.".to_string())?;
        let mut bytes = Vec::with_capacity(expected_length);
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
                return Err("Controller profile firmware exceeds its announced length.".to_string());
            }
            bytes.extend_from_slice(&chunk);
        }
        if bytes.len() != expected_length {
            return Err(format!(
                "Controller profile firmware length mismatch: expected {expected_length}, received {}.",
                bytes.len()
            ));
        }
        if crate::device_state::crc32(&bytes) != expected_crc {
            return Err("Controller profile firmware checksum mismatch.".to_string());
        }
        Ok(Some(bytes))
    }

    #[allow(dead_code)]
    pub fn save_device_archive(&mut self, bytes: &[u8]) -> Result<DeviceCapabilities, String> {
        self.save_device_archive_with_progress(bytes, |_, _| {})
    }

    pub fn save_device_archive_with_progress<F: FnMut(usize, usize)>(
        &mut self,
        bytes: &[u8],
        mut progress: F,
    ) -> Result<DeviceCapabilities, String> {
        let capabilities = self.device_capabilities()?;
        check_capacity(bytes.len() as u64, capabilities)?;
        let checksum = crate::device_state::crc32(bytes);
        let ready = self.request_line(&format!("W {} {checksum}", bytes.len()))?;
        self.expect_prefix(&ready, "PM1 READY")?;
        progress(0, bytes.len());
        let mut completed_bytes = 0;
        for chunk in bytes.chunks(PM1_CHUNK_RAW_BYTES) {
            let accepted = self.request_line(&format!("D {}", BASE64_STANDARD.encode(chunk)))?;
            self.expect_prefix(&accepted, "PM1 NEXT")?;
            completed_bytes += chunk.len();
            progress(clamp_transfer_progress(completed_bytes, bytes.len()).0, bytes.len());
        }
        let completed = self.request_line("E")?;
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
        mut progress: F,
    ) -> Result<Option<Vec<u8>>, String> {
        let header = self.request_line("G")?;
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
        self.request_line_timeout(request, PM1_REPLY_TIMEOUT)
    }

    fn request_line_timeout(&mut self, request: &str, timeout: Duration) -> Result<String, String> {
        self.transmit_packet(request)?;
        self.read_response_line_timeout(timeout)
    }

    fn expect_prefix(&self, line: &str, prefix: &str) -> Result<(), String> {
        if line.starts_with(prefix) {
            Ok(())
        } else {
            Err(format!("Unexpected controller reply: {line}"))
        }
    }

    fn read_response_line(&mut self) -> Result<String, String> {
        match self.active_stream.as_mut() {
            Some(ControllerTransport::Rp2040Hid(device)) => Self::hid_read_line_with_timeout(device, PM1_HID_REPLY_TIMEOUT),
            Some(ControllerTransport::DirectEsp32(stream)) => Self::serial_read_line_with_timeout(stream, PM1_REPLY_TIMEOUT),
            None => Err("Controller disconnected".to_string()),
        }
    }

    fn read_response_line_timeout(&mut self, timeout: Duration) -> Result<String, String> {
        match self.active_stream.as_mut() {
            Some(ControllerTransport::Rp2040Hid(device)) => Self::hid_read_line_with_timeout(device, timeout),
            Some(ControllerTransport::DirectEsp32(stream)) => Self::serial_read_line_with_timeout(stream, timeout),
            None => Err("Controller disconnected".to_string()),
        }
    }

    fn serial_read_line_with_timeout(stream: &mut Box<dyn SerialPort>, timeout: Duration) -> Result<String, String> {
        let deadline = Instant::now() + timeout;
        let mut output = Vec::with_capacity(96);
        while Instant::now() < deadline {
            let mut byte = [0_u8; 1];
            match stream.read(&mut byte) {
                Ok(1) if byte[0] == b'\n' || byte[0] == b'\r' => {
                    if !output.is_empty() {
                        return String::from_utf8(output)
                            .map_err(|_| "ESP32 sent a non-text response.".to_string());
                    }
                }
                Ok(1) => {
                    if output.len() >= PM1_MAX_LINE_BYTES {
                        return Err("ESP32 response is too long.".to_string());
                    }
                    output.push(byte[0]);
                }
                Ok(_) => {}
                Err(error) if matches!(error.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock) => {}
                Err(error) => return Err(format!("ESP32 serial read failed: {error}")),
            }
        }
        Err("ESP32 did not answer in time.".to_string())
    }

    fn hid_send_line(device: &HidDevice, bytes: &[u8]) -> Result<(), String> {
        if bytes.len() > PM1_MAX_LINE_BYTES {
            return Err("Controller command is too long.".to_string());
        }
        for (index, part) in bytes.chunks(HID_FRAGMENT_BYTES).enumerate() {
            let mut report = [0_u8; HID_REPORT_BYTES];
            report[0] = HID_REPORT_ID;
            report[1] = (if index == 0 { HID_FLAG_START } else { 0 })
                | (if (index + 1) * HID_FRAGMENT_BYTES >= bytes.len() { HID_FLAG_END } else { 0 });
            report[2] = part.len() as u8;
            report[3..3 + part.len()].copy_from_slice(part);
            let mut write_buf = [0_u8; 65];
            write_buf[0] = 0x00;
            write_buf[1..65].copy_from_slice(&report);
            device.write(&write_buf)
                .map_err(|error| format!("RP2040 HID write failed: {error}"))?;
        }
        Ok(())
    }

    fn hid_reset_link(device: &HidDevice) -> Result<(), String> {
        // Clear fragments left by an interrupted desktop session before the
        // first PM1 command. The RP2040 forwards this as a low-level reset
        // frame so ESP32 also aborts any retransmission that was waiting for
        // an ACK from the previous session.
        let mut report = [0_u8; HID_REPORT_BYTES];
        report[0] = HID_REPORT_ID;
        report[1] = HID_FLAG_RESET;
        report[2] = 0;
        let mut write_buf = [0_u8; 65];
        write_buf[0] = 0x00;
        write_buf[1..65].copy_from_slice(&report);
        device.write(&write_buf)
            .map_err(|error| format!("RP2040 HID reset failed: {error}"))?;
        let deadline = Instant::now() + Duration::from_secs(2);
        while Instant::now() < deadline {
            let mut read_buf = [0_u8; 65];
            let received = device.read_timeout(&mut read_buf, 50)
                .map_err(|error| format!("RP2040 HID reset read failed: {error}"))?;
            if received == 0 {
                continue;
            }
            if let Ok(response) = periph_manager::buffer_norm::normalize_hid_read(&read_buf, received) {
                if response.len() >= 3 && response[0] == HID_REPORT_ID &&
                    response[1] == HID_FLAG_RESET && response[2] == 0 {
                    return Ok(());
                }
            }
        }
        Err("RP2040 HID bridge did not confirm session reset. Load the current bridge firmware and reconnect it.".to_string())
    }

    fn hid_read_line_with_timeout(device: &HidDevice, timeout: Duration) -> Result<String, String> {
        let deadline = Instant::now() + timeout;
        let mut output = Vec::with_capacity(96);
        let mut started = false;
        while Instant::now() < deadline {
            let remaining_ms = (deadline.saturating_duration_since(Instant::now()).as_millis() as i32).max(1);
            let mut read_buf = [0_u8; 65];
            let received = device.read_timeout(&mut read_buf, remaining_ms)
                .map_err(|error| format!("RP2040 HID read failed: {error}"))?;
            if received == 0 {
                continue;
            }
            let report = match periph_manager::buffer_norm::normalize_hid_read(&read_buf, received) {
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
            }
            if !started {
                continue;
            }
            if output.len() + count > PM1_MAX_LINE_BYTES {
                return Err("Controller response is too long.".to_string());
            }
            output.extend_from_slice(&report[3..3 + count]);
            if flags & HID_FLAG_END != 0 {
                while matches!(output.last(), Some(b'\n' | b'\r')) {
                    output.pop();
                }
                return String::from_utf8(output).map_err(|_| "Controller sent a non-text response.".to_string());
            }
        }
        Err("Controller did not answer in time.".to_string())
    }
}

pub type SharedBus = Arc<Mutex<BusInterface>>;

#[cfg(test)]
mod tests {
    use super::{check_capacity, clamp_transfer_progress, parse_pm1_caps, parse_runtime_state, DeviceCapabilities};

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
    fn runtime_state_preserves_profile_names_with_spaces() {
        let state = parse_runtime_state("PM1 RUNTIME enabled=0 streaming=1 active=PROTOTYPE 17")
            .expect("runtime state parses");
        assert!(!state.macro_enabled);
        assert!(state.streaming);
        assert_eq!(state.active_profile, "PROTOTYPE 17");
    }
}
