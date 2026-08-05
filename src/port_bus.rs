use std::io::{ErrorKind, Read, Write};
use std::sync::Arc;
use std::time::{Duration, Instant};
use base64::engine::general_purpose::STANDARD as BASE64_STANDARD;
use base64::Engine;
use hidapi::{HidApi, HidDevice};
use parking_lot::Mutex;
use serialport::{SerialPort, SerialPortType};

use crate::profile_firmware::ProfileFirmware;

const PM1_CHUNK_RAW_BYTES: usize = 180;
const PM1_MAX_LINE_BYTES: usize = 512;
const PM1_MAX_TRANSFER_BYTES: usize = 3_500_000;
const PM1_REPLY_TIMEOUT: Duration = Duration::from_secs(3);
const PM1_HID_REPLY_TIMEOUT: Duration = Duration::from_millis(1500);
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

fn is_rp2040_hidden_bridge(device: &hidapi::DeviceInfo) -> bool {
    matches!(
        (device.vendor_id(), device.product_id()),
        (0xCAFE, 0x4001) | (0x046D, 0xC08B)
    ) && device.usage_page() == 0xFF00
        // Usage 2 is the long 19-byte MI_01 collection. Usage 1 is the
        // six-byte legacy collection and cannot carry PM1 fragments.
        && device.usage() == 0x0002
        && periph_manager::buffer_norm::is_target_rp2040_bridge(device.serial_number())
}

enum ControllerTransport {
    Rp2040Hid(HidDevice),
    DirectEsp32(Box<dyn SerialPort>),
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
    pub macro_enabled: bool,
    pub streaming: bool,
    pub active_profile: String,
    pub crouching: bool,
    pub keyboard_crouch: bool,
    pub keyboard_ads: bool,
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
}

impl BusInterface {
    pub fn create_instance() -> Self {
        Self {
            active_stream: None,
            device_path: String::new(),
        }
    }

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
                        // Prioritize high-speed controllers (CH343 / CP2102 / ESP32-S3 / Logitech HID)
                        if info.vid == 0x1A86 || info.vid == 0x303A || info.vid == 0x046D || info.vid == 0x2341 {
                            usb_devices.insert(0, p.port_name.clone());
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
        self.detach();
        if port.starts_with("HID:") || port.to_uppercase() == "RP2040_HID" {
            let api = HidApi::new().map_err(|error| format!("HID error: {error}"))?;
            for info in api.device_list() {
                if is_rp2040_hidden_bridge(info) {
                    let device = info.open_device(&api)
                        .map_err(|error| format!("Could not open bridge: {error}"))?;
                    // Start every HID session with the explicit MI_01 reset
                    // handshake. A zero-length probe is not a protocol
                    // frame and leaves stale RP2040/ESP32 UART fragments in
                    // the queue, which later appears as a sync timeout.
                    Self::hid_reset_link(&device)?;
                    self.active_stream = Some(ControllerTransport::Rp2040Hid(device));
                    self.device_path = port.to_string();
                    return Ok(format!("Controller synchronized on {port}"));
                }
            }
            return Err("Bridge device disconnected.".to_string());
        }
        match serialport::new(port, 115200)
            .timeout(Duration::from_millis(50))
            .open()
        {
            Ok(mut p) => {
                let _ = p.write_data_terminal_ready(false);
                let _ = p.write_request_to_send(false);
                std::thread::sleep(Duration::from_millis(1000));
                let _ = p.clear(serialport::ClearBuffer::Input);
                self.active_stream = Some(ControllerTransport::DirectEsp32(p));
                self.device_path = port.to_string();
                Ok(format!("Controller synchronized on {}", port))
            }
            Err(e) => Err(format!("Interface failure on {}: {}", port, e)),
        }
    }

    pub fn detach(&mut self) {
        self.active_stream = None;
        self.device_path.clear();
    }

