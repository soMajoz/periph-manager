use periph_manager::device_sync::DeviceSyncController;
use periph_manager::game_context::ProtocolContext;

#[test]
fn profile_clicks_do_not_schedule_full_archives() {
    let mut sync = DeviceSyncController::new();
    sync.queue_hot_parameter(ProtocolContext::Primary, 7, "THOMPSON");
    sync.queue_hot_parameter(ProtocolContext::Primary, 7, "AK47");
    assert_eq!(sync.pending_hot_parameter_count(), 1);
    assert!(!sync.archive_needs_upload());
}

#[test]
fn newer_revision_supersedes_an_inflight_archive() {
    let mut sync = DeviceSyncController::new();
    sync.mark_archive_changed(ProtocolContext::Secondary);
    sync.mark_archive_changed(ProtocolContext::Secondary);
    assert_eq!(sync.pending_archive_context(), Some(ProtocolContext::Secondary));
}
