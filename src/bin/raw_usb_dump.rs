use std::fs::OpenOptions;
use std::io::Write;

fn main() {
    println!("Scanning for physical Logitech G502 HERO (VID: 0x046D, PID: 0xC08B)...");
    let api = hidapi::HidApi::new().expect("Failed to initialize HidApi");
    let mut count = 0;
    for device in api.device_list() {
        if device.vendor_id() == 0x046D && device.product_id() == 0xC08B {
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
        println!("No physical Logitech G502 HERO device detected. Ensure mouse is plugged in.");
    } else {
        println!("Successfully discovered {} interface nodes.", count);
        // Record enumeration proof to file for specification baseline
        let mut file = OpenOptions::new()
            .create(true)
            .write(true)
            .truncate(true)
            .open("docs/superpowers/specs/raw_g502_enumeration.log")
            .expect("Unable to open log file");
        writeln!(file, "Discovered {} nodes for VID 0x046D / PID 0xC08B", count).unwrap();
    }
}