    /// Releases persistent operating system handles to eliminate open-handle traces in kernel monitoring tables
    /// while preserving device coordinates for automatic transactional re-attachment upon next transmission.
    /// Note: COM port (DirectEsp32) handles remain open to avoid DTR/RTS assertions from triggering ESP32 hardware resets.
    pub fn release_os_handle(&mut self) {
        if matches!(self.active_stream, Some(ControllerTransport::Rp2040Hid(_))) {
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
        self.ensure_attached()?;
        match self.active_stream.as_mut() {
            Some(ControllerTransport::Rp2040Hid(device)) => {
                if let Err(error) = Self::hid_send_line(device, buf.as_bytes()) {
                    self.active_stream = None;
                    self.device_path.clear();
                    return Err(error);
                }
                Ok(())
            }
            Some(ControllerTransport::DirectEsp32(stream)) => {
                if let Err(e) = stream.write_all(buf.as_bytes()) {
                    self.active_stream = None;
                    self.device_path.clear();
                    return Err(format!("Stream fault: {}", e));
                }
                let _ = stream.flush();
                Ok(())
            }
            None => Err("Controller disconnected".to_string()),
        }
    }

    pub fn device_capabilities(&mut self) -> Result<DeviceCapabilities, String> {
        parse_pm1_caps(&self.request_line("Q")?)
    }

    pub fn runtime_status(&mut self) -> Result<ControllerRuntimeStatus, String> {
        parse_runtime_status(&self.request_line("T")?)
    }

    pub fn set_hot_parameter(&mut self, key: &str, value: &str) -> Result<(), String> {
        if key.is_empty() || key.len() > 48 || value.len() > 512 || value.contains(['\r', '\n']) {
            return Err("Controller parameter is unsafe.".to_string());
        }
        let response = self.request_line(&format!("S {key} {value}"))?;
        let expected = format!("PM1 PARAM_OK {key}");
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
        self.transmit_packet(request)?;
        self.read_response_line()
    }

    fn expect_prefix(&self, line: &str, prefix: &str) -> Result<(), String> {
        if line.starts_with(prefix) {
            Ok(())
        } else {
            Err(format!("Unexpected controller reply: {line}"))
        }
    }

    fn read_response_line(&mut self) -> Result<String, String> {
        self.ensure_attached()?;
        let deadline = Instant::now() + Duration::from_secs(4);
        loop {
            let line = match self.active_stream.as_mut() {
                Some(ControllerTransport::Rp2040Hid(device)) => Self::hid_read_line_with_timeout(device, PM1_HID_REPLY_TIMEOUT),
                Some(ControllerTransport::DirectEsp32(stream)) => Self::serial_read_line_with_timeout(stream, PM1_REPLY_TIMEOUT),
                None => return Err("Controller disconnected".to_string()),
            }?;
            let trimmed = line.trim_start();
            if trimmed.is_empty()
                || trimmed.starts_with('\x1b')
                || (trimmed.len() > 2 && trimmed.as_bytes()[1] == b' ' && trimmed.as_bytes()[2] == b'(' && matches!(trimmed.as_bytes()[0], b'I' | b'W' | b'E' | b'D' | b'V'))
                || (!trimmed.starts_with("PM1") && !trimmed.starts_with("F ") && !trimmed.starts_with("D "))
            {
                if Instant::now() >= deadline {
                    return Ok(line);
                }
                continue;
            }
            return Ok(line);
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
                            .map_err(|_| "Controller sent a non-text response.".to_string());
                    }
                }
                Ok(1) => {
                    if output.len() >= PM1_MAX_LINE_BYTES {
                        return Err("Controller response is too long.".to_string());
                    }
                    output.push(byte[0]);
                }
                Ok(_) => {}
                Err(error) if matches!(error.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock) => {}
                Err(error) => return Err(format!("Controller read fault: {error}")),
            }
        }
        Err("Controller did not answer in time.".to_string())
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
            // hidapi expects the report ID in byte zero; the remaining 19
            // bytes are the descriptor's interrupt OUT payload.
            device.write(&report)
                .map_err(|error| format!("RP2040 HID write failed: {error}"))?;
        }
        Ok(())
    }

    #[allow(dead_code)]
    fn hid_reset_link(device: &HidDevice) -> Result<(), String> {
        let mut report = [0_u8; HID_REPORT_BYTES];
        report[0] = HID_REPORT_ID;
        report[1] = HID_RESET_FLAG;
        report[2] = 0;
        device.write(&report)
            .map_err(|error| format!("RP2040 HID reset failed: {error}"))?;
        let deadline = Instant::now() + Duration::from_millis(600);
        while Instant::now() < deadline {
            let mut read_buf = [0_u8; HID_REPORT_BYTES + 1];
            if let Ok(received) = device.read_timeout(&mut read_buf, 50) {
                if received == 0 {
                    continue;
                }
                if let Ok(response) = periph_manager::buffer_norm::normalize_hid_read(&read_buf, received) {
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

    fn hid_read_line_with_timeout(device: &HidDevice, timeout: Duration) -> Result<String, String> {
        let deadline = Instant::now() + timeout;
        let mut output = Vec::with_capacity(96);
        let mut started = false;
        while Instant::now() < deadline {
            let remaining_ms = (deadline.saturating_duration_since(Instant::now()).as_millis() as i32).max(1);
            let mut read_buf = [0_u8; HID_REPORT_BYTES + 1];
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
    use super::{
        check_capacity, clamp_transfer_progress, parse_pm1_caps, parse_pmfw_data_header,
        parse_runtime_status,
        DeviceCapabilities,
    };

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

fn parse_runtime_status(line: &str) -> Result<ControllerRuntimeStatus, String> {
    let payload = line
        .strip_prefix("PM1 RUNTIME ")
        .ok_or_else(|| format!("Unexpected runtime response: {line}"))?;
    let mut values = std::collections::BTreeMap::new();
    for field in payload.split_whitespace() {
        let (key, value) = field
            .split_once('=')
            .ok_or_else(|| format!("Malformed runtime field: {field}"))?;
        values.insert(key, value);
    }
    let bool_field = |key: &str| match values.get(key).copied() {
        Some("0") => Ok(false),
        Some("1") => Ok(true),
        Some(value) => Err(format!("Invalid runtime flag {key}={value}")),
        None => Err(format!("Missing runtime field {key}")),
    };
    let active_profile = values
        .get("active")
        .filter(|value| !value.is_empty())
        .ok_or_else(|| "Missing runtime field active".to_string())?
        .to_string();
    Ok(ControllerRuntimeStatus {
        macro_enabled: bool_field("enabled")?,
        streaming: bool_field("streaming")?,
        active_profile,
        crouching: bool_field("crouch")?,
        keyboard_crouch: bool_field("k_crouch")?,
        keyboard_ads: bool_field("k_ads")?,
    })
}
