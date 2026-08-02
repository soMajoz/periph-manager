use std::io::Write;
use std::sync::Arc;
use std::time::Duration;
use parking_lot::Mutex;
use serialport::{SerialPort, SerialPortType};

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
}

pub type SharedBus = Arc<Mutex<BusInterface>>;
