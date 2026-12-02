use serialport;
use std::io::{Read, Write};
use std::time::{Duration, Instant};

fn main() {
    let mut p = serialport::new("COM11", 115200)
        .timeout(Duration::from_millis(50))
        .open()
        .unwrap();
    let _ = p.write_data_terminal_ready(false);
    let _ = p.write_request_to_send(false);
    std::thread::sleep(Duration::from_millis(2000));
    let _ = p.clear(serialport::ClearBuffer::Input);

    let u_cmd = format!("U 6156 12345678\n");
    p.write_all(u_cmd.as_bytes()).unwrap();

    let deadline = Instant::now() + Duration::from_secs(2);
    let mut resp = Vec::new();
    let mut buf = [0; 512];
    while Instant::now() < deadline {
        if let Ok(n) = p.read(&mut buf) {
            resp.extend_from_slice(&buf[..n]);
        }
    }
    println!("Response to U: {:?}", std::str::from_utf8(&resp));

    // Send a 240-byte base64 string
    let payload = "A".repeat(240);
    let x_cmd = format!("X {}\n", payload);
    println!("Sending X with length {}", x_cmd.len());
    p.write_all(x_cmd.as_bytes()).unwrap();

    let deadline = Instant::now() + Duration::from_secs(2);
    let mut resp = Vec::new();
    while Instant::now() < deadline {
        if let Ok(n) = p.read(&mut buf) {
            resp.extend_from_slice(&buf[..n]);
        }
    }
    println!("Response to X: {:?}", std::str::from_utf8(&resp));
}
