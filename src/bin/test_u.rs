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
    println!("Sending {}", u_cmd.trim());
    p.write_all(u_cmd.as_bytes()).unwrap();

    let deadline = Instant::now() + Duration::from_secs(5);
    let mut buf = [0; 512];
    loop {
        if let Ok(n) = p.read(&mut buf) {
            println!("Response: {:?}", std::str::from_utf8(&buf[..n]));
            break;
        }
        if Instant::now() > deadline {
            println!("No response after 5 seconds");
            break;
        }
    }
}
