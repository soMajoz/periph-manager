use serialport;
use std::io::{Read, Write};
use std::time::Duration;

fn main() {
    let mut p = serialport::new("COM11", 115200)
        .timeout(Duration::from_millis(500))
        .open()
        .unwrap();
    let _ = p.write_data_terminal_ready(false);
    let _ = p.write_request_to_send(false);
    std::thread::sleep(Duration::from_millis(2000));
    let _ = p.clear(serialport::ClearBuffer::Input);

    println!("Sending L...");
    p.write_all(b"L\n").unwrap();

    std::thread::sleep(Duration::from_millis(500));
    let mut buf = [0; 512];
    if let Ok(n) = p.read(&mut buf) {
        println!("Response L: {:?}", std::str::from_utf8(&buf[..n]));
    } else {
        println!("No response L");
    }

    println!("Sending PM1...");
    p.write_all(b"PM1\n").unwrap();
    std::thread::sleep(Duration::from_millis(500));
    if let Ok(n) = p.read(&mut buf) {
        println!("Response PM1: {:?}", std::str::from_utf8(&buf[..n]));
    } else {
        println!("No response PM1");
    }
}
