use std::collections::BTreeMap;
use std::fs;

const USB_DESCRIPTORS: &str = "firmware/rp2040_mouse_bridge/src/usb_descriptors.c";
const XINPUT_DESCRIPTORS: &str = "firmware/rp2040_mouse_bridge/src/xinput_descriptors.c";
const XINPUT_DEVICE: &str = "firmware/rp2040_mouse_bridge/src/xinput_device.c";

fn strip_c_comments(source: &str) -> String {
    let mut output = String::with_capacity(source.len());
    let bytes = source.as_bytes();
    let mut index = 0;
    while index < bytes.len() {
        if bytes[index..].starts_with(b"//") {
            index += 2;
            while index < bytes.len() && bytes[index] != b'\n' {
                index += 1;
            }
        } else if bytes[index..].starts_with(b"/*") {
            index += 2;
            while index + 1 < bytes.len() && !bytes[index..].starts_with(b"*/") {
                index += 1;
            }
            index = (index + 2).min(bytes.len());
        } else {
            output.push(bytes[index] as char);
            index += 1;
        }
    }
    output
}

fn parse_byte_array(source: &str, name: &str) -> Vec<u8> {
    let source = strip_c_comments(source);
    let declaration = format!("const uint8_t {name}[");
    let start = source
        .find(&declaration)
        .unwrap_or_else(|| panic!("byte array {name} is missing"));
    let body_start = source[start..]
        .find('{')
        .map(|offset| start + offset + 1)
        .expect("byte array must have an initializer");
    let body_end = source[body_start..]
        .find('}')
        .map(|offset| body_start + offset)
        .expect("byte array initializer must terminate");

    source[body_start..body_end]
        .split(',')
        .filter_map(|token| {
            let token = token.trim();
            if token.is_empty() {
                return None;
            }
            let value = if let Some(hex) = token
                .strip_prefix("0x")
                .or_else(|| token.strip_prefix("0X"))
            {
                u16::from_str_radix(hex, 16)
                    .unwrap_or_else(|_| panic!("{name} contains non-byte token {token:?}"))
            } else {
                token
                    .parse::<u16>()
                    .unwrap_or_else(|_| panic!("{name} contains non-byte token {token:?}"))
            };
            assert!(
                value <= u8::MAX as u16,
                "{name} byte {value} is out of range"
            );
            Some(value as u8)
        })
        .collect()
}

#[derive(Debug)]
struct DescriptorTree {
    device: Vec<u8>,
    configuration: Vec<u8>,
    interfaces: BTreeMap<u8, (u8, u8, u8)>,
    interface_associations: Vec<(u8, u8, u8, u8, u8)>,
    endpoints: Vec<(u8, u16)>,
    class_descriptors: BTreeMap<u8, Vec<Vec<u8>>>,
}

impl DescriptorTree {
    fn parse(device: Vec<u8>, configuration: Vec<u8>) -> Self {
        assert_eq!(device.len(), 18, "USB device descriptor length");
        assert_eq!(device[0..2], [18, 1], "USB device descriptor header");
        assert!(
            configuration.len() >= 9,
            "configuration descriptor is truncated"
        );
        assert_eq!(
            configuration[0..2],
            [9, 2],
            "configuration descriptor header"
        );
        assert_eq!(
            u16::from_le_bytes([configuration[2], configuration[3]]) as usize,
            configuration.len(),
            "wTotalLength must describe the emitted bytes"
        );

        let mut interfaces = BTreeMap::new();
        let mut interface_associations = Vec::new();
        let mut endpoints = Vec::new();
        let mut class_descriptors: BTreeMap<u8, Vec<Vec<u8>>> = BTreeMap::new();
        let mut current_interface = None;
        let mut offset = 9;
        while offset < configuration.len() {
            let length = configuration[offset] as usize;
            assert!(length >= 2, "zero/short descriptor at offset {offset}");
            assert!(
                offset + length <= configuration.len(),
                "descriptor at offset {offset} overruns the configuration"
            );
            let descriptor = &configuration[offset..offset + length];
            match descriptor[1] {
                11 => {
                    assert_eq!(length, 8, "interface association descriptor length");
                    interface_associations.push((
                        descriptor[2],
                        descriptor[3],
                        descriptor[4],
                        descriptor[5],
                        descriptor[6],
                    ));
                    current_interface = None;
                }
                4 => {
                    assert!(length >= 9, "interface descriptor is truncated");
                    current_interface = Some(descriptor[2]);
                    interfaces.insert(descriptor[2], (descriptor[5], descriptor[6], descriptor[7]));
                }
                5 => {
                    assert!(length >= 7, "endpoint descriptor is truncated");
                    endpoints.push((
                        descriptor[2],
                        u16::from_le_bytes([descriptor[4], descriptor[5]]),
                    ));
                }
                _ => {
                    if let Some(interface) = current_interface {
                        class_descriptors
                            .entry(interface)
                            .or_default()
                            .push(descriptor.to_vec());
                    }
                }
            }
            offset += length;
        }

        Self {
            device,
            configuration,
            interfaces,
            interface_associations,
            endpoints,
            class_descriptors,
        }
    }

