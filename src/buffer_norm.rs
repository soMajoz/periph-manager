// src/buffer_norm.rs
#[derive(Debug, PartialEq, Eq)]
pub enum NormError {
    InvalidLength(usize),
    InvalidLeader(u8),
}

pub fn normalize_hid_read(buffer: &[u8], len: usize) -> Result<&[u8], NormError> {
    match len {
        8 | 20 | 64 => {
            if buffer.len() < len {
                return Err(NormError::InvalidLength(len));
            }
            Ok(&buffer[0..len])
        },
        9 | 21 | 65 => {
            if buffer.len() < len {
                return Err(NormError::InvalidLength(len));
            }
            if buffer[0] == 0x00 {
                Ok(&buffer[1..len])
            } else {
                Err(NormError::InvalidLeader(buffer[0]))
            }
        },
        _ => Err(NormError::InvalidLength(len)),
    }
}

/// Enforces No-Touch safety filtering for the Logitech G502 HERO bridge.
/// Genuine Logitech G502 HERO mice typically have serial numbers ending in
/// numerical sequences (like "3332") and never match our "4B" suffix.
/// By checking that the serial is exactly 12 characters, starts with "157832",
/// and ends with "4B", we strictly isolate our RP2040 bridge firmware and
/// never touch or send commands to genuine physical Logitech G502 hardware.
pub fn is_target_rp2040_bridge(serial: Option<&str>) -> bool {
    match serial {
        Some(s) if s.len() == 12 => {
            s.starts_with("157832") && s.ends_with("4B")
        },
        _ => false,
    }
}

pub use is_target_rp2040_bridge as is_bridge_serial;
