use std::io::{ErrorKind, Read, Write};
use std::sync::Arc;
use std::time::{Duration, Instant};
use base64::engine::general_purpose::STANDARD as BASE64_STANDARD;
use base64::Engine;
use parking_lot::Mutex;
use serialport::{SerialPort, SerialPortType};

const PM1_CHUNK_RAW_BYTES: usize = 180;
const PM1_MAX_LINE_BYTES: usize = 512;
const PM1_REPLY_TIMEOUT: Duration = Duration::from_secs(3);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DeviceCapabilities {
    pub total_bytes: u64,
    pub free_bytes: u64,
    pub active_length: u64,
    pub active_crc32: u32,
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
    active_stream: Option<Box<dyn SerialPort>>,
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

        if let Ok(ports) = serialport::available_ports() {
            for p in ports {
                if p.port_name.to_uppercase() == "COM1" {
                    continue; // Skip static motherboard bus
                }
                match &p.port_type {
                    SerialPortType::UsbPort(info) => {
                        // Prioritize high-speed controllers (CH343 / CP2102 / ESP32-S3 / Corsair HID)
                        if info.vid == 0x1A86 || info.vid == 0x303A || info.vid == 0x1B1C || info.vid == 0x2341 {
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
        match serialport::new(port, 115200)
            .timeout(Duration::from_millis(50))
            .open()
        {
            Ok(p) => {
                self.active_stream = Some(p);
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

    pub fn is_active(&self) -> bool {
        self.active_stream.is_some()
    }

    pub fn transmit_packet(&mut self, payload: &str) -> Result<(), String> {
        if let Some(stream) = &mut self.active_stream {
            let mut buf = payload.to_string();
            if !buf.ends_with('\n') && !buf.ends_with('\r') {
                buf.push('\n');
            }
            if let Err(e) = stream.write_all(buf.as_bytes()) {
                self.active_stream = None;
                return Err(format!("Stream fault: {}", e));
            }
            let _ = stream.flush();
            Ok(())
        } else {
            Err("Controller disconnected".to_string())
        }
    }

    pub fn dispatch_vector(&mut self, delta_x: i32, delta_y: i32) -> Result<(), String> {
        if delta_x != 0 || delta_y != 0 {
            let cmd = format!("M {} {}\n", delta_x, delta_y);
            self.transmit_packet(&cmd)?;
        }
        Ok(())
    }

    pub fn device_capabilities(&mut self) -> Result<DeviceCapabilities, String> {
        parse_pm1_caps(&self.request_line("Q")?)
    }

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
        let deadline = Instant::now() + PM1_REPLY_TIMEOUT;
        let mut output = Vec::with_capacity(96);
        let Some(stream) = &mut self.active_stream else { return Err("Controller disconnected".to_string()); };
        while Instant::now() < deadline {
            let mut byte = [0_u8; 1];
            match stream.read(&mut byte) {
                Ok(1) if byte[0] == b'\n' || byte[0] == b'\r' => {
                    if !output.is_empty() { return String::from_utf8(output).map_err(|_| "Controller sent a non-text response.".to_string()); }
                }
                Ok(1) => {
                    if output.len() >= PM1_MAX_LINE_BYTES { return Err("Controller response is too long.".to_string()); }
                    output.push(byte[0]);
                }
                Ok(_) => {}
                Err(error) if matches!(error.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock) => {}
                Err(error) => return Err(format!("Controller read fault: {error}")),
            }
        }
        Err("Controller did not answer in time.".to_string())
    }
}

pub type SharedBus = Arc<Mutex<BusInterface>>;

#[cfg(test)]
mod tests {
    use super::{check_capacity, clamp_transfer_progress, parse_pm1_caps, DeviceCapabilities};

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
}
