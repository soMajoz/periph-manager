use base64::engine::general_purpose::STANDARD;
use base64::Engine;

pub const GAMEPAD_MAPPING_VERSION: u8 = 2;
pub const GAMEPAD_MAPPING_LEGACY_VERSION: u8 = 1;
pub const GAMEPAD_MAPPING_MAX_ENTRIES: usize = 64;
pub const GAMEPAD_MAPPING_MAX_BYTES: usize = 216;
const SNAPSHOT_HEADER_BYTES: usize = 6;
const SNAPSHOT_ENTRY_BYTES: usize = 3;
const LEGACY_TUNING_BYTES: usize = 10;
const INVENTORY_MOUSE_BUTTONS: usize = 8;
const SNAPSHOT_TUNING_BYTES: usize = LEGACY_TUNING_BYTES + INVENTORY_MOUSE_BUTTONS;

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
pub struct TargetId(u8);

impl TargetId {
    pub fn new(value: u8) -> Result<Self, String> {
        if (1..=26).contains(&value) {
            Ok(Self(value))
        } else {
            Err(format!("Invalid gamepad target ID: {value}"))
        }
    }

    pub const fn get(self) -> u8 {
        self.0
    }
}

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
pub struct SourceId(u16);

impl SourceId {
    pub fn new(value: u16) -> Result<Self, String> {
        let valid = (0x0004..=0x00e7).contains(&value)
            || (0x0101..=0x0108).contains(&value)
            || (0x0201..=0x0204).contains(&value)
            || value == 0x0301;
        if valid {
            Ok(Self(value))
        } else {
            Err(format!("Invalid gamepad source ID: {value}"))
        }
    }

