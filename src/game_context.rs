//! Controller-owned context values shared by the desktop transport and UI.

use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub enum GameId {
    Rust,
    Apex,
}

/// Numeric context identifiers used on the neutral PM1 wire protocol.
///
/// The UI keeps the friendly `GameId` names, while transport frames use only
/// these stable IDs so protocol logs do not carry game-specific labels.
#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub enum ProtocolContext {
    Primary,
    Secondary,
}

impl ProtocolContext {
    pub const fn wire_id(self) -> u8 {
        match self {
            Self::Primary => 0,
            Self::Secondary => 1,
        }
    }

    pub fn parse_wire_id(value: &str) -> Option<Self> {
        match value.trim() {
            "0" => Some(Self::Primary),
            "1" => Some(Self::Secondary),
            _ => None,
        }
    }
}

impl GameId {
    pub const fn as_wire(self) -> &'static str {
        match self {
            Self::Rust => "RUST",
            Self::Apex => "APEX",
        }
    }

    pub fn parse(value: &str) -> Option<Self> {
        if value.eq_ignore_ascii_case("RUST") {
            Some(Self::Rust)
        } else if value.eq_ignore_ascii_case("APEX") {
            Some(Self::Apex)
        } else {
            None
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum InputMode {
    Mouse,
    Joystick,
}

impl InputMode {
    pub const fn as_wire(self) -> &'static str {
        match self {
            Self::Mouse => "MOUSE",
            Self::Joystick => "JOYSTICK",
        }
    }

    pub fn parse(value: &str) -> Option<Self> {
        if value.eq_ignore_ascii_case("MOUSE") {
            Some(Self::Mouse)
        } else if value.eq_ignore_ascii_case("JOYSTICK") {
            Some(Self::Joystick)
        } else {
            None
        }
    }
}

pub const fn supported_games() -> &'static [GameId] {
    &[GameId::Rust, GameId::Apex]
}

pub const fn navigation_labels() -> &'static [&'static str] {
    &["RUST", "METHOD PACKS", "PRESETS", "PROFILE FIRMWARE", "CONSOLE", "SETTINGS"]
}