    fn device_vid_pid(&self) -> (u16, u16) {
        (
            u16::from_le_bytes([self.device[8], self.device[9]]),
            u16::from_le_bytes([self.device[10], self.device[11]]),
        )
    }

    fn interface_numbers(&self) -> Vec<u8> {
        self.interfaces.keys().copied().collect()
    }

    fn interface_triplet(&self, interface: u8) -> (u8, u8, u8) {
        self.interfaces[&interface]
    }

    fn endpoint_addresses(&self) -> Vec<u8> {
        self.endpoints.iter().map(|(address, _)| *address).collect()
    }

    fn xinput_in_packet_size(&self) -> u16 {
        self.endpoints
            .iter()
            .find_map(|(address, size)| (*address == 0x84).then_some(*size))
            .expect("XInput IN endpoint 0x84 is missing")
    }

    fn xinput_payload_size(&self) -> u8 {
        let descriptor = self.class_descriptors[&3]
            .iter()
            .find(|descriptor| descriptor.len() == 17 && descriptor[1] == 0x21)
            .expect("17-byte XInput control descriptor is missing");
        assert_eq!(descriptor[6], 0x84, "control descriptor IN endpoint");
        descriptor[7]
    }
}

fn ms_compatible_id(descriptor: &[u8], interface: u8) -> [u8; 8] {
    assert_eq!(descriptor.len(), 40, "MS OS 1.0 compatible-ID length");
    assert_eq!(u32::from_le_bytes(descriptor[0..4].try_into().unwrap()), 40);
    assert_eq!(
        u16::from_le_bytes(descriptor[4..6].try_into().unwrap()),
        0x0100
    );
    assert_eq!(
        u16::from_le_bytes(descriptor[6..8].try_into().unwrap()),
        0x0004
    );
    assert_eq!(descriptor[8], 1, "exactly one compatible-ID function");
    assert_eq!(descriptor[16], interface, "compatible-ID interface number");
    descriptor[18..26].try_into().unwrap()
}

#[test]
fn full_xinput_descriptor_tree_matches_windows_contract() {
    let usb = fs::read_to_string(USB_DESCRIPTORS).expect("USB descriptor source should exist");
    let xinput = fs::read_to_string(XINPUT_DESCRIPTORS)
        .expect("XInput descriptor source should exist after replacing generic MI_03");
    let tree = DescriptorTree::parse(
        parse_byte_array(&usb, "device_descriptor"),
        parse_byte_array(&xinput, "configuration_descriptor_full"),
    );

    assert_eq!(tree.device_vid_pid(), (0x046d, 0xc08b));
    assert_eq!(tree.interface_numbers(), vec![0, 1, 2, 3, 4, 5, 6]);
    assert_eq!(tree.configuration[4], 7, "bNumInterfaces");
    assert_eq!(tree.interface_triplet(3), (0xff, 0x5d, 0x01));
    assert_eq!(tree.interface_triplet(4), (0xff, 0x5d, 0x03));
    assert_eq!(tree.interface_triplet(5), (0xff, 0x5d, 0x02));
    assert_eq!(tree.interface_triplet(6), (0xff, 0xfd, 0x13));
    assert_eq!(
        tree.interface_associations,
        vec![(3, 4, 0xff, 0x5d, 0x01)],
        "Windows must receive the four XInput interfaces as one function"
    );
    assert_eq!(
        tree.endpoint_addresses(),
        vec![0x81, 0x02, 0x82, 0x83, 0x04, 0x84, 0x05, 0x85, 0x06, 0x86, 0x87]
    );
    assert_eq!(tree.xinput_in_packet_size(), 32);
    assert_eq!(tree.xinput_payload_size(), 20);

    let compatible_id = parse_byte_array(&xinput, "pm_ms_os_10_compat_id_descriptor");
    assert_eq!(ms_compatible_id(&compatible_id, 3), *b"XUSB10\0\0");
    assert_eq!(
        &compatible_id[26..34],
        &[0; 8],
        "sub-compatible ID must be empty"
    );
}

