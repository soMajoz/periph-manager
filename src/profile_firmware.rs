use std::collections::BTreeSet;

const HEADER_BYTES: usize = 16;
const PROFILE_HEADER_BYTES: usize = 20;
const MAX_PROFILES: usize = 64;
const MAX_NAME_BYTES: usize = 48;
const MAX_PATTERN_POINTS: usize = 512;
const MAX_SHOTS: u16 = 512;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct VectorPoint {
    pub x: f32,
    pub y: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct FirmwareProfile {
    pub id: String,
    pub label: String,
    pub semi_auto: bool,
    pub capabilities: u16,
    pub pattern_points: usize,
    pub shots: u16,
    pub shot_period_ms: f32,
    pub attack_ms: f32,
    pub points: Vec<VectorPoint>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ProfileFirmware {
    pub raw: Vec<u8>,
    pub version: u16,
    pub profiles: Vec<FirmwareProfile>,
}

impl ProfileFirmware {
    pub fn parse(bytes: &[u8]) -> Result<Self, String> {
        if bytes.len() < HEADER_BYTES {
            return Err("Profile firmware is shorter than its header".to_string());
        }
        if &bytes[0..4] != b"PMFW" {
            return Err("Unsupported profile firmware signature".to_string());
        }

        let version = read_u16(bytes, 4)?;
        if version != 2 {
            return Err(format!("Unsupported profile firmware version {version}"));
        }
        let profile_count = read_u16(bytes, 6)? as usize;
        if !(1..=MAX_PROFILES).contains(&profile_count) {
            return Err(format!("Invalid profile firmware count {profile_count}"));
        }
        let payload_length = read_u32(bytes, 8)? as usize;
        let expected_length = bytes.len() - HEADER_BYTES;
        if payload_length != expected_length {
            return Err(format!(
                "Profile firmware payload length mismatch: expected {expected_length}, received {payload_length}"
            ));
        }
        if payload_length == 0 {
            return Err("Profile firmware payload is empty".to_string());
        }
        let expected_crc = read_u32(bytes, 12)?;
        let payload = &bytes[HEADER_BYTES..];
        let actual_crc = crc32fast::hash(payload);
        if actual_crc != expected_crc {
            return Err(format!(
                "Profile firmware checksum mismatch: expected {expected_crc}, received {actual_crc}"
            ));
        }

        let mut profiles = Vec::with_capacity(profile_count);
        let mut cursor = 0usize;
        let mut ids = BTreeSet::new();
        for _ in 0..profile_count {
            let header_end = cursor
                .checked_add(PROFILE_HEADER_BYTES)
                .ok_or_else(|| "Profile firmware cursor overflow".to_string())?;
            if header_end > payload.len() {
                return Err("Profile firmware ended inside a profile header".to_string());
            }
            let header = &payload[cursor..header_end];
            let id_length = header[0] as usize;
            let label_length = header[1] as usize;
            let semi_auto = header[2] & 1 != 0;
            let pattern_points = u16::from_le_bytes([header[4], header[5]]) as usize;
            let shots = u16::from_le_bytes([header[6], header[7]]);
            let shot_period_ms = f32::from_le_bytes([header[8], header[9], header[10], header[11]]);
            let attack_ms = f32::from_le_bytes([header[12], header[13], header[14], header[15]]);
            let capabilities = u16::from_le_bytes([header[16], header[17]]);

            if !(1..=MAX_NAME_BYTES).contains(&id_length) || label_length > MAX_NAME_BYTES {
                return Err("Invalid profile firmware name length".to_string());
            }
            if !(1..=MAX_PATTERN_POINTS).contains(&pattern_points) || !(1..=MAX_SHOTS).contains(&shots) {
                return Err("Invalid profile firmware pattern limits".to_string());
            }
            if !shot_period_ms.is_finite() || shot_period_ms <= 0.0 || !attack_ms.is_finite() || attack_ms <= 0.0 {
                return Err("Invalid profile firmware timing".to_string());
            }

            cursor = header_end;
            let id_end = cursor
                .checked_add(id_length)
                .ok_or_else(|| "Profile firmware cursor overflow".to_string())?;
            let label_end = id_end
                .checked_add(label_length)
                .ok_or_else(|| "Profile firmware cursor overflow".to_string())?;
            let points_bytes = pattern_points
                .checked_mul(8)
                .ok_or_else(|| "Profile firmware point count overflow".to_string())?;
            let record_end = label_end
                .checked_add(points_bytes)
                .ok_or_else(|| "Profile firmware cursor overflow".to_string())?;
            if record_end > payload.len() {
                return Err("Profile firmware profile record is truncated".to_string());
            }

            let id = ascii_field(&payload[cursor..id_end], "profile ID")?;
            let label = if label_length == 0 {
                id.clone()
            } else {
                ascii_field(&payload[id_end..label_end], "profile label")?
            };
            let identity = id.to_ascii_lowercase();
            if !ids.insert(identity) {
                return Err(format!("Duplicate profile firmware ID: {id}"));
            }

            let mut points = Vec::with_capacity(pattern_points);
            let mut point_cursor = label_end;
            for _ in 0..pattern_points {
                let x = f32::from_le_bytes([
                    payload[point_cursor],
                    payload[point_cursor + 1],
                    payload[point_cursor + 2],
                    payload[point_cursor + 3],
                ]);
                let y = f32::from_le_bytes([
                    payload[point_cursor + 4],
                    payload[point_cursor + 5],
                    payload[point_cursor + 6],
                    payload[point_cursor + 7],
                ]);
                if !x.is_finite() || !y.is_finite() {
                    return Err(format!("Profile firmware contains a non-finite point in {id}"));
                }
                points.push(VectorPoint { x, y });
                point_cursor += 8;
            }
            cursor = record_end;
            profiles.push(FirmwareProfile {
                id,
                label,
                semi_auto,
                capabilities,
                pattern_points,
                shots,
                shot_period_ms,
                attack_ms,
                points,
            });
        }
        if cursor != payload.len() {
            return Err("Profile firmware contains trailing bytes".to_string());
        }

        Ok(Self { raw: bytes.to_vec(), version, profiles })
    }

    pub fn profile(&self, id: &str) -> Option<&FirmwareProfile> {
        self.profiles.iter().find(|profile| profile.id.eq_ignore_ascii_case(id))
    }
}

fn ascii_field(bytes: &[u8], field: &str) -> Result<String, String> {
    if !bytes.is_ascii() {
        return Err(format!("Profile firmware {field} is not ASCII"));
    }
    String::from_utf8(bytes.to_vec()).map_err(|_| format!("Profile firmware {field} is not valid UTF-8"))
}

fn read_u16(bytes: &[u8], offset: usize) -> Result<u16, String> {
    let end = offset.checked_add(2).ok_or_else(|| "Profile firmware header overflow".to_string())?;
    let value = bytes.get(offset..end).ok_or_else(|| "Profile firmware header is truncated".to_string())?;
    Ok(u16::from_le_bytes([value[0], value[1]]))
}

fn read_u32(bytes: &[u8], offset: usize) -> Result<u32, String> {
    let end = offset.checked_add(4).ok_or_else(|| "Profile firmware header overflow".to_string())?;
    let value = bytes.get(offset..end).ok_or_else(|| "Profile firmware header is truncated".to_string())?;
    Ok(u32::from_le_bytes([value[0], value[1], value[2], value[3]]))
}
