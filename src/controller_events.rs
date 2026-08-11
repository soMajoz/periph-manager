use std::collections::BTreeMap;

use crate::game_context::{GameId, InputMode, ProtocolContext};
use crate::gamepad_mapping::{GamepadMappingSnapshot, SourceId, TargetId};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EventCursor {
    pub boot_id: u32,
    pub sequence: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RuntimeEvent {
    pub cursor: EventCursor,
    pub snapshot: bool,
    pub macro_enabled: bool,
    pub streaming: bool,
    pub active_profile: String,
    pub crouching: bool,
    pub keyboard_crouch: bool,
    pub keyboard_ads: bool,
    pub game: Option<GameId>,
    pub input_mode: Option<InputMode>,
    pub context: Option<ProtocolContext>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ParameterEvent {
    pub cursor: EventCursor,
    pub key: String,
    pub value: String,
    pub context: Option<ProtocolContext>,
    pub field_id: Option<u16>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ApexRuntimeEvent {
    pub cursor: EventCursor,
    pub context: ProtocolContext,
    pub input_mode: Option<InputMode>,
    pub phase: u8,
    pub jitter: bool,
    pub armor_armed: bool,
    pub lmb: bool,
    pub rmb: bool,
    pub shift: bool,
    pub e: bool,
    pub space: bool,
    pub w: bool,
    pub keys_released: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HostEvent {
    pub cursor: EventCursor,
    pub ready: bool,
    pub mouse_active: bool,
    pub address: u8,
    pub interface_number: u8,
    pub button_count: u8,
    pub event_count: u32,
    pub internal_heap_bytes: u32,
    pub largest_internal_block_bytes: u32,
    pub dma_heap_bytes: u32,
    pub external_heap_bytes: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BindCaptureEvent {
    pub cursor: EventCursor,
    pub token: u32,
    pub usage: u8,
    pub route: u8,
    pub label: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GamepadMappingEvent {
    pub cursor: EventCursor,
    pub snapshot: GamepadMappingSnapshot,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GamepadCaptureEvent {
    pub cursor: EventCursor,
    pub token: u32,
    pub source: SourceId,
    pub target: TargetId,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ControllerEvent {
    Runtime(RuntimeEvent),
    ApexRuntime(ApexRuntimeEvent),
    Parameter(ParameterEvent),
    Host(HostEvent),
    BindCapture(BindCaptureEvent),
    GamepadMapping(GamepadMappingEvent),
    GamepadCapture(GamepadCaptureEvent),
    Metadata {
        cursor: EventCursor,
        changed: String,
        game: Option<GameId>,
        input_mode: Option<InputMode>,
        context: Option<ProtocolContext>,
    },
    Raw { cursor: EventCursor, kind: String, fields: BTreeMap<String, String> },
}

impl ControllerEvent {
    pub fn cursor(&self) -> EventCursor {
        match self {
            Self::Runtime(event) => event.cursor,
            Self::ApexRuntime(event) => event.cursor,
            Self::Parameter(event) => event.cursor,
            Self::Host(event) => event.cursor,
            Self::BindCapture(event) => event.cursor,
            Self::GamepadMapping(event) => event.cursor,
            Self::GamepadCapture(event) => event.cursor,
            Self::Metadata { cursor, .. } | Self::Raw { cursor, .. } => *cursor,
        }
    }

    pub fn context(&self) -> Option<ProtocolContext> {
        match self {
            Self::Runtime(event) => event.context.or_else(|| event.game.map(game_to_context)),
            Self::ApexRuntime(event) => Some(event.context),
            Self::Parameter(event) => event.context,
            Self::Metadata { context, game, .. } => context.or_else(|| game.map(game_to_context)),
            Self::Host(_)
            | Self::BindCapture(_)
            | Self::GamepadMapping(_)
            | Self::GamepadCapture(_)
            | Self::Raw { .. } => None,
        }
    }
}

fn game_to_context(game: GameId) -> ProtocolContext {
    match game {
        GameId::Rust => ProtocolContext::Primary,
        GameId::Apex => ProtocolContext::Secondary,
    }
}

pub fn parse_event_line(line: &str) -> Result<ControllerEvent, String> {
    let fields = line.split_whitespace().collect::<Vec<_>>();
    if fields.len() < 5 || fields[0] != "PM1" || fields[1] != "EVENT" {
        return Err(format!("Unexpected controller event: {line}"));
    }
    let boot_id = parse_u32_field(fields[2], "boot")?;
    let sequence = parse_u32_field(fields[3], "seq")?;
    let kind = fields[4]
        .strip_prefix("type=")
        .ok_or_else(|| format!("Controller event has no type: {line}"))?;
    let cursor = EventCursor { boot_id, sequence };
    let values = fields[5..]
        .iter()
        .filter_map(|field| field.split_once('=').map(|(key, value)| (key, value)))
        .collect::<BTreeMap<_, _>>();
    match kind {
        "runtime" => {
            let active_profile = decode_b64(values.get("active_b64").copied().unwrap_or_default())?;
            let context = parse_optional_context(values.get("ctx"))?;
            if context == Some(ProtocolContext::Secondary) && values.contains_key("phase") {
                return Ok(ControllerEvent::ApexRuntime(ApexRuntimeEvent {
                    cursor,
                    context: ProtocolContext::Secondary,
                    input_mode: parse_optional_input_mode(values.get("input"))?,
                    phase: parse_u8_value(values.get("phase"), "phase")?,
                    jitter: parse_bool(values.get("jitter"), "jitter")?,
                    armor_armed: parse_bool(values.get("armor_armed"), "armor_armed")?,
                    lmb: parse_bool(values.get("lmb"), "lmb")?,
                    rmb: parse_bool(values.get("rmb"), "rmb")?,
                    shift: parse_bool(values.get("shift"), "shift")?,
                    e: parse_bool(values.get("e"), "e")?,
                    space: parse_bool(values.get("space"), "space")?,
                    w: parse_bool(values.get("w"), "w")?,
                    keys_released: parse_bool(values.get("keys_released"), "keys_released")?,
                }));
            }
            Ok(ControllerEvent::Runtime(RuntimeEvent {
                cursor,
                snapshot: values.get("mode").copied() == Some("snapshot"),
                macro_enabled: parse_bool(values.get("enabled"), "enabled")?,
                streaming: parse_bool(values.get("streaming"), "streaming")?,
                active_profile,
                crouching: parse_bool(values.get("crouch"), "crouch")?,
                keyboard_crouch: parse_bool(values.get("k_crouch"), "k_crouch")?,
                keyboard_ads: parse_bool(values.get("k_ads"), "k_ads")?,
                game: parse_optional_game(values.get("game"))?,
                input_mode: parse_optional_input_mode(values.get("input"))?,
                context,
            }))
        }
        "param" => {
            let key = decode_b64(values.get("key_b64").copied().unwrap_or_default())?;
            let (context, field_id) = parse_neutral_parameter_key(&key);
            Ok(ControllerEvent::Parameter(ParameterEvent {
                cursor,
                key,
                value: decode_b64(values.get("value_b64").copied().unwrap_or_default())?,
                context,
                field_id,
            }))
        }
        "host" => Ok(ControllerEvent::Host(HostEvent {
            cursor,
            ready: parse_bool(values.get("ready"), "ready")?,
            mouse_active: parse_bool(values.get("active"), "active")?,
            address: parse_u8_value(values.get("addr"), "addr")?,
            interface_number: parse_u8_value(values.get("iface"), "iface")?,
            button_count: parse_u8_value(values.get("buttons"), "buttons")?,
            event_count: values.get("events").ok_or_else(|| "Missing events in controller event".to_string())?
                .parse::<u32>().map_err(|_| "Invalid events in controller event".to_string())?,
            internal_heap_bytes: parse_optional_u32_value(values.get("heap_int"), "heap_int")?,
            largest_internal_block_bytes:
                parse_optional_u32_value(values.get("heap_int_largest"), "heap_int_largest")?,
            dma_heap_bytes: parse_optional_u32_value(values.get("heap_dma"), "heap_dma")?,
            external_heap_bytes: parse_optional_u32_value(values.get("heap_ext"), "heap_ext")?,
        })),
        OP_GAMEPAD_MAPPING_EVENT => Ok(ControllerEvent::GamepadMapping(GamepadMappingEvent {
            cursor,
            snapshot: GamepadMappingSnapshot::decode_envelope(
                parse_u32_value(values.get("a"), "a")?,
                parse_u32_value(values.get("b"), "b")?,
                values.get("d").copied().unwrap_or_default(),
            )?,
        })),
        "ZG" if values.get("d").copied().unwrap_or_default().is_empty() =>
            Ok(ControllerEvent::GamepadCapture(GamepadCaptureEvent {
                cursor,
                token: parse_u32_value(values.get("a"), "a")?,
                source: SourceId::new(parse_u16_value(values.get("b"), "b")?)?,
                target: TargetId::new(parse_u8_value(values.get("c"), "c")?)?,
            })),
        "ZG" => Ok(ControllerEvent::BindCapture(BindCaptureEvent {
            cursor,
            token: parse_u32_value(values.get("a"), "a")?,
            usage: parse_u8_value(values.get("b"), "b")?,
            route: parse_u8_value(values.get("c"), "c")?,
            label: decode_b64(values.get("d").copied().unwrap_or_default())?,
        })),
        "metadata" => Ok(ControllerEvent::Metadata {
            cursor,
            changed: values.get("changed").copied().unwrap_or_default().to_string(),
            game: parse_optional_game(values.get("game"))?,
            input_mode: parse_optional_input_mode(values.get("input"))?,
            context: parse_optional_context(values.get("ctx"))?,
        }),
        other => Ok(ControllerEvent::Raw {
            cursor,
            kind: other.to_string(),
            fields: values.into_iter().map(|(key, value)| (key.to_string(), value.to_string())).collect(),
        }),
    }
}

// Wire opcode table. The identifiers are intentionally opaque; their meaning
// exists only in the controller and client source tables.
pub const OP_EVENT_SUBSCRIBE: &str = "QS";
pub const OP_EVENT_ACK: &str = "QX";
pub const OP_BIND_CAPTURE_START: &str = "ZD";
pub const OP_BIND_CAPTURE_CANCEL: &str = "ZF";
pub const OP_GAMEPAD_MAPPING_QUERY: &str = "ZJ";
pub const OP_GAMEPAD_MAPPING_MUTATE: &str = "ZK";
pub const OP_GAMEPAD_MAPPING_EVENT: &str = "ZL";

pub fn subscribe_command(_cursor: Option<EventCursor>) -> String {
    OP_EVENT_SUBSCRIBE.to_string()
}

pub fn event_ack_command(cursor: EventCursor) -> String {
    format!("{OP_EVENT_ACK} {} {}", cursor.boot_id, cursor.sequence)
}

pub fn bind_capture_start_command(token: u32) -> String {
    format!("{OP_BIND_CAPTURE_START} {token}")
}

pub fn gamepad_capture_start_command(token: u32, target: TargetId) -> String {
    format!("{OP_BIND_CAPTURE_START} {token} {}", target.get())
}

pub fn bind_capture_cancel_command() -> String {
    OP_BIND_CAPTURE_CANCEL.to_string()
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct EventSequenceTracker {
    last: Option<EventCursor>,
}

impl EventSequenceTracker {
    pub fn seed(&mut self, cursor: EventCursor) {
        // A READY response establishes a new synchronization boundary.  On
        // resubscribe after a gap, retaining the old cursor would classify
        // the next snapshot as another gap and immediately trigger a second
        // subscribe loop.
        self.last = Some(cursor);
    }

    pub fn observe(&mut self, cursor: EventCursor) -> SequenceObservation {
        let observation = match self.last {
            None => SequenceObservation::First,
            Some(previous) if previous.boot_id != cursor.boot_id => SequenceObservation::BootChanged,
            Some(previous) if cursor.sequence == previous.sequence => SequenceObservation::Duplicate,
            Some(previous) if cursor.sequence == previous.sequence.wrapping_add(1) => SequenceObservation::Contiguous,
            Some(_) => SequenceObservation::Gap,
        };
        if !matches!(observation, SequenceObservation::Duplicate) {
            self.last = Some(cursor);
        }
        observation
    }

}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SequenceObservation { First, Contiguous, Duplicate, BootChanged, Gap }

fn parse_u32_field(field: &str, key: &str) -> Result<u32, String> {
    field
        .strip_prefix(&format!("{key}="))
        .ok_or_else(|| format!("Missing {key} in controller event"))?
        .parse::<u32>()
        .map_err(|_| format!("Invalid {key} in controller event"))
}

fn parse_bool(value: Option<&&str>, key: &str) -> Result<bool, String> {
    match value.copied() {
        Some("0") => Ok(false),
        Some("1") => Ok(true),
        _ => Err(format!("Invalid {key} in controller event")),
    }
}

fn parse_optional_game(value: Option<&&str>) -> Result<Option<GameId>, String> {
    let Some(value) = value.copied() else { return Ok(None); };
    GameId::parse(value)
        .map(Some)
        .ok_or_else(|| format!("Invalid game in controller event: {value}"))
}

fn parse_optional_input_mode(value: Option<&&str>) -> Result<Option<InputMode>, String> {
    let Some(value) = value.copied() else { return Ok(None); };
    InputMode::parse(value)
        .map(Some)
        .ok_or_else(|| format!("Invalid input mode in controller event: {value}"))
}

fn parse_optional_context(value: Option<&&str>) -> Result<Option<ProtocolContext>, String> {
    let Some(value) = value.copied() else { return Ok(None); };
    ProtocolContext::parse_wire_id(value)
        .map(Some)
        .ok_or_else(|| format!("Invalid context in controller event: {value}"))
}

fn parse_neutral_parameter_key(key: &str) -> (Option<ProtocolContext>, Option<u16>) {
    let Some((ctx, field)) = key.strip_prefix('c').and_then(|key| key.split_once(".f")) else {
        return (None, None);
    };
    let context = ProtocolContext::parse_wire_id(ctx);
    let field_id = field.parse::<u16>().ok();
    if context.is_some() && field_id.is_some() {
        (context, field_id)
    } else {
        (None, None)
    }
}

fn parse_u8_value(value: Option<&&str>, key: &str) -> Result<u8, String> {
    value.ok_or_else(|| format!("Missing {key} in controller event"))?
        .parse::<u8>().map_err(|_| format!("Invalid {key} in controller event"))
}

fn parse_u32_value(value: Option<&&str>, key: &str) -> Result<u32, String> {
    value.ok_or_else(|| format!("Missing {key} in controller event"))?
        .parse::<u32>().map_err(|_| format!("Invalid {key} in controller event"))
}

fn parse_u16_value(value: Option<&&str>, key: &str) -> Result<u16, String> {
    value.ok_or_else(|| format!("Missing {key} in controller event"))?
        .parse::<u16>().map_err(|_| format!("Invalid {key} in controller event"))
}

fn parse_optional_u32_value(value: Option<&&str>, key: &str) -> Result<u32, String> {
    match value {
        Some(value) => value
            .parse::<u32>()
            .map_err(|_| format!("Invalid {key} in controller event")),
        None => Ok(0),
    }
}

fn decode_b64(value: &str) -> Result<String, String> {
    use base64::engine::general_purpose::STANDARD;
    use base64::Engine;
    let bytes = STANDARD.decode(value).map_err(|_| "Invalid base64 controller event field".to_string())?;
    String::from_utf8(bytes).map_err(|_| "Controller event field is not UTF-8".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_runtime_event_with_profile_spaces_and_snapshot_mode() {
        let event = parse_event_line("PM1 EVENT boot=12 seq=49 type=runtime mode=snapshot enabled=1 streaming=0 active_b64=Q3VzdG9tIFNNRw== crouch=0 k_crouch=1 k_ads=0").unwrap();
        assert_eq!(event, ControllerEvent::Runtime(RuntimeEvent {
            cursor: EventCursor { boot_id: 12, sequence: 49 },
            snapshot: true,
            macro_enabled: true,
            streaming: false,
            active_profile: "Custom SMG".to_string(),
            crouching: false,
            keyboard_crouch: true,
            keyboard_ads: false,
            game: None,
            input_mode: None,
            context: None,
        }));
    }

    #[test]
    fn parses_apex_runtime_input_mode_when_present() {
        let event = parse_event_line(
            "PM1 EVENT boot=12 seq=50 type=runtime mode=change ctx=1 input=joystick enabled=1 streaming=0 active_b64= crouch=0 k_crouch=0 k_ads=0 phase=0 jitter=0 armor_armed=0 lmb=0 rmb=0 shift=0 e=0 space=0 w=0 keys_released=1",
        ).unwrap();
        match event {
            ControllerEvent::ApexRuntime(runtime) => {
                assert_eq!(runtime.input_mode, Some(InputMode::Joystick));
            }
            other => panic!("unexpected event: {other:?}"),
        }
    }

    #[test]
    fn parses_runtime_change_event_emitted_during_profile_transfer() {
        let event = parse_event_line(
            "PM1 EVENT boot=51596 seq=47 type=runtime mode=change enabled=1 streaming=0 active_b64=QUs0Nw== crouch=0 k_crouch=0 k_ads=0",
        ).expect("runtime event must not be mistaken for PMFW data");
        assert_eq!(event.cursor(), EventCursor { boot_id: 51596, sequence: 47 });
        match event {
            ControllerEvent::Runtime(runtime) => {
                assert_eq!(runtime.active_profile, "AK47");
                assert!(runtime.macro_enabled);
            }
            other => panic!("unexpected event: {other:?}"),
        }
    }

    #[test]
    fn parses_parameter_event_without_trusting_local_values() {
        let event = parse_event_line("PM1 EVENT boot=2 seq=7 type=param key_b64=Y3JvdWNoX2JpbmQ= value_b64=TGVmdCBDdHJs").unwrap();
        assert_eq!(event, ControllerEvent::Parameter(ParameterEvent {
            cursor: EventCursor { boot_id: 2, sequence: 7 },
            key: "crouch_bind".to_string(),
            value: "Left Ctrl".to_string(),
            context: None,
            field_id: None,
        }));
    }

    #[test]
    fn sequence_tracker_requests_resync_after_gap_or_boot_change() {
        let mut tracker = EventSequenceTracker::default();
        assert_eq!(tracker.observe(EventCursor { boot_id: 1, sequence: 1 }), SequenceObservation::First);
        assert_eq!(tracker.observe(EventCursor { boot_id: 1, sequence: 2 }), SequenceObservation::Contiguous);
        assert_eq!(tracker.observe(EventCursor { boot_id: 1, sequence: 4 }), SequenceObservation::Gap);
        assert_eq!(tracker.observe(EventCursor { boot_id: 2, sequence: 1 }), SequenceObservation::BootChanged);
    }

    #[test]
    fn resubscribe_seed_replaces_the_cursor_after_a_gap() {
        let mut tracker = EventSequenceTracker::default();
        assert_eq!(tracker.observe(EventCursor { boot_id: 7, sequence: 40 }), SequenceObservation::First);
        tracker.seed(EventCursor { boot_id: 7, sequence: 90 });
        assert_eq!(tracker.observe(EventCursor { boot_id: 7, sequence: 91 }), SequenceObservation::Contiguous);
    }

    #[test]
    fn parses_host_event_without_polling() {
        let event = parse_event_line("PM1 EVENT boot=3 seq=8 type=host ready=1 active=1 addr=2 iface=1 buttons=8 events=41").unwrap();
        assert_eq!(event, ControllerEvent::Host(HostEvent {
            cursor: EventCursor { boot_id: 3, sequence: 8 },
            ready: true,
            mouse_active: true,
            address: 2,
            interface_number: 1,
            button_count: 8,
            event_count: 41,
            internal_heap_bytes: 0,
            largest_internal_block_bytes: 0,
            dma_heap_bytes: 0,
            external_heap_bytes: 0,
        }));
    }

    #[test]
    fn parses_host_event_with_appended_keyboard_fields_without_changing_legacy_values() {
        let event = parse_event_line(
            "PM1 EVENT boot=3 seq=9 type=host ready=1 active=1 addr=2 iface=1 buttons=8 events=42 kbd_active=1 kbd_addr=3 kbd_iface=0 kbd_reports=17",
        )
        .unwrap();
        assert_eq!(event, ControllerEvent::Host(HostEvent {
            cursor: EventCursor { boot_id: 3, sequence: 9 },
            ready: true,
            mouse_active: true,
            address: 2,
            interface_number: 1,
            button_count: 8,
            event_count: 42,
            internal_heap_bytes: 0,
            largest_internal_block_bytes: 0,
            dma_heap_bytes: 0,
            external_heap_bytes: 0,
        }));
    }

    #[test]
    fn formats_subscription_and_ack_commands() {
        let cursor = EventCursor { boot_id: 9, sequence: 22 };
        assert_eq!(subscribe_command(None), "QS");
        assert_eq!(subscribe_command(Some(cursor)), "QS");
        assert_eq!(event_ack_command(cursor), "QX 9 22");
        assert_eq!(bind_capture_start_command(41), "ZD 41");
        assert_eq!(
            gamepad_capture_start_command(41, TargetId::new(6).unwrap()),
            "ZD 41 6",
        );
        assert_eq!(bind_capture_cancel_command(), "ZF");
    }

    #[test]
    fn parses_opaque_physical_bind_capture_event() {
        let event = parse_event_line(
            "PM1 EVENT boot=9 seq=23 type=ZG a=41 b=57 c=0 d=Q2FwcyBMb2Nr",
        ).unwrap();
        assert_eq!(event, ControllerEvent::BindCapture(BindCaptureEvent {
            cursor: EventCursor { boot_id: 9, sequence: 23 },
            token: 41,
            usage: 57,
            route: 0,
            label: "Caps Lock".to_string(),
        }));
    }
}
