//! Controller-owned context values shared by the desktop transport and UI.

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum GameId {
    Rust,
    Apex,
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
