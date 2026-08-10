use std::collections::VecDeque;
use std::sync::Arc;
use std::time::Instant;

use parking_lot::Mutex;

pub const MAX_ENTRIES: usize = 4096;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConsoleSource {
    Ui,
    Sync,
    Profile,
    Hid,
    Serial,
}

impl ConsoleSource {
    pub const fn label(self) -> &'static str {
        match self {
            Self::Ui => "UI",
            Self::Sync => "SYNC",
            Self::Profile => "PROFILE",
            Self::Hid => "HID",
            Self::Serial => "SERIAL",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConsoleKind {
    Tx,
    Rx,
    Info,
    Warn,
    Error,
}

impl ConsoleKind {
    pub const fn label(self) -> &'static str {
        match self {
            Self::Tx => "TX",
            Self::Rx => "RX",
            Self::Info => "INFO",
            Self::Warn => "WARN",
            Self::Error => "ERROR",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConsoleFilter {
    All,
    Tx,
    Rx,
    Info,
    Warn,
    Errors,
}

impl ConsoleFilter {
    pub const fn label(self) -> &'static str {
        match self {
            Self::All => "ALL",
            Self::Tx => "TX",
            Self::Rx => "RX",
            Self::Info => "INFO",
            Self::Warn => "WARN",
            Self::Errors => "ERRORS",
        }
    }

    const fn matches(self, kind: ConsoleKind) -> bool {
        match self {
            Self::All => true,
            Self::Tx => matches!(kind, ConsoleKind::Tx),
            Self::Rx => matches!(kind, ConsoleKind::Rx),
            Self::Info => matches!(kind, ConsoleKind::Info),
            Self::Warn => matches!(kind, ConsoleKind::Warn),
            Self::Errors => matches!(kind, ConsoleKind::Error),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ConsoleEntry {
    pub sequence: u64,
    pub elapsed_ms: u64,
    pub source: ConsoleSource,
    pub kind: ConsoleKind,
    pub text: String,
}

struct ConsoleState {
    started: Instant,
    next_sequence: u64,
    entries: VecDeque<ConsoleEntry>,
}

/// Session-only diagnostic journal. It deliberately has no persistence API.
#[derive(Clone)]
pub struct ConsoleLog {
    state: Arc<Mutex<ConsoleState>>,
    repaint_context: Arc<Mutex<Option<eframe::egui::Context>>>,
    last_repaint: Arc<Mutex<Instant>>,
}

impl ConsoleLog {
    pub fn new() -> Self {
        Self {
            state: Arc::new(Mutex::new(ConsoleState {
                started: Instant::now(),
                next_sequence: 1,
                entries: VecDeque::from([ConsoleEntry {
                    sequence: 0,
                    elapsed_ms: 0,
                    source: ConsoleSource::Ui,
                    kind: ConsoleKind::Info,
                    text: "console session started".to_string(),
                }]),
            })),
            repaint_context: Arc::new(Mutex::new(None)),
            last_repaint: Arc::new(Mutex::new(Instant::now() - std::time::Duration::from_secs(1))),
        }
    }

    /// Register the UI context used to wake an otherwise idle event-driven
    /// repaint loop. The context is held only in memory for this process.
    pub fn set_repaint_context(&self, context: eframe::egui::Context) {
        *self.repaint_context.lock() = Some(context);
    }

    /// Wake the event-driven UI without creating a diagnostic entry.  The
    /// controller reader uses this when a state frame arrives so live
    /// pause/profile/binding edges are not held until the one-second idle
    /// safety repaint.
    pub fn request_repaint(&self) {
        if let Some(context) = self.repaint_context.lock().clone() {
            context.request_repaint();
        }
    }

    pub fn push(&self, source: ConsoleSource, kind: ConsoleKind, text: impl Into<String>) -> u64 {
        let mut state = self.state.lock();
        let sequence = state.next_sequence;
        state.next_sequence = state.next_sequence.saturating_add(1);
        let entry = ConsoleEntry {
            sequence,
            elapsed_ms: state.started.elapsed().as_millis() as u64,
            source,
            kind,
            text: text.into(),
        };
        state.entries.push_back(entry);
        while state.entries.len() > MAX_ENTRIES {
            state.entries.pop_front();
        }
        drop(state);
        let should_repaint = {
            let mut last = self.last_repaint.lock();
            if last.elapsed() >= std::time::Duration::from_millis(100) {
                *last = Instant::now();
                true
            } else {
                false
            }
        };
        if should_repaint {
            if let Some(context) = self.repaint_context.lock().clone() {
                context.request_repaint();
            }
        }
        sequence
    }

    pub fn snapshot(&self, filter: ConsoleFilter) -> Vec<ConsoleEntry> {
        let state = self.state.lock();
        state
            .entries
            .iter()
            .filter(|entry| filter.matches(entry.kind))
            .cloned()
            .collect()
    }

    pub fn clear(&self) {
        self.state.lock().entries.clear();
        if let Some(context) = self.repaint_context.lock().clone() {
            context.request_repaint();
        }
    }

    pub fn len(&self) -> usize {
        self.state.lock().entries.len()
    }
}

impl Default for ConsoleLog {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::{ConsoleFilter, ConsoleKind, ConsoleLog, ConsoleSource, MAX_ENTRIES};

    #[test]
    fn journal_starts_empty_and_assigns_monotonic_sequences() {
        let log = ConsoleLog::new();
        assert_eq!(log.len(), 1);

        let first = log.push(ConsoleSource::Ui, ConsoleKind::Info, "opened");
        let second = log.push(ConsoleSource::Profile, ConsoleKind::Info, "selected M249");

        let entries = log.snapshot(ConsoleFilter::All);
        assert_eq!(entries.len(), 3);
        assert_eq!(entries[1].sequence, first);
        assert_eq!(entries[2].sequence, second);
        assert!(entries[2].elapsed_ms >= entries[1].elapsed_ms);
    }

    #[test]
    fn cloned_handles_observe_the_same_session_history() {
        let log = ConsoleLog::new();
        let shared = log.clone();
        shared.push(ConsoleSource::Ui, ConsoleKind::Info, "shared event");
        assert!(log.snapshot(ConsoleFilter::All).iter().any(|entry| entry.text == "shared event"));
    }

    #[test]
    fn journal_evicts_oldest_entry_at_the_memory_bound() {
        let log = ConsoleLog::new();
        for index in 0..(MAX_ENTRIES + 3) {
            log.push(
                ConsoleSource::Sync,
                ConsoleKind::Info,
                format!("event-{index}"),
            );
        }

        let entries = log.snapshot(ConsoleFilter::All);
        assert_eq!(entries.len(), MAX_ENTRIES);
        assert_eq!(entries.first().unwrap().text, "event-3");
        assert_eq!(
            entries.last().unwrap().text,
            format!("event-{}", MAX_ENTRIES + 2)
        );
    }

    #[test]
    fn journal_filters_by_direction_and_severity_without_mutating_history() {
        let log = ConsoleLog::new();
        log.push(ConsoleSource::Hid, ConsoleKind::Tx, "S active_weapon M249");
        log.push(
            ConsoleSource::Hid,
            ConsoleKind::Rx,
            "PM1 PARAM_OK active_weapon",
        );
        log.push(
            ConsoleSource::Sync,
            ConsoleKind::Error,
            "controller timeout",
        );

        assert_eq!(log.snapshot(ConsoleFilter::Tx).len(), 1);
        assert_eq!(log.snapshot(ConsoleFilter::Rx).len(), 1);
        assert_eq!(log.snapshot(ConsoleFilter::Errors).len(), 1);
        assert_eq!(log.snapshot(ConsoleFilter::All).len(), 4);
    }

    #[test]
    fn clear_removes_only_the_in_memory_entries() {
        let log = ConsoleLog::new();
        log.push(
            ConsoleSource::Serial,
            ConsoleKind::Rx,
            "PM1 RUNTIME active=M249",
        );
        log.clear();
        assert_eq!(log.len(), 0);
        assert!(log.snapshot(ConsoleFilter::All).is_empty());
    }
}
