import sys

def modify_file(filepath):
    with open(filepath, 'r', encoding='utf-8') as f:
        lines = f.readlines()

    new_lines = []
    skip = False
    brace_level = 0
    
    for line in lines:
        if line.startswith('use hidapi::{HidApi, HidDevice};'):
            continue
            
        if line.strip() == 'Rp2040Hid(HidDevice),':
            continue
            
        if line.strip() == 'pub fn scan_controllers() -> Vec<String> {':
            skip = True
            brace_level = 1
            new_lines.append(line)
            new_lines.append("""        let mut usb_devices = Vec::new();
        let mut legacy_devices = Vec::new();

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
                            legacy_devices.push(p.port_name.clone());
                        }
                    }
                    _ => legacy_devices.push(p.port_name.clone()),
                }
            }
        }
        usb_devices.append(&mut legacy_devices);
        usb_devices
""")
            continue
            
        if skip:
            brace_level += line.count('{')
            brace_level -= line.count('}')
            if brace_level == 0:
                skip = False
                new_lines.append('    }\n')
            continue
            
        if line.strip() == 'fn is_rp2040_hidden_bridge(device: &hidapi::DeviceInfo) -> bool {':
            skip = True
            brace_level = 1
            continue

        if line.strip() == 'fn hid_send_line(device: &HidDevice, bytes: &[u8]) -> Result<(), String> {':
            skip = True
            brace_level = 1
            continue

        if line.strip() == 'fn hid_reset_link(device: &HidDevice) -> Result<(), String> {':
            skip = True
            brace_level = 1
            # remove #[allow(dead_code)] from previous line
            if new_lines[-1].strip() == '#[allow(dead_code)]':
                new_lines.pop()
            continue

        if line.strip() == 'fn hid_read_line_with_timeout(device: &HidDevice, timeout: Duration, abort: &AtomicBool) -> Result<String, String> {':
            skip = True
            brace_level = 1
            continue
            
        new_lines.append(line)

    text = ''.join(new_lines)
    
    # Console matching
    text = text.replace('let source = if matches!(self.active_stream, Some(ControllerTransport::Rp2040Hid(_))) {\n                ConsoleSource::Hid\n            } else {\n                ConsoleSource::Serial\n            };', 'let source = ConsoleSource::Serial;')
    text = text.replace('if matches!(self.active_stream, Some(ControllerTransport::Rp2040Hid(_))) && !self.events_enabled {', 'if false {')

    import re
    # attach matching for HID (remove the HID branch)
    hid_attach_re = r'        if port\.starts_with\("HID:"\) \|\| port\.to_uppercase\(\) == "RP2040_HID" \{.*?return Err\(error\);\n        \}\n'
    text = re.sub(hid_attach_re, '', text, flags=re.DOTALL)

    # send_raw
    send_raw_re = r'            Some\(ControllerTransport::Rp2040Hid\(device\)\) => \{.*?\n            \}\n'
    text = re.sub(send_raw_re, '', text, flags=re.DOTALL)

    # reader thread
    reader_re = r'            ReaderTransport::Rp2040Hid\(device\) => BusInterface::hid_read_line_with_timeout\(.*?\),\n'
    text = re.sub(reader_re, '', text)

    with open(filepath, 'w', encoding='utf-8') as f:
        f.write(text)

modify_file('src/port_bus.rs')
