//! Read-only integration checks for simultaneous Corsair and bridge presence.
//! The test intentionally never opens a HID handle and never writes a report.

use periph_manager::buffer_norm::is_target_rp2040_bridge;

#[test]
fn test_simultaneous_enumeration_no_touch() {
    let api = hidapi::HidApi::new().expect("HidApi failure");
    let mut bridge_nodes = 0usize;
    let mut physical_nodes = 0usize;

    for device in api.device_list() {
        if device.vendor_id() != 0x1B1C || device.product_id() != 0x1B79 {
            continue;
        }
        let is_bridge = device.usage_page() == 0xFF42
            && device.usage() == 0x0001
            && is_target_rp2040_bridge(device.serial_number());
        if is_bridge {
            bridge_nodes += 1;
        } else {
            physical_nodes += 1;
            println!(
                "No-Touch: skipped VID:PID node interface {:?}, serial {:?}",
                device.interface_number(),
                device.serial_number()
            );
        }
    }

    println!(
        "Read-only enumeration complete: bridge nodes={}, physical/non-target nodes={}",
        bridge_nodes, physical_nodes
    );
}