#[test]
fn hid_only_descriptor_physically_removes_the_xinput_function() {
    let usb = fs::read_to_string(USB_DESCRIPTORS).expect("USB descriptor source should exist");
    let xinput = fs::read_to_string(XINPUT_DESCRIPTORS).expect("XInput descriptor source");
    let tree = DescriptorTree::parse(
        parse_byte_array(&usb, "device_descriptor"),
        parse_byte_array(&xinput, "configuration_descriptor_hid_only"),
    );

    assert_eq!(tree.configuration.len(), 91);
    assert_eq!(tree.configuration[4], 3, "bNumInterfaces");
    assert_eq!(tree.interface_numbers(), vec![0, 1, 2]);
    assert!(tree.interface_associations.is_empty());
    assert_eq!(tree.endpoint_addresses(), vec![0x81, 0x02, 0x82, 0x83]);

    let bridge = fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c")
        .expect("RP2040 bridge source");
    assert!(bridge.contains("tud_disconnect()"));
    assert!(bridge.contains("pm_usb_set_xinput_enabled(requested_xinput_enabled)"));
    assert!(bridge.contains("tud_connect()"));
}

#[test]
fn xinput_revision_forces_windows_to_requery_the_os_descriptor() {
    let usb = fs::read_to_string(USB_DESCRIPTORS).expect("USB descriptor source should exist");
    let device = parse_byte_array(&usb, "device_descriptor");

    // Revision 0x2703 shipped before the Microsoft OS descriptor existed.
    // Windows caches that negative probe under usbflags by VID/PID/revision,
    // so the XInput-capable descriptor must use a new revision.
    assert_eq!(u16::from_le_bytes([device[12], device[13]]), 0x2704);
}

#[test]
fn existing_hid_report_descriptors_keep_their_captured_identity() {
    let usb = fs::read_to_string(USB_DESCRIPTORS).expect("USB descriptor source should exist");
    let mouse = parse_byte_array(&usb, "hid_report_desc_mi00");
    let private = parse_byte_array(&usb, "hid_report_desc_mi01");
    let keyboard = parse_byte_array(&usb, "hid_report_desc_mi02");

    assert_eq!(mouse.len(), 73);
    assert_eq!(
        &mouse[..10],
        &[0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00]
    );
    assert_eq!(&mouse[mouse.len() - 2..], &[0xc0, 0xc0]);

    assert_eq!(private.len(), 187);
    assert!(private
        .windows(7)
        .any(|bytes| bytes == [0x85, 0x11, 0x09, 0x02, 0x15, 0x00, 0x26]));
    assert!(private
        .windows(4)
        .any(|bytes| bytes == [0x75, 0x08, 0x95, 0x13]));

    assert_eq!(keyboard.len(), 63);
    assert_eq!(
        &keyboard[..8],
        &[0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07]
    );
    assert!(keyboard
        .windows(8)
        .any(|bytes| bytes == [0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02]));
}

#[test]
fn xinput_transfers_leave_claim_ownership_with_tinyusb() {
    let driver =
        fs::read_to_string(XINPUT_DEVICE).expect("XInput device driver source should exist");

    assert!(driver.contains("usbd_edpt_claim"));
    assert!(driver.contains("usbd_edpt_xfer"));
    assert!(
        !driver.contains("usbd_edpt_release"),
        "TinyUSB releases a claimed endpoint when its transfer completes"
    );
}
