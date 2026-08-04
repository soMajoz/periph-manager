// src/buffer_norm.rs
#[derive(Debug, PartialEq, Eq)]
pub enum NormError {
    InvalidLength(usize),
    InvalidLeader(u8),
}

pub fn normalize_hid_read(buffer: &[u8], len: usize) -> Result<&[u8], NormError> {
    match len {
        64 => Ok(&buffer[0..64]),
        65 => {
            if buffer[0] == 0x00 {
                Ok(&buffer[1..65])
            } else {
                Err(NormError::InvalidLeader(buffer[0]))
            }
        },
        _ => Err(NormError::InvalidLength(len)),
    }
}

pub fn is_target_rp2040_bridge(serial: Option<&str>) -> bool {
    match serial {
        Some(s) if s.len() == 32 => {
            s.starts_with("1302200CAA3E") && s.ends_with("1A4B")
        },
        _ => false,
    }
}

pub use is_target_rp2040_bridge as is_bridge_serial;