    pub const fn get(self) -> u16 {
        self.0
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct GamepadMappingEntry {
    pub target: TargetId,
    pub source: SourceId,
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct GamepadMappingSnapshot {
    pub version: u8,
    pub revision: u32,
    pub entries: Vec<GamepadMappingEntry>,
    pub sensitivity_q8_8: u16,
    pub deadzone: u16,
    pub curve_q8_8: u16,
    pub radial_max: u16,
    pub flags: u8,
    pub inventory_mouse_targets: [u8; INVENTORY_MOUSE_BUTTONS],
}

impl GamepadMappingSnapshot {
    pub fn decode_payload(bytes: &[u8]) -> Result<Self, String> {
        if bytes.len() < SNAPSHOT_HEADER_BYTES + SNAPSHOT_TUNING_BYTES
            || bytes.len() > GAMEPAD_MAPPING_MAX_BYTES
        {
            return Err("Gamepad mapping snapshot has an invalid length.".to_string());
        }
        if bytes[0] != GAMEPAD_MAPPING_VERSION && bytes[0] != GAMEPAD_MAPPING_LEGACY_VERSION {
            return Err(format!("Unsupported gamepad mapping version: {}", bytes[0]));
        }
        let version = bytes[0];
        let count = bytes[5] as usize;
        if count > GAMEPAD_MAPPING_MAX_ENTRIES {
            return Err("Gamepad mapping contains too many entries.".to_string());
        }
        let tuning_bytes = if version == GAMEPAD_MAPPING_LEGACY_VERSION {
            LEGACY_TUNING_BYTES
        } else {
            SNAPSHOT_TUNING_BYTES
        };
        let expected = SNAPSHOT_HEADER_BYTES + count * SNAPSHOT_ENTRY_BYTES + tuning_bytes;
        if bytes.len() != expected {
            return Err("Gamepad mapping entry count does not match its length.".to_string());
        }

        let revision = u32::from_le_bytes(bytes[1..5].try_into().unwrap());
        let mut entries = Vec::with_capacity(count);
        let mut offset = SNAPSHOT_HEADER_BYTES;
        for _ in 0..count {
            entries.push(GamepadMappingEntry {
                target: TargetId::new(bytes[offset])?,
                source: SourceId::new(u16::from_le_bytes([bytes[offset + 1], bytes[offset + 2]]))?,
            });
            offset += SNAPSHOT_ENTRY_BYTES;
        }
        let sensitivity_q8_8 = read_u16(bytes, offset);
        let deadzone = read_u16(bytes, offset + 2);
        let curve_q8_8 = read_u16(bytes, offset + 4);
        let radial_max = read_u16(bytes, offset + 6);
        let flags = bytes[offset + 8];
        let reserved = bytes[offset + 9];
        let mut inventory_mouse_targets = [0u8; INVENTORY_MOUSE_BUTTONS];
        if version == GAMEPAD_MAPPING_LEGACY_VERSION {
            inventory_mouse_targets[0] = 1;
            inventory_mouse_targets[1] = 2;
        } else {
            inventory_mouse_targets.copy_from_slice(
                &bytes[offset + LEGACY_TUNING_BYTES..offset + SNAPSHOT_TUNING_BYTES],
            );
        }
        if !(16..=8192).contains(&sensitivity_q8_8)
            || !(64..=512).contains(&curve_q8_8)
            || radial_max == 0
            || radial_max > i16::MAX as u16
            || deadzone > radial_max
            || flags & !0x03 != 0
            || reserved != 0
            || inventory_mouse_targets.iter().any(|target| *target > 26)
        {
            return Err("Gamepad mapping tuning fields are invalid.".to_string());
        }
        Ok(Self {
            version: GAMEPAD_MAPPING_VERSION,
            revision,
            entries,
            sensitivity_q8_8,
            deadzone,
            curve_q8_8,
            radial_max,
            flags,
            inventory_mouse_targets,
        })
    }

    pub fn decode_envelope(revision: u32, checksum: u32, encoded: &str) -> Result<Self, String> {
        let bytes = STANDARD
            .decode(encoded)
            .map_err(|_| "Controller sent invalid gamepad mapping base64.".to_string())?;
        if crc32fast::hash(&bytes) != checksum {
            return Err("Gamepad mapping checksum mismatch.".to_string());
        }
        let snapshot = Self::decode_payload(&bytes)?;
        if snapshot.revision != revision {
            return Err("Gamepad mapping envelope revision mismatch.".to_string());
        }
        Ok(snapshot)
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
pub enum GamepadMutationOperation {
    Add = 0,
    Remove = 1,
    ClearTarget = 2,
    ResetDefaults = 3,
    SetSensitivity = 4,
    ReplaceTarget = 6,
    SetInventoryMouse = 7,
    ResetInventoryMouse = 8,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct GamepadMutation {
    pub expected_revision: u32,
    pub operation: GamepadMutationOperation,
    pub target: Option<TargetId>,
    pub source: Option<SourceId>,
    pub value: Option<u16>,
}

impl GamepadMutation {
    pub fn add(expected_revision: u32, target: TargetId, source: SourceId) -> Self {
        Self {
            expected_revision,
            operation: GamepadMutationOperation::Add,
            target: Some(target),
            source: Some(source),
            value: None,
        }
    }

    pub fn remove(expected_revision: u32, target: TargetId, source: SourceId) -> Self {
        Self {
            expected_revision,
            operation: GamepadMutationOperation::Remove,
            target: Some(target),
            source: Some(source),
            value: None,
        }
    }

    pub fn replace_target(expected_revision: u32, target: TargetId, source: SourceId) -> Self {
        Self {
            expected_revision,
            operation: GamepadMutationOperation::ReplaceTarget,
            target: Some(target),
            source: Some(source),
            value: None,
        }
    }

    pub fn clear_target(expected_revision: u32, target: TargetId) -> Self {
        Self {
            expected_revision,
            operation: GamepadMutationOperation::ClearTarget,
            target: Some(target),
            source: None,
            value: None,
        }
    }

    pub fn reset_defaults(expected_revision: u32) -> Self {
        Self {
            expected_revision,
            operation: GamepadMutationOperation::ResetDefaults,
            target: None,
            source: None,
            value: None,
        }
    }

    pub fn set_sensitivity(expected_revision: u32, value: u16) -> Self {
        Self {
            expected_revision,
            operation: GamepadMutationOperation::SetSensitivity,
            target: None,
            source: None,
            value: Some(value),
        }
    }

    pub fn set_inventory_mouse(
        expected_revision: u32,
        mouse_button: SourceId,
        target: Option<TargetId>,
    ) -> Self {
        debug_assert!((0x0101..=0x0108).contains(&mouse_button.get()));
        Self {
            expected_revision,
            operation: GamepadMutationOperation::SetInventoryMouse,
            target,
            source: Some(mouse_button),
            value: None,
        }
    }

    pub fn reset_inventory_mouse(expected_revision: u32) -> Self {
        Self {
            expected_revision,
            operation: GamepadMutationOperation::ResetInventoryMouse,
            target: None,
            source: None,
            value: None,
        }
    }

    pub fn command(self) -> String {
        format!(
            "ZK {} {} {} {}",
            self.expected_revision,
            self.operation as u8,
            self.target.map(TargetId::get).unwrap_or(0),
            self.source.map(SourceId::get).or(self.value).unwrap_or(0),
        )
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub enum MappingConfirmation {
    Unavailable,
    Confirmed(u32),
    Pending(u32),
    Rejected {
        revision: Option<u32>,
        error: String,
    },
    RefreshRequired(Option<u32>),
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct GamepadMappingModel {
    confirmed: Option<GamepadMappingSnapshot>,
    confirmation: MappingConfirmation,
    needs_refresh: bool,
}

impl Default for GamepadMappingModel {
    fn default() -> Self {
        Self {
            confirmed: None,
            confirmation: MappingConfirmation::Unavailable,
            needs_refresh: true,
        }
    }
}

impl GamepadMappingModel {
    pub fn confirmed(&self) -> Option<&GamepadMappingSnapshot> {
        self.confirmed.as_ref()
    }

    pub fn confirmation(&self) -> &MappingConfirmation {
        &self.confirmation
    }

    pub fn needs_refresh(&self) -> bool {
        self.needs_refresh
    }

    pub fn accept_snapshot(&mut self, snapshot: GamepadMappingSnapshot) -> bool {
        let revision = snapshot.revision;
        if let Some(confirmed) = &self.confirmed {
            if revision == confirmed.revision {
                if *confirmed != snapshot
                    || matches!(self.confirmation, MappingConfirmation::Pending(_))
                {
                    return false;
                }
                self.confirmation = MappingConfirmation::Confirmed(revision);
                self.needs_refresh = false;
                return true;
            }
        }
        if self
            .confirmed
            .as_ref()
            .is_some_and(|confirmed| !revision_is_newer(revision, confirmed.revision))
        {
            return false;
        }
        let pending = match self.confirmation {
            MappingConfirmation::Pending(expected) => Some(expected),
            _ => None,
        };
        self.confirmed = Some(snapshot);
        self.confirmation = if pending.is_some_and(|expected| expected != revision) {
            MappingConfirmation::Rejected {
                revision: Some(revision),
                error: format!("Gamepad mapping mutation was superseded by revision {revision}."),
            }
        } else {
            MappingConfirmation::Confirmed(revision)
        };
        self.needs_refresh = false;
        true
    }

    pub fn begin_mutation(&mut self, expected_revision: u32) -> Result<u32, String> {
        if matches!(self.confirmation, MappingConfirmation::Pending(_)) {
            return Err("A gamepad mapping mutation is already awaiting confirmation.".to_string());
        }
        if self.needs_refresh {
            return Err("Gamepad mapping must be refreshed before mutation.".to_string());
        }
        let confirmed = self
            .confirmed
            .as_ref()
            .ok_or_else(|| "Gamepad mapping has not been synchronized.".to_string())?;
        if confirmed.revision != expected_revision {
            return Err(format!(
                "Stale gamepad mapping revision: expected {}, confirmed {}.",
                expected_revision, confirmed.revision
            ));
        }
        let next = expected_revision
            .checked_add(1)
            .ok_or_else(|| "Gamepad mapping revision overflow.".to_string())?;
        self.confirmation = MappingConfirmation::Pending(next);
        Ok(next)
    }

    pub fn transient_timeout(&mut self) {
        // The last confirmed snapshot remains visible and an eventual ZL can
        // still complete the pending mutation on the same transport session.
    }

    pub fn reject_pending(&mut self, error: impl Into<String>) {
        self.confirmation = MappingConfirmation::Rejected {
            revision: self.confirmed.as_ref().map(|snapshot| snapshot.revision),
            error: error.into(),
        };
    }

    pub fn mark_event_gap(&mut self) {
        self.needs_refresh = true;
        self.confirmation = MappingConfirmation::RefreshRequired(
            self.confirmed.as_ref().map(|snapshot| snapshot.revision),
        );
    }

    pub fn replace_session(&mut self) {
        self.confirmed = None;
        self.confirmation = MappingConfirmation::Unavailable;
        self.needs_refresh = true;
    }
}

fn revision_is_newer(candidate: u32, current: u32) -> bool {
    let distance = candidate.wrapping_sub(current);
    distance != 0 && distance < 0x8000_0000
}

pub fn decode_mapping_response(line: &str) -> Result<GamepadMappingSnapshot, String> {
    let fields = line.split_whitespace().collect::<Vec<_>>();
    if fields.len() != 5 || fields[0] != "PM1" || fields[1] != "ZJ" {
        return Err(format!("Unexpected gamepad mapping response: {line}"));
    }
    let revision = fields[2]
        .parse::<u32>()
        .map_err(|_| "Invalid gamepad mapping revision.".to_string())?;
    let checksum = fields[3]
        .parse::<u32>()
        .map_err(|_| "Invalid gamepad mapping checksum.".to_string())?;
    GamepadMappingSnapshot::decode_envelope(revision, checksum, fields[4])
}

pub fn decode_mutation_ack(line: &str) -> Result<u32, String> {
    let fields = line.split_whitespace().collect::<Vec<_>>();
    if fields.len() != 3 || fields[0] != "PM1" || fields[1] != "ZK" {
        return Err(format!("Unexpected gamepad mutation response: {line}"));
    }
    fields[2]
        .parse::<u32>()
        .map_err(|_| "Invalid gamepad mutation revision.".to_string())
}

pub fn target_label(target: TargetId) -> &'static str {
    match target.get() {
        1 => "A",
        2 => "B",
        3 => "X",
        4 => "Y",
        5 => "Left bumper",
        6 => "Right bumper",
        7 => "Left trigger",
        8 => "Right trigger",
        9 => "Back",
        10 => "Start",
        11 => "Guide",
        12 => "D-pad up",
        13 => "D-pad down",
        14 => "D-pad left",
        15 => "D-pad right",
        16 => "Left stick click",
        17 => "Right stick click",
        18 => "Left stick up",
        19 => "Left stick down",
        20 => "Left stick left",
        21 => "Left stick right",
        22 => "Right stick up",
        23 => "Right stick down",
        24 => "Right stick left",
        25 => "Right stick right",
        26 => "Right stick · Mouse X/Y",
        _ => unreachable!(),
    }
}

pub fn source_label(source: SourceId) -> String {
    let value = source.get();
    if (0x0004..=0x001d).contains(&value) {
        let letter = char::from_u32(u32::from(b'A') + u32::from(value - 0x0004)).unwrap();
        return format!("Keyboard {letter}");
    }
    if (0x001e..=0x0027).contains(&value) {
        const DIGITS: [&str; 10] = ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0"];
        return format!("Keyboard {}", DIGITS[(value - 0x001e) as usize]);
    }
    if let Some(label) = keyboard_usage_label(value) {
        return format!("Keyboard {label}");
    }
    match value {
        0x0101..=0x0108 => format!("Mouse {}", value - 0x0100),
        0x0201 => "Wheel up".to_string(),
        0x0202 => "Wheel down".to_string(),
        0x0203 => "Wheel left".to_string(),
        0x0204 => "Wheel right".to_string(),
        0x0301 => "Mouse X/Y".to_string(),
        _ => format!("Keyboard usage 0x{value:02X}"),
    }
}

fn keyboard_usage_label(value: u16) -> Option<&'static str> {
    Some(match value {
        0x0028 => "Enter",
        0x0029 => "Escape",
        0x002a => "Backspace",
        0x002b => "Tab",
        0x002c => "Space",
        0x0039 => "Caps Lock",
        0x003a => "F1",
        0x003b => "F2",
        0x003c => "F3",
        0x003d => "F4",
        0x003e => "F5",
        0x003f => "F6",
        0x0040 => "F7",
        0x0041 => "F8",
        0x0042 => "F9",
        0x0043 => "F10",
        0x0044 => "F11",
        0x0045 => "F12",
        0x004f => "Right arrow",
        0x0050 => "Left arrow",
        0x0051 => "Down arrow",
        0x0052 => "Up arrow",
        0x00e0 => "Left Ctrl",
        0x00e1 => "Left Shift",
        0x00e2 => "Left Alt",
        0x00e3 => "Left GUI",
        0x00e4 => "Right Ctrl",
        0x00e5 => "Right Shift",
        0x00e6 => "Right Alt",
        0x00e7 => "Right GUI",
        _ => return None,
    })
}

fn read_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}
