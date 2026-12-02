use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

const PM1_MAX_RESPONSE_BYTES: usize = 512;

// Mock stream that yields bytes one by one
struct MockStream {
    data: Vec<u8>,
    pos: usize,
}

impl MockStream {
    fn read(&mut self, buf: &mut [u8]) -> Result<usize, std::io::Error> {
        if self.pos < self.data.len() {
            buf[0] = self.data[self.pos];
            self.pos += 1;
            Ok(1)
        } else {
            Err(std::io::Error::new(std::io::ErrorKind::WouldBlock, "block"))
        }
    }
}

fn serial_read_line_with_timeout(
    stream: &mut MockStream,
    timeout: Duration,
    abort: &AtomicBool,
) -> Result<String, String> {
    let mut deadline = Instant::now() + timeout;
    let mut output = Vec::with_capacity(512);

    let mut in_log = false;
    let mut match_end = 0;
    let mut expect_newline = false;

    while Instant::now() < deadline {
        if abort.load(Ordering::Acquire) {
            return Err("Controller operation cancelled.".to_string());
        }
        let mut byte = [0_u8; 1];
        match stream.read(&mut byte) {
            Ok(1) => {
                let b = byte[0];
                deadline = Instant::now() + Duration::from_millis(500);

                if expect_newline {
                    if b == b'\n' {
                        expect_newline = false;
                        continue;
                    } else if b != b'\r' {
                        expect_newline = false;
                        // Fall through
                    } else {
                        continue;
                    }
                }

                if in_log {
                    if b == b'\x1b' {
                        match_end = 1;
                    } else if match_end == 1 && b == b'[' {
                        match_end = 2;
                    } else if match_end == 2 && b == b'0' {
                        match_end = 3;
                    } else if match_end == 3 && b == b'm' {
                        match_end = 0;
                        in_log = false;
                        expect_newline = true;
                    } else {
                        match_end = 0;
                    }
                    continue;
                }

                if b == b'\x1b' {
                    in_log = true;
                    match_end = 1;
                    continue;
                }

                if b == b'\n' || b == b'\r' {
                    if !output.is_empty() {
                        return String::from_utf8(output)
                            .map_err(|_| "Controller sent a non-text response.".to_string());
                    }
                } else {
                    if output.len() >= PM1_MAX_RESPONSE_BYTES {
                        return Err("Controller response is too long.".to_string());
                    }
                    output.push(b);
                }
            }
            Ok(_) => {}
            Err(error)
                if matches!(
                    error.kind(),
                    std::io::ErrorKind::TimedOut | std::io::ErrorKind::WouldBlock
                ) =>
            {
                break;
            }
            Err(error) => return Err(format!("Controller read fault: {error}")),
        }
    }
    Err("Timeout".to_string())
}

fn main() {
    let mut stream = MockStream {
        data:
            b"F AAB\x1b[0;32mI (880822) NimBLE: GATT procedure initiated: notify; \x1b[0m\nCDE==\n"
                .to_vec(),
        pos: 0,
    };
    let abort = AtomicBool::new(false);
    let res = serial_read_line_with_timeout(&mut stream, Duration::from_millis(100), &abort);
    println!("Result: {:?}", res);
}
