use periph_manager::profile_firmware::{FirmwareProfile, ProfileFirmware, VectorPoint};

fn push_profile(
    payload: &mut Vec<u8>,
    id: &str,
    label: &str,
    semi_auto: bool,
    capabilities: u16,
    shots: u16,
    shot_period_ms: f32,
    attack_ms: f32,
    points: &[(f32, f32)],
) {
    assert!(id.len() <= u8::MAX as usize);
    assert!(label.len() <= u8::MAX as usize);
    let mut header = [0_u8; 20];
    header[0] = id.len() as u8;
    header[1] = label.len() as u8;
    header[2] = u8::from(semi_auto);
    header[4..6].copy_from_slice(&(points.len() as u16).to_le_bytes());
    header[6..8].copy_from_slice(&shots.to_le_bytes());
    header[8..12].copy_from_slice(&shot_period_ms.to_le_bytes());
    header[12..16].copy_from_slice(&attack_ms.to_le_bytes());
    header[16..18].copy_from_slice(&capabilities.to_le_bytes());
    payload.extend_from_slice(&header);
    payload.extend_from_slice(id.as_bytes());
    payload.extend_from_slice(label.as_bytes());
    for &(x, y) in points {
        payload.extend_from_slice(&x.to_le_bytes());
        payload.extend_from_slice(&y.to_le_bytes());
    }
}

fn package(profile_count: u16, payload: &[u8], crc_override: Option<u32>) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(16 + payload.len());
    bytes.extend_from_slice(b"PMFW");
    bytes.extend_from_slice(&2_u16.to_le_bytes());
    bytes.extend_from_slice(&profile_count.to_le_bytes());
    bytes.extend_from_slice(&(payload.len() as u32).to_le_bytes());
    bytes.extend_from_slice(&crc_override.unwrap_or_else(|| crc32fast::hash(payload)).to_le_bytes());
    bytes.extend_from_slice(payload);
    bytes
}

fn minimal_pmfw() -> Vec<u8> {
    let mut payload = Vec::new();
    push_profile(&mut payload, "AK47", "AK-47", false, 0x0FFF, 30, 133.0, 8.0, &[(-1.5, 12.0), (2.0, 13.5)]);
    push_profile(&mut payload, "CUSTOM", "Custom", true, 0x0003, 2, 100.0, 20.0, &[(0.0, 1.0)]);
    package(2, &payload, None)
}

fn invalid_crc_pmfw() -> Vec<u8> {
    let mut payload = Vec::new();
    push_profile(&mut payload, "AK47", "AK-47", false, 1, 30, 133.0, 8.0, &[(0.0, 1.0)]);
    package(1, &payload, Some(0xDEAD_BEEF))
}

#[test]
fn parses_header_profiles_capabilities_timing_and_points() {
    let firmware = ProfileFirmware::parse(&minimal_pmfw()).expect("valid package");

    assert_eq!(firmware.version, 2);
    assert_eq!(firmware.profiles.len(), 2);
    assert_eq!(firmware.profiles[0].id, "AK47");
    assert_eq!(firmware.profiles[0].label, "AK-47");
    assert!(!firmware.profiles[0].semi_auto);
    assert_eq!(firmware.profiles[0].capabilities, 0x0FFF);
    assert_eq!(firmware.profiles[0].shots, 30);
    assert_eq!(firmware.profiles[0].shot_period_ms, 133.0);
    assert_eq!(firmware.profiles[0].attack_ms, 8.0);
    assert_eq!(firmware.profiles[0].points, vec![VectorPoint { x: -1.5, y: 12.0 }, VectorPoint { x: 2.0, y: 13.5 }]);
    assert_eq!(firmware.profile("custom").unwrap().label, "Custom");
}

#[test]
fn rejects_crc_and_structural_errors() {
    assert!(ProfileFirmware::parse(&invalid_crc_pmfw()).is_err());

    let mut bad_magic = minimal_pmfw();
    bad_magic[0] = b'X';
    assert!(ProfileFirmware::parse(&bad_magic).is_err());

    let mut bad_length = minimal_pmfw();
    bad_length[8..12].copy_from_slice(&0_u32.to_le_bytes());
    assert!(ProfileFirmware::parse(&bad_length).is_err());

    let mut trailing = minimal_pmfw();
    trailing.push(0);
    assert!(ProfileFirmware::parse(&trailing).is_err());
}

#[test]
fn rejects_duplicate_ids_and_unsafe_profile_limits() {
    let mut payload = Vec::new();
    push_profile(&mut payload, "AK47", "one", false, 0, 1, 1.0, 1.0, &[(0.0, 1.0)]);
    push_profile(&mut payload, "AK47", "two", false, 0, 1, 1.0, 1.0, &[(0.0, 1.0)]);
    assert!(ProfileFirmware::parse(&package(2, &payload, None)).is_err());

    let mut invalid_timing = Vec::new();
    push_profile(&mut invalid_timing, "BAD", "bad", false, 0, 1, 0.0, 1.0, &[(0.0, 1.0)]);
    assert!(ProfileFirmware::parse(&package(1, &invalid_timing, None)).is_err());
}

#[allow(dead_code)]
fn _type_anchor(_: FirmwareProfile) {}
