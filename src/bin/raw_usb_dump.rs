use std::fs::OpenOptions;
use std::io::Write;

fn main() {
    println!("Scanning for physical Corsair SABRE RGB PRO (VID: 0x1B1C, PID: 0x1B79)...");
    let api = hidapi::HidApi::new().expect("Failed to initialize HidApi");
    let mut count = 0;
    for device in api.device_list() {
        if device.vendor_id() == 0x1B1C && device.product_id() == 0x1B79 {
            println!(
                "Found Interface: {:?}, Usage Page: 0x{:04X}, Usage: 0x{:04X}",
                device.interface_number(),
                device.usage_page(),
                device.usage()
            );
            if let Some(serial) = device.serial_number() {
                println!("  Serial Number: {}", serial);
            }
            count += 1;
        }
    }
    if count == 0 {
        println!("No physical Corsair device detected. Ensure mouse is plugged in.");
    } else {
        println!("Successfully discovered {} interface nodes.", count);
        // Record enumeration proof to file for specification baseline
        let mut file = OpenOptions::new()
            .create(true)
            .write(true)
            .truncate(true)
            .open("docs/superpowers/specs/raw_corsair_enumeration.log")
            .expect("Unable to open log file");
        writeln!(file, "Discovered {} nodes for VID 0x1B1C / PID 0x1B79", count).unwrap();
    }
}
