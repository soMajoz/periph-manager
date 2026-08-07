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

/// Identifies the bridge by the marker emitted by its serial generator.
///
/// The middle of the serial is derived from each RP2040's unique board ID and
/// must never be treated as a whitelist.  The descriptor remains compatible
/// with the G502; only the final `4B` marker distinguishes the bridge.
pub fn is_target_rp2040_bridge(serial: Option<&str>) -> bool {
    match serial {
        // The generated descriptor serial is always 12 characters.  The
        // unique middle digits and fixed generation prefix are not lookup
        // keys; only the final marker identifies the bridge.
        Some(s) if s.len() == 12 => s.ends_with("4B"),
        _ => false,
    }
}

/// Compatibility alias used by the No-Touch tests and older callers.
pub use is_target_rp2040_bridge as is_bridge_serial;
