#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SelectionTicket<T> {
    pub generation: u64,
    pub target: T,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Completion<T> {
    Publish,
    Start(SelectionTicket<T>),
    Ignore,
}

pub struct SelectionCoordinator<T> {
    next_generation: u64,
    in_flight: Option<SelectionTicket<T>>,
    latest: Option<T>,
}

impl<T: Copy + Eq> SelectionCoordinator<T> {
    pub fn new() -> Self {
        Self {
            next_generation: 1,
            in_flight: None,
            latest: None,
        }
    }

    pub fn request(&mut self, target: T) -> Option<SelectionTicket<T>> {
        if self.in_flight.is_some() {
            self.latest = Some(target);
            return None;
        }
        Some(self.start(target))
    }

    pub fn complete(&mut self, ticket: SelectionTicket<T>) -> Completion<T> {
        if self.in_flight != Some(ticket) {
            return Completion::Ignore;
        }
        self.in_flight = None;
        if let Some(latest) = self.latest.take() {
            if latest != ticket.target {
                return Completion::Start(self.start(latest));
            }
        }
        Completion::Publish
    }

    pub fn cancel(&mut self) {
        self.in_flight = None;
        self.latest = None;
    }

    pub fn in_flight_target(&self) -> Option<T> {
        self.in_flight.map(|ticket| ticket.target)
    }

    pub fn latest_target(&self) -> Option<T> {
        self.latest
    }

    fn start(&mut self, target: T) -> SelectionTicket<T> {
        let generation = self.next_generation;
        self.next_generation = self.next_generation.wrapping_add(1).max(1);
        let ticket = SelectionTicket { generation, target };
        self.in_flight = Some(ticket);
        ticket
    }
}

impl<T: Copy + Eq> Default for SelectionCoordinator<T> {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::{Completion, SelectionCoordinator, SelectionTicket};

    #[test]
    fn idle_request_starts_immediately() {
        let mut state = SelectionCoordinator::new();

        let ticket = state.request("APEX").expect("first request must start");

        assert_eq!(
            ticket,
            SelectionTicket {
                generation: 1,
                target: "APEX",
            }
        );
    }

    #[test]
    fn busy_requests_keep_only_latest_intent() {
        let mut state = SelectionCoordinator::new();
        let first = state.request("APEX").unwrap();

        assert_eq!(state.request("RUST"), None);
        assert_eq!(state.request("APEX"), None);
        assert_eq!(state.request("RUST"), None);

        assert_eq!(
            state.complete(first),
            Completion::Start(SelectionTicket {
                generation: 2,
                target: "RUST",
            })
        );
    }

    #[test]
    fn cancelled_worker_completion_cannot_publish() {
        let mut state = SelectionCoordinator::new();
        let ticket = state.request("APEX").unwrap();

        state.cancel();

        assert_eq!(state.complete(ticket), Completion::Ignore);
    }

    #[test]
    fn repeated_in_flight_target_publishes_once() {
        let mut state = SelectionCoordinator::new();
        let ticket = state.request("APEX").unwrap();
        assert_eq!(state.request("APEX"), None);

        assert_eq!(state.complete(ticket), Completion::Publish);
        assert_eq!(state.in_flight_target(), None);
        assert_eq!(state.latest_target(), None);
    }
}
