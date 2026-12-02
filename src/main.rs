mod apex_state;
mod app_state;
mod bot_service;
mod buffer_norm;
mod cli_console;
mod console_log;
mod context_selection;
mod controller_events;
mod device_state;
mod device_sync;
mod event_dispatcher;
mod game_context;
mod gamepad_binder;
mod gamepad_geometry;
mod gamepad_mapping;
mod kinematic;
mod macro_vault;
mod loadouts;
mod port_bus;
mod presets;
mod profile_engine;
mod profile_firmware;
mod runtime_storage;
mod vector_profiles;

use std::collections::{BTreeMap, BTreeSet};
use std::env;
use std::sync::mpsc::{self, Receiver, TryRecvError};
use std::sync::Arc;
use std::time::{Duration, Instant};

use eframe::egui::{
    self, pos2, Color32, FontId, Frame, Margin, RichText, Rounding, Stroke, TextStyle, Vec2,
};
use parking_lot::Mutex;

use apex_state::{ApexResolution, ApexSettings};
use app_state::{SavedControlState, WeaponSettings};
use console_log::{ConsoleFilter, ConsoleKind, ConsoleLog, ConsoleSource};
use context_selection::{Completion, SelectionCoordinator, SelectionTicket};
use controller_events::ControllerEvent;
use device_state::RestoredState;
use device_sync::{
    hot_parameter_for_weapon_field, hot_parameters_for_control_state, DeviceSyncController,
    DeviceSyncResult, SyncProgress, SyncStage,
};
use event_dispatcher::EventDispatcher;
use game_context::{supported_games, GameId, InputMode, ProtocolContext};
use gamepad_binder::{render_gamepad_binder, GamepadBinderAction, GamepadBinderState};
use gamepad_geometry::GamepadGeometry;
use gamepad_mapping::{GamepadMappingSnapshot, TargetId};
use macro_vault::MacroVault;
use loadouts::{LoadoutStore, RustLoadout};
use port_bus::{BusAbortHandle, BusInterface, ControllerRuntimeStatus, SharedBus};
use presets::MacroPreset;
use profile_engine::{
    HumanizeMode, PatternPreview, PatternPreviewSample, PatternPreviewTrack, ProfileEngine,
    ProfileOptions,
};
use vector_profiles::{ControllerConfig, SharedState};

const BACKGROUND: Color32 = Color32::from_rgb(7, 11, 19);
const SURFACE: Color32 = Color32::from_rgb(11, 18, 30);
const SURFACE_RAISED: Color32 = Color32::from_rgb(16, 26, 42);
const BORDER: Color32 = Color32::from_rgb(38, 65, 100);
const MUTED: Color32 = Color32::from_rgb(126, 158, 207);
const TEXT: Color32 = Color32::from_rgb(244, 248, 255);
const ACCENT_BRIGHT: Color32 = Color32::from_rgb(78, 163, 255);
const PROFILE_GRID_COLUMNS: usize = 4;
const PROFILE_TILE_HEIGHT: f32 = 60.0;
const PROFILE_TILE_GAP: f32 = 6.0;
const PROFILE_BIND_CLEAR_WIDTH: f32 = 18.0;
const PROFILE_BIND_GAP: f32 = 6.0;
const PROFILE_TILE_VERTICAL_PADDING: f32 = 6.0;
const PROFILE_TITLE_HEIGHT: f32 = 16.0;
const PROFILE_TITLE_TO_BIND_GAP: f32 = 3.0;
const PROFILE_BIND_HEIGHT: f32 = 22.0;
const PROFILE_SCROLL_VIEWPORT_HEIGHT: f32 = 118.0;
const EXTERNAL_SCROLLBAR_LEFT_INSET: f32 = 2.0;
const EXTERNAL_SCROLLBAR_RIGHT_GUTTER: f32 = 13.0;
const CONTROL_FRAME_MARGIN: f32 = 16.0;
const CONTROL_FRAME_BOTTOM_MARGIN: f32 = 8.0;
const FOOTER_CONTENT_HEIGHT: f32 = 18.0;

fn main() -> Result<(), eframe::Error> {
    runtime_storage::clear_legacy_local_state().expect("legacy local state is cleared");
    runtime_storage::initialize().expect("temporary runtime storage initializes");
    let state: SharedState = Arc::new(Mutex::new(ControllerConfig::default()));
    let bus: SharedBus = Arc::new(Mutex::new(BusInterface::create_instance()));
    let console_log = ConsoleLog::new();
    bus.lock().set_console_log(console_log.clone());
    let bus_abort = bus.lock().abort_handle();
    let detected_ports = BusInterface::scan_controllers();
    if let Some(hidden_port) = detected_ports
        .iter()
        .find(|port| port.starts_with("HID:"))
        .cloned()
    {
        let mut config = state.lock();
        if config.target_port == "COM11" {
            config.target_port = hidden_port;
        }
    }

    EventDispatcher::launch_engine(state.clone(), bus.clone());

    let args: Vec<String> = env::args().collect();
    if args.len() > 1 && cli_console::dispatch(&args[1..]) {
        return Ok(());
    }

    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size(Vec2::new(740.0, 1000.0))
            .with_min_inner_size(Vec2::new(740.0, 1000.0))
            .with_resizable(false)
            .with_title("Peripheral Manager"),
        ..Default::default()
    };

    eframe::run_native(
        "Peripheral Manager",
        options,
        Box::new(move |cc| {
            setup_custom_styles(&cc.egui_ctx);
            let saved_control = SavedControlState::load();
            let profile_engine = ProfileEngine::new();
            let mut device_sync = DeviceSyncController::new();
            device_sync.set_transport_abort(bus_abort.clone());
            device_sync.set_console_log(console_log.clone());
            let profile_status =
                "Connect the controller to load its PMFW profile package.".to_string();
            let selected_profile = saved_control.selected_weapon.clone().unwrap_or_default();
            Ok(Box::new(PeriphDashboard {
                state,
                bus,
                bus_abort,
                connected: false,
                disconnect_requested: false,
                detected_ports,
                log_status: "Choose a port to connect your controller.".to_string(),
                page: DashboardPage::Control,
                vault_status: String::new(),
                selected_pack: None,
                pending_pack_delete: None,
                preset_draft: MacroPreset::default(),
                preset_status: String::new(),
                pending_preset_delete: None,
                loadout_draft: RustLoadout {
                    name: "New Loadout".to_string(),
                    base_profile: selected_profile.clone(),
                    sight: "None".to_string(),
                    muzzle: "None".to_string(),
                    fire_mode: "Burst (3)".to_string(),
                    hipfire_multiplier: 1.0,
                    burst_delay_multiplier: 1.43,
                    ..Default::default()
                },
                loadout_status: String::new(),
                pending_loadout_delete: None,
                profile_engine,
                // The catalog is immutable compile-time data; runtime
                // values remain controller-owned. Seeding this cache avoids
                // a full PMFW HID transfer on the first Apex -> Rust switch.
                rust_profile_firmware_cache: Some(device_sync::bundled_profile_firmware()),
                hot_context_cache: [None, None],
                selected_profile,
                pending_profile_selection: None,
                profile_status,
                saved_control,
                binding_capture: None,
                binding_message: String::new(),
                gamepad_binder: GamepadBinderState::default(),
                gamepad_geometry: GamepadGeometry::load_embedded()
                    .expect("embedded Xbox 360 geometry"),
                gamepad_worker_receiver: None,
                profile_drag: None,
                profile_tile_positions: BTreeMap::new(),
                profile_scroll_offset: 0.0,
                profile_scroll_drag_grab: None,
                active_controls_scroll_offset: 0.0,
                active_controls_scroll_drag_grab: None,
                active_modules_scroll_offset: 0.0,
                active_modules_scroll_drag_grab: None,
                connection_log_scroll_offset: 0.0,
                connection_log_scroll_drag_grab: None,
                rename_dialog_profile: None,
                rename_dialog_draft: String::new(),
                rename_dialog_anchor: None,
                device_sync,
                runtime_status: None,
                console_log: console_log.clone(),
                console_filter: ConsoleFilter::All,
                console_auto_scroll: true,
                console_scroll_offset: 0.0,
                console_scroll_drag_grab: None,
                active_game: GameId::Rust,
                input_mode: InputMode::Mouse,
                gamepad_usb_toggle_bind: "F8".to_string(),
                apex_settings: ApexSettings::default(),
                apex_phase: 0,
                apex_jitter_active: false,
                apex_armor_armed: false,
                context_selection: SelectionCoordinator::new(),
                context_refresh_warning: None,
                context_receiver: None,
                context_progress: Arc::new(Mutex::new(SyncProgress::idle())),
                connection_receiver: None,
                apex_action_binds_scroll_offset: 0.0,
                apex_action_binds_scroll_drag_grab: None,
                pattern_viewer: PatternViewerState::new(),
            }))
        }),
    )
}
fn setup_custom_styles(ctx: &egui::Context) {
    let mut style = (*ctx.style()).clone();

    style.visuals.dark_mode = true;
    style.visuals.panel_fill = BACKGROUND;
    style.visuals.window_fill = BACKGROUND;
    style.visuals.faint_bg_color = SURFACE;
    style.visuals.extreme_bg_color = BACKGROUND;
    style.visuals.widgets.noninteractive.bg_fill = SURFACE;
    style.visuals.widgets.noninteractive.weak_bg_fill = SURFACE;
    style.visuals.widgets.noninteractive.bg_stroke = Stroke::new(1.0, BORDER);
    style.visuals.widgets.inactive.bg_fill = SURFACE_RAISED;
    style.visuals.widgets.inactive.weak_bg_fill = SURFACE_RAISED;
    style.visuals.widgets.inactive.bg_stroke = Stroke::new(1.0, BORDER);
    style.visuals.widgets.inactive.rounding = Rounding::same(5.0);
    style.visuals.widgets.hovered.bg_fill = Color32::from_rgb(23, 40, 68);
    style.visuals.widgets.hovered.weak_bg_fill = Color32::from_rgb(23, 40, 68);
    style.visuals.widgets.hovered.bg_stroke = Stroke::new(1.0, ACCENT_BRIGHT);
    style.visuals.widgets.hovered.rounding = Rounding::same(5.0);
    style.visuals.widgets.active.bg_fill = Color32::from_rgb(28, 58, 102);
    style.visuals.widgets.active.weak_bg_fill = Color32::from_rgb(28, 58, 102);
    style.visuals.widgets.active.bg_stroke = Stroke::new(1.0, ACCENT_BRIGHT);
    style.visuals.widgets.active.rounding = Rounding::same(5.0);
    style.visuals.selection.bg_fill = Color32::from_rgb(29, 72, 132);
    style.visuals.selection.stroke = Stroke::new(1.0, ACCENT_BRIGHT);
    style.interaction.selectable_labels = false;

    style.spacing.item_spacing = Vec2::new(8.0, 4.0);
    style.spacing.button_padding = Vec2::new(10.0, 7.0);
    style
        .text_styles
        .insert(TextStyle::Heading, FontId::proportional(23.0));
    style
        .text_styles
        .insert(TextStyle::Body, FontId::proportional(13.5));
    style
        .text_styles
        .insert(TextStyle::Small, FontId::proportional(11.0));
    ctx.set_style(style);
}

struct PeriphDashboard {
    state: SharedState,
    bus: SharedBus,
    bus_abort: BusAbortHandle,
    connected: bool,
    disconnect_requested: bool,
    detected_ports: Vec<String>,
    log_status: String,
    page: DashboardPage,
    vault_status: String,
    selected_pack: Option<String>,
    pending_pack_delete: Option<String>,
    preset_draft: MacroPreset,
    preset_status: String,
    pending_preset_delete: Option<String>,
    loadout_draft: RustLoadout,
    loadout_status: String,
    pending_loadout_delete: Option<String>,
    profile_engine: ProfileEngine,
    /// In-memory copy of the controller-owned Rust PMFW package. It avoids
    /// re-reading the full package on every Apex/Rust context switch while
    /// keeping disk storage out of the desktop application.
    rust_profile_firmware_cache: Option<Vec<u8>>,
    /// Last complete hot-parameter snapshots received from the controller,
    /// kept separately for Rust (slot 0) and Apex (slot 1). These mirrors
    /// avoid replaying the slow line-by-line `L` response on a context switch;
    /// controller events refresh the selected slot whenever a value changes.
    hot_context_cache: [Option<BTreeMap<String, String>>; 2],
    selected_profile: String,
    /// The most recent UI profile command awaiting the controller's event
    /// acknowledgement.  Older runtime snapshots must not roll it back.
    pending_profile_selection: Option<String>,
    profile_status: String,
    saved_control: SavedControlState,
    binding_capture: Option<BindCaptureTarget>,
    binding_message: String,
    gamepad_binder: GamepadBinderState,
    gamepad_geometry: GamepadGeometry,
    gamepad_worker_receiver: Option<Receiver<Result<GamepadWorkerResult, String>>>,
    profile_drag: Option<ProfileDragState>,
    profile_tile_positions: BTreeMap<String, egui::Pos2>,
    profile_scroll_offset: f32,
    profile_scroll_drag_grab: Option<f32>,
    active_controls_scroll_offset: f32,
    active_controls_scroll_drag_grab: Option<f32>,
    active_modules_scroll_offset: f32,
    active_modules_scroll_drag_grab: Option<f32>,
    connection_log_scroll_offset: f32,
    connection_log_scroll_drag_grab: Option<f32>,
    rename_dialog_profile: Option<String>,
    rename_dialog_draft: String,
    rename_dialog_anchor: Option<egui::Pos2>,
    device_sync: DeviceSyncController,
    runtime_status: Option<ControllerRuntimeStatus>,
    console_log: ConsoleLog,
    console_filter: ConsoleFilter,
    console_auto_scroll: bool,
    console_scroll_offset: f32,
    console_scroll_drag_grab: Option<f32>,
    active_game: GameId,
    input_mode: InputMode,
    gamepad_usb_toggle_bind: String,
    apex_settings: ApexSettings,
    apex_phase: u8,
    apex_jitter_active: bool,
    apex_armor_armed: bool,
    context_selection: SelectionCoordinator<ContextRequest>,
    context_refresh_warning: Option<String>,
    context_receiver: Option<Receiver<Result<ContextWorkerResult, ContextWorkerFailure>>>,
    context_progress: Arc<Mutex<SyncProgress>>,
    connection_receiver: Option<Receiver<Result<(String, String), String>>>,
    apex_action_binds_scroll_offset: f32,
    apex_action_binds_scroll_drag_grab: Option<f32>,
    pattern_viewer: PatternViewerState,
}

impl Drop for PeriphDashboard {
    fn drop(&mut self) {
        runtime_storage::cleanup();
    }
}
#[derive(Clone, Copy, PartialEq, Eq)]
enum DashboardPage {
    Control,
    MacroPacks,
    Presets,
    Firmware,
    Console,
    Settings,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ContextRequest {
    Game(GameId),
    InputMode(InputMode),
}

#[derive(Debug, Default, PartialEq, Eq)]
struct ContextReadyPayload {
    firmware: Option<Vec<u8>>,
    hot_parameters: BTreeMap<String, String>,
}

#[derive(Debug, PartialEq, Eq)]
enum ContextRefresh {
    Ready(ContextReadyPayload),
    Degraded {
        cached_hot_parameters: Option<BTreeMap<String, String>>,
        error: String,
    },
}

#[derive(Debug, PartialEq, Eq)]
struct ContextWorkerResult {
    ticket: SelectionTicket<ContextRequest>,
    refresh: ContextRefresh,
}

#[derive(Debug, PartialEq, Eq)]
struct ContextWorkerFailure {
    ticket: SelectionTicket<ContextRequest>,
    error: String,
}

#[derive(Debug)]
enum GamepadWorkerResult {
    Refreshed(GamepadMappingSnapshot),
    CaptureArmed,
    Confirmed(GamepadMappingSnapshot),
    Cancelled,
}

fn rust_context_firmware_or_bundled(firmware: Option<Vec<u8>>) -> Vec<u8> {
    let complete = firmware.as_deref().and_then(|bytes| {
        let parsed = profile_firmware::ProfileFirmware::parse(bytes).ok()?;
        (parsed.profiles.len() >= 17
            && parsed.profiles.iter().any(|profile| profile.id == "T1_SMG")
            && device_sync::profile_package_matches_bundled_capabilities(bytes))
            .then_some(bytes)
    });
    complete
        .map(ToOwned::to_owned)
        .unwrap_or_else(device_sync::bundled_profile_firmware)
}

fn cached_rust_profile_firmware(cached: Option<Vec<u8>>) -> Option<Vec<u8>> {
    cached.filter(|bytes| {
        profile_firmware::ProfileFirmware::parse(bytes)
            .map(|firmware| {
                firmware.profiles.len() >= 17
                    && firmware
                        .profiles
                        .iter()
                        .any(|profile| profile.id == "T1_SMG")
                    && device_sync::profile_package_matches_bundled_capabilities(bytes)
            })
            .unwrap_or(false)
    })
}

fn cached_context_hot_parameters(
    cache: &[Option<BTreeMap<String, String>>; 2],
    context: ProtocolContext,
) -> Option<BTreeMap<String, String>> {
    cache
        .get(context.wire_id() as usize)
        .and_then(|snapshot| snapshot.as_ref())
        .filter(|snapshot| !snapshot.is_empty())
        .cloned()
}

fn load_hot_parameters_with_one_retry<F>(mut load: F) -> Result<BTreeMap<String, String>, String>
where
    F: FnMut() -> Result<BTreeMap<String, String>, String>,
{
    match load() {
        Ok(values) => Ok(values),
        Err(_) => load(),
    }
}

#[cfg(test)]
mod context_payload_tests {
    use super::{
        cached_context_hot_parameters, cached_rust_profile_firmware,
        rust_context_firmware_or_bundled, ContextReadyPayload,
    };
    use crate::device_sync;
    use crate::game_context::ProtocolContext;
    use crate::profile_firmware::ProfileFirmware;
    use std::collections::BTreeMap;

    #[test]
    fn context_restore_keeps_firmware_and_hot_parameters_together() {
        let payload = ContextReadyPayload {
            firmware: Some(vec![1, 2, 3]),
            hot_parameters: BTreeMap::from([("c0.f04".to_string(), "Left Ctrl".to_string())]),
        };
        assert_eq!(payload.firmware.as_deref(), Some(&[1, 2, 3][..]));
        assert_eq!(
            payload.hot_parameters.get("c0.f04").map(String::as_str),
            Some("Left Ctrl")
        );
    }

    #[test]
    fn hot_parameter_refresh_retries_exactly_once() {
        let mut calls = 0;

        let values = super::load_hot_parameters_with_one_retry(|| {
            calls += 1;
            if calls == 1 {
                Err("first timeout".to_string())
            } else {
                Ok(BTreeMap::from([("c1.f07".to_string(), "1".to_string())]))
            }
        })
        .expect("second controller read must recover the refresh");

        assert_eq!(calls, 2);
        assert_eq!(values.get("c1.f07").map(String::as_str), Some("1"));
    }

    #[test]
    fn rust_context_without_controller_firmware_uses_complete_bundled_catalog() {
        let bytes = rust_context_firmware_or_bundled(None);
        let firmware = ProfileFirmware::parse(&bytes).expect("bundled context catalog must parse");
        assert_eq!(firmware.profiles.len(), 17);
        assert!(firmware
            .profiles
            .iter()
            .any(|profile| profile.id == "T1_SMG"));
    }

    #[test]
    fn valid_rust_firmware_cache_can_be_reused_for_context_switch() {
        let bytes = device_sync::bundled_profile_firmware();
        assert!(cached_rust_profile_firmware(Some(bytes)).is_some());
    }

    #[test]
    fn stale_rust_firmware_cache_is_rejected_after_module_matrix_update() {
        let mut bytes = device_sync::bundled_profile_firmware();
        let id_offset = bytes
            .windows(b"AK47".len())
            .position(|window| window == b"AK47")
            .expect("AK47 profile id");
        let capabilities_offset = id_offset - 20 + 16;
        let capabilities = u16::from_le_bytes([
            bytes[capabilities_offset],
            bytes[capabilities_offset + 1],
        ]) | (1 << 9);
        bytes[capabilities_offset..capabilities_offset + 2]
            .copy_from_slice(&capabilities.to_le_bytes());
        let checksum = crc32fast::hash(&bytes[16..]);
        bytes[12..16].copy_from_slice(&checksum.to_le_bytes());

        assert!(cached_rust_profile_firmware(Some(bytes)).is_none());
    }

    #[test]
    fn context_switch_reuses_the_last_controller_hot_snapshot() {
        let mut cache: [Option<BTreeMap<String, String>>; 2] = [None, None];
        cache[ProtocolContext::Primary.wire_id() as usize] = Some(BTreeMap::from([(
            "active_weapon".to_string(),
            "AK47".to_string(),
        )]));

        let snapshot = cached_context_hot_parameters(&cache, ProtocolContext::Primary)
            .expect("a controller snapshot should be reusable");
        assert_eq!(
            snapshot.get("active_weapon").map(String::as_str),
            Some("AK47")
        );
        assert!(cached_context_hot_parameters(&cache, ProtocolContext::Secondary).is_none());
    }
}

#[derive(Clone, PartialEq, Eq)]
enum BindCaptureTarget {
    Profile(String),
    Crouch,
    ProfileCycle,
    MacroToggle,
    Ads,
    GamepadUsbToggle,
    Apex(u16),
    Gamepad(TargetId),
}

#[derive(Clone)]
struct ProfileDragState {
    profile: String,
    insertion_index: usize,
    pointer_offset: Vec2,
}

#[derive(Default)]
struct ProfileTileEvents {
    select: bool,
    rename: bool,
    start_drag: bool,
    begin_bind_capture: bool,
    clear_bind: bool,
}

struct PatternViewerState {
    open: bool,
    running: bool,
    seed: u32,
    cycle: u32,
    cycle_started: Instant,
    paused_elapsed_ms: f32,
    preview: Option<PatternPreview>,
}

impl PatternViewerState {
    fn new() -> Self {
        Self {
            open: false,
            running: true,
            seed: 0x41C6_4E6D,
            cycle: 1,
            cycle_started: Instant::now(),
            paused_elapsed_ms: 0.0,
            preview: None,
        }
    }
}

impl eframe::App for PeriphDashboard {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        // Controller readers and UI actions wake the context through
        // ConsoleLog. Keep only a slow safety repaint when the window is
        // otherwise idle; the old 60 ms full-tree repaint consumed a core.
        self.console_log.set_repaint_context(ctx.clone());
        self.poll_device_sync();
        self.poll_gamepad_worker();
        self.refresh_gamepad_binder_after_gap();
        self.handle_bind_capture(ctx);
        let blocking_modal_open = self.device_sync.blocks_interaction()
            || self.context_selection.in_flight_target().is_some();
        ctx.request_repaint_after(Duration::from_millis(
            if self.binding_capture.is_some()
                || blocking_modal_open
                || self.gamepad_binder.is_open()
                || self.gamepad_worker_receiver.is_some()
                || (self.pattern_viewer.open && self.pattern_viewer.running)
            {
                16
            } else {
                1000
            },
        ));
        egui::CentralPanel::default()
            .frame(Frame::default().fill(BACKGROUND).inner_margin(Margin {
                left: CONTROL_FRAME_MARGIN,
                right: CONTROL_FRAME_MARGIN,
                top: CONTROL_FRAME_MARGIN,
                bottom: CONTROL_FRAME_BOTTOM_MARGIN,
            }))
            .show(ctx, |ui| {
                if blocking_modal_open {
                    ui.disable();
                }
                self.render_header(ui);
                ui.add_space(6.0);
                self.render_navigation(ui);
                ui.add_space(8.0);
                let footer_height = footer_layout_height(CONTROL_FRAME_BOTTOM_MARGIN);
                let content_height = (ui.available_height() - footer_height - 2.0).max(0.0);
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), content_height),
                    egui::Layout::top_down(egui::Align::Min),
                    |ui| match self.page {
                        DashboardPage::Control => self.render_control_page(ui),
                        DashboardPage::Console => self.render_console_page(ui),
                        page => {
                            egui::ScrollArea::vertical()
                                .auto_shrink([false, false])
                                .show(ui, |ui| match page {
                                    DashboardPage::MacroPacks => self.render_macro_packs_page(ui),
                                    DashboardPage::Presets => self.render_presets_page(ui),
                                    DashboardPage::Firmware => self.render_firmware_page(ui),
                                    DashboardPage::Settings => self.render_settings_page(ui),
                                    DashboardPage::Console => unreachable!(),
                                    DashboardPage::Control => unreachable!(),
                                });
                        }
                    },
                );
                ui.add_space(2.0);
                let (footer_rect, _) = ui.allocate_exact_size(
                    Vec2::new(ui.available_width(), footer_height),
                    egui::Sense::hover(),
                );
                ui.painter().text(
                    footer_label_position(footer_rect),
                    egui::Align2::CENTER_CENTER,
                    "PERIPHERAL MANAGER  /  DEVICE CONTROL PANEL",
                    FontId::proportional(10.0),
                    Color32::from_rgb(76, 95, 124),
                );
            });
        self.render_device_sync_modal(ctx);
        self.render_context_change_modal(ctx);
        self.render_pattern_viewer(ctx);
        let gamepad_actions =
            render_gamepad_binder(ctx, &mut self.gamepad_binder, &self.gamepad_geometry);
        for action in gamepad_actions {
            self.dispatch_gamepad_action(action);
        }
    }
}

impl PeriphDashboard {
    fn render_navigation(&mut self, ui: &mut egui::Ui) {
        let gap = ui.spacing().item_spacing.x;
        let mut navigation = vec![
            (DashboardPage::Control, "RUST"),
            (DashboardPage::MacroPacks, "METHOD PACKS"),
        ];
        if self.active_game == GameId::Rust {
            navigation.push((DashboardPage::Presets, "LOADOUTS"));
        }
        navigation.extend([
            (DashboardPage::Firmware, "PROFILE FIRMWARE"),
            (DashboardPage::Console, "CONSOLE"),
            (DashboardPage::Settings, "SETTINGS"),
        ]);
        let slot_count = navigation.len().max(1) as f32;
        let slot_width = ((ui.available_width() - gap * (slot_count - 1.0)).max(0.0)) / slot_count;
        ui.horizontal(|row| {
            row.spacing_mut().item_spacing.x = gap;
            for (index, (page, label)) in navigation.iter().copied().enumerate() {
                if index == 0 {
                    row.allocate_ui_with_layout(
                        Vec2::new(slot_width, 28.0),
                        egui::Layout::left_to_right(egui::Align::Center),
                        |ui| {
                            ui.spacing_mut().item_spacing.x = 0.0;
                            let arrow_width = 22.0;
                            let body_width = (slot_width - arrow_width).max(44.0);
                            // On a secondary page the game selector is a
                            // neutral navigation control; only the currently
                            // open game page receives the active fill.
                            let fill = if self.page == DashboardPage::Control {
                                Color32::from_rgb(25, 57, 104)
                            } else {
                                SURFACE
                            };
                            let body = ui.add_sized(
                                [body_width, 28.0],
                                egui::Button::new("")
                                    .fill(Color32::TRANSPARENT)
                                    .stroke(Stroke::NONE)
                                    .rounding(Rounding {
                                        nw: 5.0,
                                        sw: 5.0,
                                        ne: 0.0,
                                        se: 0.0,
                                    }),
                            );
                            if body.clicked() {
                                self.page = DashboardPage::Control;
                            }
                            let (arrow_rect, arrow_hovered) = ui
                                .push_id("game_navigation_arrow", |ui| {
                                    let arrow_response = ui.allocate_ui_with_layout(
                                        Vec2::new(arrow_width, 28.0),
                                        egui::Layout::centered_and_justified(
                                            egui::Direction::LeftToRight,
                                        ),
                                        |ui| {
                                            ui.scope(|ui| {
                                                let style = ui.style_mut();
                                                style.spacing.button_padding = Vec2::ZERO;
                                                let rounding = Rounding {
                                                    nw: 0.0,
                                                    sw: 0.0,
                                                    ne: 5.0,
                                                    se: 5.0,
                                                };
                                                style.visuals.widgets.inactive.bg_fill = fill;
                                                style.visuals.widgets.inactive.bg_stroke =
                                                    Stroke::NONE;
                                                style.visuals.widgets.inactive.rounding = rounding;
                                                style.visuals.widgets.active.bg_fill =
                                                    Color32::TRANSPARENT;
                                                style.visuals.widgets.active.bg_stroke =
                                                    Stroke::NONE;
                                                style.visuals.widgets.active.rounding = rounding;
                                                style.visuals.widgets.open.bg_fill =
                                                    Color32::TRANSPARENT;
                                                style.visuals.widgets.open.bg_stroke = Stroke::NONE;
                                                style.visuals.widgets.open.rounding = rounding;
                                                style.visuals.widgets.hovered.bg_fill =
                                                    Color32::TRANSPARENT;
                                                style.visuals.widgets.hovered.bg_stroke =
                                                    Stroke::NONE;
                                                style.visuals.widgets.hovered.rounding = rounding;
                                                ui.menu_button(
                                                    RichText::new("")
                                                        .size(11.0)
                                                        .strong()
                                                        .color(TEXT),
                                                    |ui| {
                                                        ui.set_min_width(92.0);
                                                        for game in supported_games() {
                                                            if ui
                                                                .selectable_label(
                                                                    self.active_game == *game,
                                                                    game.as_wire(),
                                                                )
                                                                .clicked()
                                                            {
                                                                self.page = DashboardPage::Control;
                                                                if self.active_game != *game {
                                                                    self.request_context_change(
                                                                        ContextRequest::Game(*game),
                                                                    );
                                                                }
                                                                ui.close_menu();
                                                            }
                                                        }
                                                    },
                                                )
                                                .response
                                            })
                                        },
                                    );
                                    let rect = arrow_response.response.rect;
                                    let hovered = arrow_response.inner.inner.hovered();
                                    arrow_response
                                        .inner
                                        .inner
                                        .on_hover_text("Choose the active controller context");
                                    (rect, hovered)
                                })
                                .inner;
                            // menu_button paints its own compact widget even
                            // when the label is empty. Paint one shared frame
                            // for both segments so the seam cannot protrude.
                            let selector_rect = body.rect.union(arrow_rect);
                            let selector_fill = if body.hovered() || arrow_hovered {
                                Color32::from_rgb(32, 74, 133)
                            } else {
                                fill
                            };
                            let selector_rounding = Rounding::same(5.0);
                            ui.painter().rect_filled(
                                selector_rect,
                                selector_rounding,
                                selector_fill,
                            );
                            ui.painter().rect_stroke(
                                selector_rect,
                                selector_rounding,
                                Stroke::new(1.0, BORDER),
                            );
                            ui.painter().line_segment(
                                [
                                    pos2(arrow_rect.min.x, selector_rect.min.y + 1.0),
                                    pos2(arrow_rect.min.x, selector_rect.max.y - 1.0),
                                ],
                                Stroke::new(1.0, BORDER),
                            );
                            // Draw the chevron as vector lines instead of a
                            // font glyph, which can render as a square when
                            // the selected font lacks U+25BE.
                            let chevron_center = arrow_rect.center();
                            ui.painter().line_segment(
                                [
                                    chevron_center + Vec2::new(-3.0, -1.0),
                                    chevron_center + Vec2::new(0.0, 2.0),
                                ],
                                Stroke::new(1.2, TEXT),
                            );
                            ui.painter().line_segment(
                                [
                                    chevron_center + Vec2::new(0.0, 2.0),
                                    chevron_center + Vec2::new(3.0, -1.0),
                                ],
                                Stroke::new(1.2, TEXT),
                            );
                            ui.painter().text(
                                selector_rect.center(),
                                egui::Align2::CENTER_CENTER,
                                self.active_game.as_wire(),
                                FontId::proportional(10.0),
                                TEXT,
                            );
                        },
                    );
                    continue;
                }
                let selected = self.page == page;
                let button = egui::Button::new(
                    RichText::new(label).size(10.0).strong().color(if selected {
                        TEXT
                    } else {
                        MUTED
                    }),
                )
                .fill(if selected {
                    Color32::from_rgb(25, 57, 104)
                } else {
                    SURFACE
                })
                .min_size(Vec2::new(slot_width, 28.0));
                if row.add(button).clicked() {
                    self.page = page;
                }
            }
        });
    }

    fn render_control_page(&mut self, ui: &mut egui::Ui) {
        if self.active_game == GameId::Apex {
            self.render_apex_page(ui);
            return;
        }
        render_two_column_row(
            ui,
            false,
            |ui, this| {
                render_panel_card(
                    ui,
                    "DEVICE CONNECTION",
                    "Select a serial interface and manage the hardware link.",
                    184.0,
                    |ui, this| this.render_connection(ui),
                    this,
                )
            },
            |ui, this| {
                render_panel_card(
                    ui,
                    "BASE SETTINGS",
                    "Global sensitivity values for the active PMFW profile.",
                    184.0,
                    |ui, this| this.render_macro_settings(ui),
                    this,
                )
            },
            self,
        );
        ui.add_space(8.0);
        render_panel_card(
            ui,
            "PROFILE LIBRARY",
            "Choose the active controller profile.",
            156.0,
            |ui, this| this.render_profiles(ui),
            self,
        );
        ui.add_space(8.0);
        render_two_column_row(
            ui,
            true,
            |ui, this| {
                render_fill_panel_card(
                    ui,
                    "ACTIVE PROFILE MODULES",
                    "Modules are saved independently for each weapon.",
                    156.0,
                    |ui, this| this.render_weapon_modules(ui),
                    this,
                )
            },
            |ui, this| {
                render_fill_panel_card(
                    ui,
                    "ACTIVE CONTROLS",
                    "Global behavior and input bindings.",
                    156.0,
                    |ui, this| this.render_controls(ui),
                    this,
                )
            },
            self,
        );
    }

    fn render_apex_page(&mut self, ui: &mut egui::Ui) {
        render_two_column_row(
            ui,
            false,
            |ui, this| {
                render_panel_card(
                    ui,
                    "DEVICE CONNECTION",
                    "Select a serial interface and manage the hardware link.",
                    184.0,
                    |ui, this| this.render_connection(ui),
                    this,
                )
            },
            |ui, this| {
                render_panel_card(
                    ui,
                    "APEX LIVE STATE",
                    "The controller owns action state and reports transitions here.",
                    184.0,
                    |ui, this| this.render_apex_live_state(ui),
                    this,
                )
            },
            self,
        );
        ui.add_space(8.0);
        render_fill_panel_card(
            ui,
            "APEX ACTIONS",
            "Context-specific actions and bindings stored on the controller.",
            0.0,
            |ui, this| this.render_apex_actions(ui),
            self,
        );
    }

    fn render_apex_live_state(&mut self, ui: &mut egui::Ui) {
        let resolution = match self.apex_settings.resolution {
            ApexResolution::R1920x1080 => "1920 × 1080",
            ApexResolution::R2560x1440 => "2560 × 1440",
        };
        ui.label(
            RichText::new(format!("RESOLUTION  {resolution}"))
                .size(12.0)
                .strong()
                .color(TEXT),
        );
        ui.add_space(8.0);
        ui.label(
            RichText::new(format!("PHASE  {}", self.apex_phase))
                .size(12.0)
                .color(TEXT),
        );
        ui.label(
            RichText::new(format!(
                "JITTER  {}",
                if self.apex_jitter_active { "ON" } else { "OFF" }
            ))
            .size(12.0)
            .color(if self.apex_jitter_active {
                ACCENT_BRIGHT
            } else {
                MUTED
            }),
        );
        ui.label(
            RichText::new(format!(
                "ARMOR  {}",
                if self.apex_armor_armed {
                    "ARMED"
                } else {
                    "READY"
                }
            ))
            .size(12.0)
            .color(if self.apex_armor_armed {
                ACCENT_BRIGHT
            } else {
                MUTED
            }),
        );
        ui.add_space(8.0);
        ui.label(
            RichText::new("STATE IS REPORTED BY ESP32-S3")
                .size(10.0)
                .strong()
                .color(MUTED),
        );
    }

    fn render_apex_actions(&mut self, ui: &mut egui::Ui) {
        let mut settings = self.apex_settings.clone();
        let mut changed = Vec::<(u16, String)>::new();

        ui.horizontal(|ui| {
            ui.label(RichText::new("Resolution").size(13.5).strong().color(TEXT));
            egui::ComboBox::from_id_source("apex_resolution")
                .selected_text(match settings.resolution {
                    ApexResolution::R1920x1080 => "1920 × 1080",
                    ApexResolution::R2560x1440 => "2560 × 1440",
                })
                .show_ui(ui, |ui| {
                    if ui
                        .selectable_value(
                            &mut settings.resolution,
                            ApexResolution::R1920x1080,
                            "1920 × 1080",
                        )
                        .changed()
                    {
                        changed.push((22, "1920x1080".to_string()));
                    }
                    if ui
                        .selectable_value(
                            &mut settings.resolution,
                            ApexResolution::R2560x1440,
                            "2560 × 1440",
                        )
                        .changed()
                    {
                        changed.push((22, "2560x1440".to_string()));
                    }
                });
        });
        ui.add_space(6.0);

        for (field_id, label, value) in [
            (6, "E action", &mut settings.e_action_enabled),
            (7, "Jitter", &mut settings.jitter_enabled),
            (8, "Armor change", &mut settings.armor_enabled),
            (9, "Movement sequence", &mut settings.sequence_enabled),
            (10, "Superglide", &mut settings.superglide_enabled),
            (11, "Quick rope", &mut settings.quick_rope_enabled),
        ] {
            if ui
                .checkbox(value, RichText::new(label).size(13.5).strong().color(TEXT))
                .changed()
            {
                changed.push((field_id, if *value { "1" } else { "0" }.to_string()));
            }
        }
        ui.horizontal(|ui| {
            ui.label(
                RichText::new("Armor idle window (ms)")
                    .size(13.5)
                    .strong()
                    .color(TEXT),
            );
            if ui
                .add(
                    egui::DragValue::new(&mut settings.armor_idle_ms)
                        .range(1..=1_000)
                        .speed(1),
                )
                .changed()
            {
                changed.push((21, settings.armor_idle_ms.to_string()));
            }
        });

        ui.separator();
        ui.label(
            RichText::new("ACTION BINDS")
                .size(10.0)
                .strong()
                .color(MUTED),
        );
        let binds = [
            (12, "Aerial action", settings.x1_bind.clone()),
            (13, "Quick pickup", settings.x2_bind.clone()),
            (14, "Jitter toggle", settings.caps_bind.clone()),
            (15, "Armor arm", settings.scroll_bind.clone()),
            (16, "Left shift", settings.shift_bind.clone()),
            (17, "Interact", settings.e_bind.clone()),
            (18, "Jump", settings.space_bind.clone()),
            (19, "Move", settings.w_bind.clone()),
            (20, "Wheel action", settings.wheel_up_bind.clone()),
        ];
        let viewport_height = ui.available_height().clamp(96.0, 210.0);
        let scroll_output = egui::ScrollArea::vertical()
            .id_source("apex_action_binds_scroll")
            .max_height(viewport_height)
            .auto_shrink([false, false])
            .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
            .enable_scrolling(false)
            .vertical_scroll_offset(self.apex_action_binds_scroll_offset)
            .show(ui, |scroll_ui| {
                for (field_id, label, bind) in binds {
                    self.render_apex_bind_row(scroll_ui, label, field_id, &bind);
                }
            });
        render_external_scrollbar(
            ui,
            scroll_output.inner_rect,
            scroll_output.content_size.y,
            &mut self.apex_action_binds_scroll_offset,
            &mut self.apex_action_binds_scroll_drag_grab,
            egui::Id::new("apex_action_binds_external_scrollbar"),
        );

        if !changed.is_empty() {
            settings.sanitize();
            self.apex_settings = settings;
            for (field_id, value) in changed {
                self.request_apex_parameter(field_id, value);
            }
            self.profile_status = "Apex settings queued on controller.".to_string();
        }
    }

    fn render_apex_bind_row(&mut self, ui: &mut egui::Ui, label: &str, field_id: u16, bind: &str) {
        ui.horizontal(|ui| {
            ui.label(RichText::new(label).size(12.5).color(TEXT));
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let capturing = self.binding_capture == Some(BindCaptureTarget::Apex(field_id));
                let button_label = if capturing { "PRESS KEY" } else { bind };
                if render_bind_button(ui, button_label, Vec2::new(128.0, 28.0), capturing).clicked()
                {
                    self.start_bind_capture(BindCaptureTarget::Apex(field_id));
                }
            });
        });
    }

    fn render_settings_page(&mut self, ui: &mut egui::Ui) {
        render_panel_card(
            ui,
            "INPUT SETTINGS",
            "Output mode is stored and confirmed by ESP32-S3.",
            0.0,
            |ui, this| {
                ui.label(
                    RichText::new("MOUSE OUTPUT MODE")
                        .size(10.0)
                        .strong()
                        .color(MUTED),
                );
                ui.horizontal(|ui| {
                    let mouse_selected = this.input_mode == InputMode::Mouse;
                    if ui
                        .selectable_label(
                            mouse_selected,
                            RichText::new("MOUSE").color(if mouse_selected { TEXT } else { MUTED }),
                        )
                        .clicked()
                    {
                        this.request_context_change(ContextRequest::InputMode(InputMode::Mouse));
                    }
                    let joystick_selected = this.input_mode == InputMode::Joystick;
                    if ui
                        .selectable_label(
                            joystick_selected,
                            RichText::new("JOYSTICK").color(if joystick_selected {
                                TEXT
                            } else {
                                MUTED
                            }),
                        )
                        .clicked()
                    {
                        this.request_context_change(ContextRequest::InputMode(InputMode::Joystick));
                    }
                });
                ui.add_space(8.0);
                ui.label(
                    RichText::new("KEYBOARD INTERFACE")
                        .size(10.0)
                        .strong()
                        .color(MUTED),
                );
                ui.label(
                    RichText::new("ENUMERATED / IDLE (reserved for future keyboard input)")
                        .size(11.0)
                        .color(TEXT),
                );
                ui.add_space(10.0);
                ui.label(
                    RichText::new("XBOX 360 CONTROLLER")
                        .size(10.0)
                        .strong()
                        .color(MUTED),
                );
                ui.label(
                    RichText::new("The controller stores and confirms every physical mapping.")
                        .size(11.0)
                        .color(TEXT),
                );
                ui.add_space(4.0);
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new("Virtual controller USB")
                            .size(12.5)
                            .color(TEXT),
                    );
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        let enabled = this.saved_control.control.joystick_enabled;
                        if ui
                            .selectable_label(!enabled, RichText::new("DISABLE").size(11.0))
                            .clicked()
                            && enabled
                        {
                            this.set_joystick_enabled(false);
                        }
                        if ui
                            .selectable_label(enabled, RichText::new("ENABLE").size(11.0))
                            .clicked()
                            && !enabled
                        {
                            this.set_joystick_enabled(true);
                        }
                    });
                });
                if ui.button("OPEN GAMEPAD BINDINGS").clicked() {
                    let snapshot = this.bus.lock().confirmed_gamepad_mapping().cloned();
                    this.gamepad_binder.open(snapshot);
                    if !this.gamepad_binder.is_fresh() {
                        this.dispatch_gamepad_action(GamepadBinderAction::Refresh);
                    }
                }
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new("Physical controller toggle")
                            .size(12.5)
                            .color(TEXT),
                    );
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        let capturing =
                            this.binding_capture == Some(BindCaptureTarget::GamepadUsbToggle);
                        let label = if capturing {
                            "PRESS KEY"
                        } else {
                            this.gamepad_usb_toggle_bind.as_str()
                        };
                        if render_bind_button(ui, label, Vec2::new(128.0, 28.0), capturing)
                            .clicked()
                        {
                            this.start_bind_capture(BindCaptureTarget::GamepadUsbToggle);
                        }
                    });
                });
                ui.label(
                    RichText::new(
                        "Removes or restores the XInput device in Windows; mouse and keyboard reconnect briefly.",
                    )
                    .size(10.5)
                    .color(MUTED),
                );
                if let Some(request) = this.context_selection.in_flight_target() {
                    ui.add_space(8.0);
                    ui.label(
                        RichText::new(match request {
                            ContextRequest::Game(game) => {
                                format!("Switching game to {}…", game.as_wire())
                            }
                            ContextRequest::InputMode(mode) => {
                                format!("Switching input to {}…", mode.as_wire())
                            }
                        })
                        .size(11.0)
                        .color(MUTED),
                    );
                }
            },
            self,
        );
    }

    fn render_console_page(&mut self, ui: &mut egui::Ui) {
        render_fill_panel_card(
            ui,
            "DEVICE CONSOLE",
            "In-memory diagnostic history for this session.",
            0.0,
            |ui, this| {
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new(format!("{} ENTRIES", this.console_log.len()))
                            .size(10.0)
                            .strong()
                            .color(MUTED),
                    );
                    ui.add_space(8.0);
                    if ui
                        .button(
                            RichText::new("CLEAR")
                                .size(10.0)
                                .strong()
                                .color(ACCENT_BRIGHT),
                        )
                        .clicked()
                    {
                        this.console_log.clear();
                        this.console_scroll_offset = 0.0;
                    }
                    ui.checkbox(&mut this.console_auto_scroll, "AUTO-SCROLL");
                });
                ui.add_space(6.0);
                ui.horizontal_wrapped(|ui| {
                    for filter in [
                        ConsoleFilter::All,
                        ConsoleFilter::Tx,
                        ConsoleFilter::Rx,
                        ConsoleFilter::Info,
                        ConsoleFilter::Warn,
                        ConsoleFilter::Errors,
                    ] {
                        let selected = this.console_filter == filter;
                        if ui
                            .add(
                                egui::Button::new(
                                    RichText::new(filter.label())
                                        .size(9.0)
                                        .strong()
                                        .color(if selected { TEXT } else { MUTED }),
                                )
                                .fill(if selected {
                                    Color32::from_rgb(25, 57, 104)
                                } else {
                                    SURFACE_RAISED
                                })
                                .stroke(Stroke::new(
                                    1.0,
                                    if selected { ACCENT_BRIGHT } else { BORDER },
                                ))
                                .min_size(Vec2::new(58.0, 24.0)),
                            )
                            .clicked()
                        {
                            this.console_filter = filter;
                            this.console_scroll_offset = 0.0;
                        }
                    }
                });
                ui.add_space(7.0);
                let entries = this.console_log.snapshot(this.console_filter);
                // Reserve the header/filter rows so the log viewport stays inside
                // the fixed dashboard area instead of growing past the footer.
                let viewport_height = (ui.available_height() - 92.0).max(180.0);
                let mut console_scroll = egui::ScrollArea::vertical()
                    .id_source("device_console_log")
                    .max_height(viewport_height)
                    .auto_shrink([false, false])
                    .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
                    .enable_scrolling(false)
                    .stick_to_bottom(this.console_auto_scroll);
                if !this.console_auto_scroll {
                    console_scroll =
                        console_scroll.vertical_scroll_offset(this.console_scroll_offset);
                }
                let output = console_scroll.show(ui, |log_ui| {
                    if entries.is_empty() {
                        log_ui.label(
                            RichText::new("No events in this session.")
                                .size(11.0)
                                .color(MUTED),
                        );
                    }
                    let row_width = log_ui.available_width();
                    log_ui.set_width(row_width);
                    for (row_index, entry) in entries.iter().enumerate() {
                        let color = match entry.kind {
                            ConsoleKind::Error => Color32::from_rgb(255, 140, 150),
                            ConsoleKind::Warn => Color32::from_rgb(244, 196, 96),
                            ConsoleKind::Tx => Color32::from_rgb(130, 190, 255),
                            ConsoleKind::Rx => Color32::from_rgb(111, 220, 173),
                            ConsoleKind::Info => TEXT,
                        };
                        let elapsed = format_console_elapsed(entry.elapsed_ms);
                        let line = format_console_line(
                            elapsed.as_str(),
                            entry.sequence,
                            entry.source.label(),
                            entry.kind.label(),
                            &entry.text,
                        );
                        Frame::default()
                            .fill(if row_index % 2 == 0 {
                                Color32::from_rgba_premultiplied(18, 31, 49, 92)
                            } else {
                                Color32::TRANSPARENT
                            })
                            .inner_margin(Margin::symmetric(5.0, 2.0))
                            .show(log_ui, |row| {
                                row.set_width((row_width - 10.0).max(0.0));
                                row.add(
                                    egui::Label::new(RichText::new(line).size(10.5).color(color))
                                        .wrap(),
                                );
                            });
                    }
                    if this.console_auto_scroll && !entries.is_empty() {
                        log_ui.scroll_to_cursor(Some(egui::Align::BOTTOM));
                    }
                });
                let wheel_over_console = ui.rect_contains_pointer(output.inner_rect)
                    && ui.input(|input| input.smooth_scroll_delta.y != 0.0);
                // Keep the external thumb synchronized with egui's resolved
                // offset. This is especially important while stick_to_bottom is
                // active: the content can grow between frames.
                this.console_scroll_offset = output.state.offset.y.max(0.0);
                render_external_scrollbar(
                    ui,
                    output.inner_rect,
                    output.content_size.y,
                    &mut this.console_scroll_offset,
                    &mut this.console_scroll_drag_grab,
                    egui::Id::new("device_console_external_scrollbar"),
                );
                if wheel_over_console || this.console_scroll_drag_grab.is_some() {
                    this.console_auto_scroll = false;
                }
            },
            self,
        );
    }

    fn render_macro_packs_page(&mut self, ui: &mut egui::Ui) {
        render_panel_card(
            ui,
            "PERIPHVAULT",
            "Import compatible method packs into the encrypted controller archive.",
            0.0,
            |ui, this| {
                ui.horizontal(|ui| {
                    if ui
                        .button(
                            RichText::new("IMPORT FILE")
                                .size(11.0)
                                .strong()
                                .color(ACCENT_BRIGHT),
                        )
                        .clicked()
                    {
                        if let Some(path) = rfd::FileDialog::new()
                            .add_filter("Method packs", &["json", "amc"])
                            .pick_file()
                        {
                            let result = MacroVault::import_file(path);
                            this.vault_status = if result.success {
                                format!(
                                    "Imported {} method(s) into {}.",
                                    result.macros.len(),
                                    result.pack_name
                                )
                            } else {
                                result.errors.join(" ")
                            };
                            this.selected_pack =
                                (!result.pack_name.is_empty()).then_some(result.pack_name);
                            if result.success {
                                this.mark_device_changed();
                            }
                        }
                    }
                    if ui
                        .button(
                            RichText::new("IMPORT FOLDER")
                                .size(11.0)
                                .color(ACCENT_BRIGHT),
                        )
                        .clicked()
                    {
                        if let Some(path) = rfd::FileDialog::new().pick_folder() {
                            let result = MacroVault::import_directory(path);
                            this.vault_status = if result.success {
                                format!("Imported {} method(s).", result.macros.len())
                            } else {
                                result.errors.join(" ")
                            };
                            if result.success {
                                this.mark_device_changed();
                            }
                        }
                    }
                });
                ui.add_space(8.0);
                let packs = MacroVault::list_packs();
                if packs.is_empty() {
                    ui.label(RichText::new("No method packs have been imported yet.").color(MUTED));
                }
                for pack in packs {
                    let selected = this.selected_pack.as_deref() == Some(pack.as_str());
                    if ui
                        .selectable_label(
                            selected,
                            RichText::new(&pack).color(if selected { TEXT } else { ACCENT_BRIGHT }),
                        )
                        .clicked()
                    {
                        this.selected_pack = Some(pack);
                    }
                }
                if let Some(pack) = this.selected_pack.clone() {
                    ui.add_space(8.0);
                    ui.separator();
                    ui.add_space(5.0);
                    ui.label(
                        RichText::new(format!("METHODS IN {pack}"))
                            .size(10.0)
                            .strong()
                            .color(MUTED),
                    );
                    for macro_name in MacroVault::list_macros(&pack) {
                        ui.label(RichText::new(macro_name).color(TEXT));
                    }
                    let confirmation = this.pending_pack_delete.as_deref() == Some(pack.as_str());
                    if ui
                        .button(
                            RichText::new(if confirmation {
                                "CONFIRM DELETE PACK"
                            } else {
                                "DELETE PACK"
                            })
                            .size(10.0)
                            .color(Color32::from_rgb(255, 140, 150)),
                        )
                        .clicked()
                    {
                        if confirmation {
                            this.vault_status = match MacroVault::delete_pack(&pack) {
                                Ok(files) => {
                                    this.mark_device_changed();
                                    format!("Removed {} vault file(s).", files.len())
                                }
                                Err(error) => error,
                            };
                            this.selected_pack = None;
                            this.pending_pack_delete = None;
                        } else {
                            this.pending_pack_delete = Some(pack);
                            this.vault_status = "Click DELETE PACK again to confirm.".to_string();
                        }
                    }
                }
                if !this.vault_status.is_empty() {
                    ui.add_space(7.0);
                    ui.label(RichText::new(&this.vault_status).size(11.0).color(MUTED));
                }
            },
            self,
        );
    }

    fn render_presets_page(&mut self, ui: &mut egui::Ui) {
        render_panel_card(
            ui,
            "RUST LOADOUTS",
            "Named combinations of an existing weapon profile and every compatible module. Global sensitivity, ADS and FOV stay outside loadouts.",
            0.0,
            |ui, this| {
                ui.columns(2, |columns| {
                    columns[0].label(RichText::new("CUSTOM LOADOUTS").size(10.0).strong().color(MUTED));
                    for (name, loadout) in LoadoutStore::list() {
                        if columns[0].selectable_label(this.loadout_draft.name == name, &name).clicked() {
                            this.loadout_draft = loadout;
                            this.loadout_status = format!("Loaded {name}.");
                            this.pending_loadout_delete = None;
                        }
                    }
                    columns[0].add_space(8.0);
                    columns[0].label(RichText::new("BASE PROFILES ALSO REMAIN IN RUST").size(10.0).color(MUTED));
                    columns[1].label(RichText::new("LOADOUT DETAILS").size(10.0).strong().color(MUTED));
                    columns[1].horizontal(|ui| { ui.label("Name"); ui.text_edit_singleline(&mut this.loadout_draft.name); });
                    columns[1].horizontal(|ui| {
                        ui.label("Base weapon");
                        egui::ComboBox::from_id_source("loadout_base_profile")
                            .selected_text(&this.loadout_draft.base_profile)
                            .show_ui(ui, |ui| {
                                for id in this.profile_engine.profile_ids() {
                                    ui.selectable_value(&mut this.loadout_draft.base_profile, id.clone(), id);
                                }
                            });
                    });
                    let availability = this.profile_engine.module_availability(&this.loadout_draft.base_profile);
                    if let Some(availability) = availability {
                        if !availability.sights.iter().any(|value| value.eq_ignore_ascii_case(&this.loadout_draft.sight)) {
                            this.loadout_draft.sight = availability.sights.first().copied().unwrap_or("None").to_string();
                        }
                        if !availability.muzzles.iter().any(|value| value.eq_ignore_ascii_case(&this.loadout_draft.muzzle)) {
                            this.loadout_draft.muzzle = availability.muzzles.first().copied().unwrap_or("None").to_string();
                        }
                        if !availability.burst { this.loadout_draft.burst = false; }
                        if !availability.gas { this.loadout_draft.gas = false; }
                        if !availability.extended_mags { this.loadout_draft.extended_mags = false; }
                        if !this.profile_engine.profile(&this.loadout_draft.base_profile).is_some_and(|profile| profile.semi_auto) {
                            this.loadout_draft.auto_clicker = false;
                        }
                        if this.loadout_draft.burst && this.loadout_draft.gas { this.loadout_draft.gas = false; }
                        columns[1].horizontal(|ui| {
                            ui.label("Sight");
                            egui::ComboBox::from_id_source("loadout_sight")
                                .selected_text(&this.loadout_draft.sight)
                                .show_ui(ui, |ui| { for option in &availability.sights { ui.selectable_value(&mut this.loadout_draft.sight, option.to_string(), *option); } });
                        });
                        columns[1].horizontal(|ui| {
                            ui.label("Muzzle");
                            egui::ComboBox::from_id_source("loadout_muzzle")
                                .selected_text(&this.loadout_draft.muzzle)
                                .show_ui(ui, |ui| { for option in &availability.muzzles { ui.selectable_value(&mut this.loadout_draft.muzzle, option.to_string(), *option); } });
                        });
                        if availability.burst && this.loadout_draft.base_profile != "PROTOTYPE 17" {
                            columns[1].checkbox(&mut this.loadout_draft.burst, "Burst module");
                        }
                        if availability.gas {
                            let before = this.loadout_draft.gas;
                            if columns[1].checkbox(&mut this.loadout_draft.gas, "Gas compression").changed() && this.loadout_draft.gas { this.loadout_draft.burst = false; }
                            if before != this.loadout_draft.gas && this.loadout_draft.gas { this.loadout_draft.burst = false; }
                        }
                        if availability.extended_mags { columns[1].checkbox(&mut this.loadout_draft.extended_mags, "Extended magazine"); }
                        if this.profile_engine.profile(&this.loadout_draft.base_profile).is_some_and(|profile| profile.semi_auto) {
                            columns[1].checkbox(&mut this.loadout_draft.auto_clicker, "Human-like auto clicker");
                        }
                        if this.loadout_draft.base_profile.eq_ignore_ascii_case("PROTOTYPE 17") {
                            columns[1].horizontal(|ui| {
                                ui.label("Fire mode");
                                egui::ComboBox::from_id_source("loadout_fire_mode").selected_text(&this.loadout_draft.fire_mode).show_ui(ui, |ui| {
                                    for mode in ["Burst (3)", "Semi-auto"] { ui.selectable_value(&mut this.loadout_draft.fire_mode, mode.to_string(), mode); }
                                });
                            });
                            this.loadout_draft.burst = this.loadout_draft.fire_mode == "Burst (3)";
                        }
                    }
                    columns[1].horizontal(|ui| {
                        ui.label("Hip-fire scale");
                        ui.add(egui::DragValue::new(&mut this.loadout_draft.hipfire_multiplier).range(0.1..=3.0).speed(0.01));
                    });
                    columns[1].horizontal(|ui| {
                        ui.label("Burst queue delay");
                        ui.add(egui::DragValue::new(&mut this.loadout_draft.burst_delay_multiplier).range(0.5..=10.0).speed(0.05));
                    });
                    if columns[1].button(RichText::new("SAVE LOADOUT").size(11.0).strong().color(ACCENT_BRIGHT)).clicked() {
                        this.loadout_status = match LoadoutStore::save(this.loadout_draft.clone()) {
                            Ok(()) => { this.mark_device_changed(); "Loadout saved.".to_string() }
                            Err(error) => error,
                        };
                    }
                    if columns[1].button("APPLY LOADOUT").clicked() {
                        this.apply_rust_loadout(this.loadout_draft.clone());
                        this.loadout_status = format!("Applied {}.", this.loadout_draft.name);
                    }
                    let confirm = this.pending_loadout_delete.as_deref() == Some(this.loadout_draft.name.as_str());
                    if columns[1].button(RichText::new(if confirm { "CONFIRM DELETE" } else { "DELETE LOADOUT" }).size(10.0).color(Color32::from_rgb(255, 140, 150))).clicked() {
                        if confirm {
                            this.loadout_status = if LoadoutStore::delete(&this.loadout_draft.name) { this.mark_device_changed(); "Loadout deleted.".to_string() } else { "Loadout was not found.".to_string() };
                            this.pending_loadout_delete = None;
                        } else {
                            this.pending_loadout_delete = Some(this.loadout_draft.name.clone());
                            this.loadout_status = "Click DELETE LOADOUT again to confirm.".to_string();
                        }
                    }
                });
                if !this.loadout_status.is_empty() { ui.add_space(8.0); ui.label(RichText::new(&this.loadout_status).size(11.0).color(MUTED)); }
            },
            self,
        );
    }

    fn render_firmware_page(&mut self, ui: &mut egui::Ui) {
        render_panel_card(
            ui,
            "PROFILE FIRMWARE",
            "The controller-owned PMFW package defines profiles, vectors, and module capabilities.",
            0.0,
            |ui, this| {
                ui.label(
                    RichText::new(if this.profile_engine.is_loaded() {
                        "PMFW package loaded"
                    } else {
                        "No PMFW package loaded"
                    })
                    .size(12.0)
                    .strong()
                    .color(TEXT),
                );
                ui.add_space(5.0);
                ui.label(RichText::new(&this.profile_status).size(11.0).color(MUTED));
                ui.add_space(9.0);
                if ui
                    .button(
                        RichText::new("IMPORT .PMFW")
                            .size(11.0)
                            .strong()
                            .color(ACCENT_BRIGHT),
                    )
                    .clicked()
                {
                    if let Some(path) = rfd::FileDialog::new()
                        .add_filter("Profile firmware", &["pmfw"])
                        .pick_file()
                    {
                        match std::fs::read(&path)
                            .map_err(|error| error.to_string())
                            .and_then(|bytes| {
                                let engine = ProfileEngine::from_bytes(&bytes)?;
                                if this.connected {
                                    this.bus.lock().save_profile_firmware(&bytes)?;
                                }
                                Ok((engine, bytes))
                            }) {
                            Ok((engine, bytes)) => {
                                this.rust_profile_firmware_cache = Some(bytes.clone());
                                this.install_profile_engine(engine);
                                this.profile_status =
                                    format!("Validated and uploaded PMFW ({} bytes).", bytes.len());
                            }
                            Err(error) => {
                                this.profile_status = format!("PMFW import failed: {error}")
                            }
                        }
                    }
                }
            },
            self,
        );
    }

    fn render_header(&mut self, ui: &mut egui::Ui) {
        Frame::default()
            .fill(SURFACE)
            .stroke(Stroke::new(1.0, BORDER))
            .rounding(Rounding::same(7.0))
            .inner_margin(Margin::symmetric(15.0, 13.0))
            .show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.label(
                            RichText::new("PERIPH MANAGER")
                                .size(22.0)
                                .strong()
                                .color(TEXT),
                        );
                        ui.label(
                            RichText::new("DEVICE CONTROL PANEL")
                                .size(10.0)
                                .strong()
                                .color(ACCENT_BRIGHT),
                        );
                    });
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        render_status_pill(
                            ui,
                            if self.connected {
                                "LINK ACTIVE"
                            } else {
                                "LINK OFFLINE"
                            },
                            self.connected,
                        );
                    });
                });
            });
    }

    fn render_connection(&mut self, ui: &mut egui::Ui) {
        ui.label(
            RichText::new("SERIAL INTERFACE")
                .size(10.0)
                .strong()
                .color(MUTED),
        );
        ui.add_space(2.0);

        let mut current_port = self.state.lock().target_port.clone();
        ui.horizontal(|ui| {
            ui.add_enabled_ui(!self.connected && !self.disconnect_requested, |ui| {
                egui::ComboBox::from_id_source("com_dropdown")
                    .selected_text(RichText::new(&current_port).color(TEXT))
                    .width(155.0)
                    .show_ui(ui, |ui| {
                        for port in &self.detected_ports {
                            ui.selectable_value(&mut current_port, port.clone(), port);
                        }
                    });

                if ui
                    .button(RichText::new("RESCAN").size(11.0).color(ACCENT_BRIGHT))
                    .clicked()
                {
                    self.detected_ports = BusInterface::scan_controllers();
                }
            });
        });

        self.state.lock().target_port = current_port.clone();
        ui.add_space(10.0);

        let button = if self.disconnect_requested {
            egui::Button::new(
                RichText::new("DISCONNECTING…")
                    .strong()
                    .size(12.0)
                    .color(MUTED),
            )
            .fill(Color32::from_rgb(45, 35, 40))
        } else if self.connection_receiver.is_some() {
            egui::Button::new(
                RichText::new("CONNECTING…")
                    .strong()
                    .size(12.0)
                    .color(MUTED),
            )
            .fill(SURFACE_RAISED)
        } else if self.connected {
            egui::Button::new(
                RichText::new("DISCONNECT DEVICE")
                    .strong()
                    .size(12.0)
                    .color(TEXT),
            )
            .fill(Color32::from_rgb(65, 35, 46))
        } else {
            egui::Button::new(
                RichText::new("CONNECT DEVICE")
                    .strong()
                    .size(12.0)
                    .color(Color32::from_rgb(7, 24, 18)),
            )
            .fill(Color32::from_rgb(50, 190, 144))
        }
        .min_size(Vec2::new(ui.available_width(), 34.0));

        if ui
            .add_enabled(
                !self.disconnect_requested && self.connection_receiver.is_none(),
                button,
            )
            .clicked()
        {
            if self.connected {
                self.request_disconnect();
            } else {
                self.request_connect(current_port.clone());
            }
        }

        ui.add_space(11.0);
        ui.separator();
        ui.add_space(7.0);
        ui.label(
            RichText::new("CONNECTION STATUS")
                .size(10.0)
                .strong()
                .color(MUTED),
        );
        let log_box_height = 42.0;
        ui.allocate_ui(Vec2::new(ui.available_width(), log_box_height), |box_ui| {
            let scroll_output = egui::ScrollArea::vertical()
                .id_source("connection_status_log")
                .min_scrolled_height(0.0)
                .max_height(log_box_height)
                .auto_shrink([false, false])
                .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
                .enable_scrolling(false)
                .vertical_scroll_offset(self.connection_log_scroll_offset)
                .show(box_ui, |log_ui| {
                    log_ui.label(
                        RichText::new(&self.log_status)
                            .size(11.5)
                            .color(if self.connected { ACCENT_BRIGHT } else { MUTED }),
                    );
                    log_ui.label(
                        RichText::new(self.device_sync.status())
                            .size(9.5)
                            .color(MUTED),
                    );
                });
            render_external_scrollbar(
                box_ui,
                scroll_output.inner_rect,
                scroll_output.content_size.y,
                &mut self.connection_log_scroll_offset,
                &mut self.connection_log_scroll_drag_grab,
                egui::Id::new("connection_log_external_scrollbar"),
            );
        });
    }

    fn render_device_sync_modal(&mut self, ctx: &egui::Context) {
        let progress = self.device_sync.progress();
        if !self.device_sync.blocks_interaction() {
            return;
        }

        let mut close_error = false;
        let screen_rect = ctx.screen_rect();
        egui::Area::new(egui::Id::new("device_sync_modal"))
            .order(egui::Order::Foreground)
            .fixed_pos(screen_rect.min)
            .interactable(true)
            .show(ctx, |ui| {
                ui.set_min_size(screen_rect.size());
                let backdrop = ui.max_rect();
                ui.painter()
                    .rect_filled(backdrop, 0.0, Color32::from_black_alpha(188));
                ui.allocate_rect(backdrop, egui::Sense::click());

                let modal_rect =
                    egui::Rect::from_center_size(backdrop.center(), Vec2::new(342.0, 164.0));
                ui.allocate_ui_at_rect(modal_rect, |modal_ui| {
                    Frame::default()
                        .fill(SURFACE)
                        .stroke(Stroke::new(1.0, sync_modal_accent(&progress)))
                        .rounding(Rounding::same(8.0))
                        .inner_margin(Margin::symmetric(18.0, 16.0))
                        .show(modal_ui, |modal_ui| {
                            modal_ui.set_width(modal_rect.width() - 36.0);
                            modal_ui.label(
                                RichText::new(sync_modal_title(&progress))
                                    .size(12.0)
                                    .strong()
                                    .color(sync_modal_accent(&progress)),
                            );
                            modal_ui.add_space(6.0);
                            modal_ui.label(
                                RichText::new(sync_modal_message(&progress))
                                    .size(12.0)
                                    .color(TEXT),
                            );
                            modal_ui.add_space(13.0);
                            let transfer_text = sync_modal_detail(&progress);
                            let progress_value = progress.fraction().unwrap_or(0.2);
                            modal_ui.add(
                                egui::ProgressBar::new(progress_value)
                                    .animate(progress.fraction().is_none())
                                    .fill(sync_modal_accent(&progress))
                                    .desired_height(10.0)
                                    .text(RichText::new(transfer_text).size(10.0).color(TEXT)),
                            );
                            if progress.stage == SyncStage::Error {
                                modal_ui.add_space(12.0);
                                if modal_ui
                                    .add_sized(
                                        [modal_ui.available_width(), 28.0],
                                        egui::Button::new(
                                            RichText::new("CLOSE")
                                                .size(10.0)
                                                .strong()
                                                .color(ACCENT_BRIGHT),
                                        ),
                                    )
                                    .clicked()
                                {
                                    close_error = true;
                                }
                            }
                        });
                });
            });
        if close_error {
            self.device_sync.close_error();
        }
    }

    fn render_context_change_modal(&mut self, ctx: &egui::Context) {
        let Some(request) = self.context_selection.in_flight_target() else {
            return;
        };
        let queued_request = self.context_selection.latest_target();
        let progress = self.context_progress.lock().clone();
        let screen_rect = ctx.screen_rect();
        let (title, message) = match request {
            ContextRequest::Game(game) => (
                "SWITCHING CONTROLLER CONTEXT",
                format!("Loading {} settings from the controller.", game.as_wire()),
            ),
            ContextRequest::InputMode(mode) => (
                "SWITCHING INPUT MODE",
                format!("Applying {} output mode on the controller.", mode.as_wire()),
            ),
        };
        egui::Area::new(egui::Id::new("context_change_modal"))
            .order(egui::Order::Foreground)
            .fixed_pos(screen_rect.min)
            .interactable(true)
            .show(ctx, |ui| {
                ui.set_min_size(screen_rect.size());
                let backdrop = ui.max_rect();
                ui.painter()
                    .rect_filled(backdrop, 0.0, Color32::from_black_alpha(188));
                ui.allocate_rect(backdrop, egui::Sense::click());
                let modal_height = if matches!(request, ContextRequest::Game(_)) {
                    196.0
                } else {
                    144.0
                };
                let modal_rect =
                    egui::Rect::from_center_size(backdrop.center(), Vec2::new(342.0, modal_height));
                ui.allocate_ui_at_rect(modal_rect, |modal_ui| {
                    Frame::default()
                        .fill(SURFACE)
                        .stroke(Stroke::new(1.0, ACCENT_BRIGHT))
                        .rounding(Rounding::same(8.0))
                        .inner_margin(Margin::symmetric(18.0, 16.0))
                        .show(modal_ui, |modal_ui| {
                            modal_ui.set_width(modal_rect.width() - 36.0);
                            modal_ui.label(
                                RichText::new(title)
                                    .size(12.0)
                                    .strong()
                                    .color(ACCENT_BRIGHT),
                            );
                            modal_ui.add_space(7.0);
                            modal_ui.label(RichText::new(message).size(12.0).color(TEXT));
                            modal_ui.add_space(14.0);
                            let progress_label = progress
                                .fraction()
                                .map(|fraction| format!("{}%", (fraction * 100.0).round() as u32))
                                .unwrap_or_else(|| "Working…".to_string());
                            modal_ui.label(RichText::new(progress_label).size(10.0).color(MUTED));
                            modal_ui.add(
                                egui::ProgressBar::new(
                                    progress.fraction().unwrap_or(0.0).clamp(0.0, 1.0),
                                )
                                .animate(progress.fraction().is_none())
                                .fill(ACCENT_BRIGHT)
                                .desired_height(10.0)
                                .text(RichText::new("Please wait…").size(10.0).color(TEXT)),
                            );
                            if matches!(request, ContextRequest::Game(_)) {
                                modal_ui.add_space(10.0);
                                modal_ui.horizontal(|modal_ui| {
                                    for game in supported_games() {
                                        let queued =
                                            queued_request == Some(ContextRequest::Game(*game));
                                        let label = if queued {
                                            format!("{} (QUEUED)", game.as_wire())
                                        } else {
                                            game.as_wire().to_string()
                                        };
                                        if modal_ui.button(label).clicked() {
                                            self.request_context_change(ContextRequest::Game(
                                                *game,
                                            ));
                                        }
                                    }
                                });
                            }
                        });
                });
            });
    }

    fn render_profiles(&mut self, ui: &mut egui::Ui) {
        if self.profile_engine.is_loaded() {
            self.render_profile_firmware_profiles(ui);
            return;
        }
        ui.add_space(18.0);
        ui.vertical_centered(|ui| {
            ui.label(
                RichText::new("NO PMFW PROFILE PACKAGE")
                    .size(11.0)
                    .strong()
                    .color(MUTED),
            );
            ui.add_space(6.0);
            ui.label(
                RichText::new("Connect the controller or import a validated .pmfw package.")
                    .size(11.0)
                    .color(MUTED),
            );
            ui.add_space(10.0);
            if ui
                .button(
                    RichText::new("OPEN PROFILE FIRMWARE")
                        .size(11.0)
                        .strong()
                        .color(ACCENT_BRIGHT),
                )
                .clicked()
            {
                self.page = DashboardPage::Firmware;
            }
        });
    }

    fn render_profile_firmware_profiles(&mut self, ui: &mut egui::Ui) {
        ui.label(
            RichText::new("CONTROLLER PMFW PROFILES")
                .size(10.0)
                .strong()
                .color(ACCENT_BRIGHT),
        );
        ui.add_space(4.0);
        let profile_hint = if self.binding_message.is_empty() {
            "Profiles supplied by the validated controller package are available below."
        } else {
            self.binding_message.as_str()
        };
        ui.label(RichText::new(profile_hint).size(10.5).color(
            if self.binding_message.is_empty() {
                MUTED
            } else {
                ACCENT_BRIGHT
            },
        ));
        ui.add_space(5.0);

        let available_profiles = self.profile_engine.profile_ids();
        let available_refs = available_profiles
            .iter()
            .map(String::as_str)
            .collect::<Vec<_>>();
        let weapons = self.saved_control.ordered_profiles(&available_refs);
        self.profile_tile_positions
            .retain(|profile, _| weapons.contains(profile));
        let mut selected_profile = None;
        let pointer_released = ui.input(|input| input.pointer.any_released());
        let mut profile_tile_width = None;
        let row_count = (weapons.len() + PROFILE_GRID_COLUMNS - 1) / PROFILE_GRID_COLUMNS;
        let grid_height = if row_count == 0 {
            0.0
        } else {
            row_count as f32 * PROFILE_TILE_HEIGHT
                + row_count.saturating_sub(1) as f32 * PROFILE_TILE_GAP
        };
        let max_scroll_offset = (grid_height - PROFILE_SCROLL_VIEWPORT_HEIGHT).max(0.0);
        self.profile_scroll_offset = self.profile_scroll_offset.clamp(0.0, max_scroll_offset);
        let scroll_output = egui::ScrollArea::vertical()
                .id_source("profile_library_scroll")
                .max_height(PROFILE_SCROLL_VIEWPORT_HEIGHT)
                .auto_shrink([false, false])
                .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
                .enable_scrolling(false)
                .vertical_scroll_offset(self.profile_scroll_offset)
                .show(ui, |grid_ui| {
                let grid_width = grid_ui.available_width();
                let tile_width = ((grid_width - PROFILE_TILE_GAP * (PROFILE_GRID_COLUMNS - 1) as f32)
                    / PROFILE_GRID_COLUMNS as f32)
                    .max(0.0);
                profile_tile_width = Some(tile_width);
                let (grid_rect, _) = grid_ui.allocate_exact_size(
                    Vec2::new(grid_width, grid_height),
                    egui::Sense::hover(),
                );

                if let Some(drag) = self.profile_drag.as_mut() {
                    if let Some(pointer) = grid_ui.input(|input| input.pointer.hover_pos()) {
                        drag.insertion_index = profile_grid_insertion_index(
                            grid_rect,
                            tile_width,
                            pointer,
                            weapons.len(),
                        );
                    }
                    grid_ui.ctx().request_repaint();
                }

                let drag_snapshot = self.profile_drag.clone();
                let preview_order = preview_profile_order(
                    &weapons,
                    drag_snapshot
                        .as_ref()
                        .map(|drag| (drag.profile.as_str(), drag.insertion_index)),
                );

                for (index, weapon) in preview_order.iter().enumerate() {
                    let target_rect = profile_grid_slot_rect(grid_rect, tile_width, index);
                    let is_dragged = drag_snapshot
                        .as_ref()
                        .is_some_and(|drag| drag.profile == *weapon);
                    if is_dragged {
                        let intensity = grid_ui.ctx().animate_bool_with_time(
                            egui::Id::new(("profile_drop_slot", weapon)),
                            true,
                            0.12,
                        );
                        grid_ui.painter().rect_filled(
                            target_rect,
                            Rounding::same(5.0),
                            Color32::from_rgba_unmultiplied(29, 83, 143, (42.0 + intensity * 42.0) as u8),
                        );
                        grid_ui.painter().rect_stroke(
                            target_rect,
                            Rounding::same(5.0),
                            Stroke::new(1.0, Color32::from_rgba_unmultiplied(78, 163, 255, 180)),
                        );
                        continue;
                    }

                    let visual_min = if drag_snapshot.is_some() {
                        let previous = self
                            .profile_tile_positions
                            .get(weapon)
                            .copied()
                            .unwrap_or(target_rect.min);
                        let visual_min = previous + (target_rect.min - previous) * 0.34;
                        if (target_rect.min - visual_min).length_sq() > 0.04 {
                            grid_ui.ctx().request_repaint();
                        }
                        self.profile_tile_positions.insert(weapon.clone(), visual_min);
                        visual_min
                    } else {
                        self.profile_tile_positions.insert(weapon.clone(), target_rect.min);
                        target_rect.min
                    };
                    let visual_rect = egui::Rect::from_min_size(visual_min, target_rect.size());
                    let selected = self.selected_profile == *weapon;
                    let binding = self
                        .saved_control
                        .weapons
                        .get(weapon)
                        .cloned()
                        .unwrap_or_default()
                        .activation_bind;
                    let display_name = self.saved_control.profile_label(weapon).to_string();
                    let capturing = matches!(self.binding_capture.as_ref(), Some(BindCaptureTarget::Profile(profile)) if profile == weapon);
                    let events = grid_ui
                        .allocate_ui_at_rect(visual_rect, |tile_ui| {
                            render_profile_tile(
                                tile_ui,
                                weapon,
                                &display_name,
                                &binding,
                                selected,
                                capturing,
                            )
                        })
                        .inner;

                    if events.begin_bind_capture {
                        self.start_bind_capture(BindCaptureTarget::Profile(weapon.clone()));
                    } else if events.clear_bind {
                        let _ = self.saved_control.assign_bind(weapon, "Unbound");
                        self.persist_hot_control_state();
                        self.binding_message = format!("{weapon}: unbound");
                    } else {
                        if events.rename {
                            self.rename_dialog_profile = Some(weapon.clone());
                            self.rename_dialog_draft = self.saved_control.profile_label(weapon).to_string();
                            self.rename_dialog_anchor = Some(visual_rect.min);
                        }
                        if events.select {
                            selected_profile = Some(weapon.clone());
                        }
                        if events.start_drag && self.profile_drag.is_none() {
                            let pointer_offset = grid_ui
                                .input(|input| input.pointer.hover_pos())
                                .map(|pointer| pointer - visual_rect.min)
                                .unwrap_or(Vec2::new(12.0, 12.0));
                            self.profile_drag = Some(ProfileDragState {
                                profile: weapon.clone(),
                                insertion_index: index,
                                pointer_offset,
                            });
                            grid_ui.ctx().request_repaint();
                        }
                    }
                }
            });
        self.render_profile_library_scrollbar(ui, scroll_output.inner_rect, grid_height);

        // Custom loadouts are shown in the same Rust profile panel as the
        // firmware profiles. They still resolve to the existing base profile
        // when applied, so no duplicate recoil table is created.
        if !LoadoutStore::list().is_empty() {
            ui.add_space(6.0);
            ui.label(RichText::new("CUSTOM LOADOUTS").size(10.0).strong().color(ACCENT_BRIGHT));
            ui.horizontal_wrapped(|row| {
                for (name, loadout) in LoadoutStore::list() {
                    let selected = self.rust_loadout_matches_active(&loadout);
                    if row.add(egui::Button::new(RichText::new(&name).size(10.0)).fill(if selected { Color32::from_rgb(25, 57, 104) } else { SURFACE_RAISED })).clicked() {
                        self.apply_rust_loadout(loadout);
                    }
                }
            });
        }

        if !pointer_released {
            if let (Some(drag), Some(tile_width), Some(pointer)) = (
                self.profile_drag.clone(),
                profile_tile_width,
                ui.ctx().pointer_hover_pos(),
            ) {
                let display_name = self.saved_control.profile_label(&drag.profile).to_string();
                let binding = self
                    .saved_control
                    .weapons
                    .get(&drag.profile)
                    .cloned()
                    .unwrap_or_default()
                    .activation_bind;
                egui::Area::new(egui::Id::new((
                    "profile_drag_preview",
                    drag.profile.as_str(),
                )))
                .order(egui::Order::Foreground)
                .fixed_pos(pointer - drag.pointer_offset)
                .interactable(false)
                .show(ui.ctx(), |drag_ui| {
                    render_profile_drag_preview(drag_ui, tile_width, &display_name, &binding);
                });
            }
        }

        if pointer_released {
            if let Some(drag) = self.profile_drag.take() {
                self.saved_control.profile_order = preview_profile_order(
                    &weapons,
                    Some((drag.profile.as_str(), drag.insertion_index)),
                );
                self.persist_control_state();
                self.binding_message = format!("{} moved in the profile cycle", drag.profile);
            }
        }
        if let Some(profile) = selected_profile {
            self.select_profile(&profile);
        }
        self.render_rename_profile_dialog(ui.ctx());
    }

    fn render_profile_library_scrollbar(
        &mut self,
        ui: &mut egui::Ui,
        viewport_rect: egui::Rect,
        content_height: f32,
    ) {
        render_external_scrollbar(
            ui,
            viewport_rect,
            content_height,
            &mut self.profile_scroll_offset,
            &mut self.profile_scroll_drag_grab,
            egui::Id::new("profile_library_external_scrollbar"),
        );
    }

    fn render_rename_profile_dialog(&mut self, ctx: &egui::Context) {
        let Some(profile) = self.rename_dialog_profile.clone() else {
            return;
        };
        let mut save = false;
        let mut cancel = false;
        let anchor = self.rename_dialog_anchor.unwrap_or(egui::pos2(24.0, 24.0));
        egui::Area::new(egui::Id::new("rename_profile_popup"))
            .order(egui::Order::Foreground)
            .fixed_pos(anchor)
            .show(ctx, |area_ui| {
                Frame::default()
                    .fill(Color32::from_rgb(14, 28, 47))
                    .stroke(Stroke::new(1.0, ACCENT_BRIGHT))
                    .rounding(Rounding::same(5.0))
                    .inner_margin(Margin::same(8.0))
                    .show(area_ui, |popup_ui| {
                        popup_ui.set_width(144.0);
                        popup_ui.label(
                            RichText::new("RENAME PROFILE")
                                .size(10.0)
                                .strong()
                                .color(ACCENT_BRIGHT),
                        );
                        popup_ui.add_space(5.0);
                        let edit_response = popup_ui.add(
                            egui::TextEdit::singleline(&mut self.rename_dialog_draft)
                                .desired_width(popup_ui.available_width()),
                        );
                        if edit_response.lost_focus()
                            && popup_ui.input(|input| input.key_pressed(egui::Key::Enter))
                        {
                            save = true;
                        }
                        popup_ui.add_space(7.0);
                        popup_ui.horizontal(|button_ui| {
                            if button_ui
                                .add(egui::Button::new(
                                    RichText::new("SAVE")
                                        .size(10.0)
                                        .strong()
                                        .color(ACCENT_BRIGHT),
                                ))
                                .clicked()
                            {
                                save = true;
                            }
                            if button_ui
                                .add(egui::Button::new(
                                    RichText::new("CANCEL").size(10.0).color(MUTED),
                                ))
                                .clicked()
                            {
                                cancel = true;
                            }
                        });
                    });
            });
        if save {
            self.saved_control
                .rename_profile(&profile, &self.rename_dialog_draft);
            self.persist_control_state();
            self.binding_message = format!("{profile} renamed");
        }
        if save || cancel || ctx.input(|input| input.key_pressed(egui::Key::Escape)) {
            self.rename_dialog_profile = None;
            self.rename_dialog_draft.clear();
            self.rename_dialog_anchor = None;
        }
    }

    fn handle_bind_capture(&mut self, ctx: &egui::Context) {
        let Some(target) = self.binding_capture.clone() else {
            return;
        };
        if matches!(target, BindCaptureTarget::Gamepad(_)) {
            return;
        }
        if let Some(error) = EventDispatcher::take_capture_error() {
            self.binding_capture = None;
            self.binding_message = format!("Binding capture failed: {error}");
            ctx.request_repaint();
            return;
        }
        let captured = EventDispatcher::take_captured_bind();
        let Some(bind) = captured else {
            return;
        };
        self.binding_capture = None;
        ctx.request_repaint();
        match target {
            BindCaptureTarget::Profile(weapon) => {
                match self.saved_control.assign_bind(&weapon, &bind) {
                    Ok(()) => {
                        self.persist_hot_control_state();
                        self.binding_message = format!("{weapon}: {bind}");
                    }
                    Err(error) => self.binding_message = error,
                }
            }
            BindCaptureTarget::Crouch => {
                self.saved_control.set_crouch_bind(&bind);
                self.persist_hot_control_state();
                self.binding_message = format!("Crouch: {bind}");
            }
            BindCaptureTarget::ProfileCycle => {
                self.saved_control.control.profile_cycle_bind = bind.clone();
                self.persist_hot_control_state();
                self.binding_message = format!("Profile cycle: {bind} + wheel");
            }
            BindCaptureTarget::MacroToggle => {
                self.saved_control.control.macro_toggle_bind = bind.clone();
                self.persist_hot_control_state();
                self.binding_message = format!("Execution pause: {bind}");
            }
            BindCaptureTarget::Ads => {
                self.saved_control.control.ads_bind = bind.clone();
                self.persist_hot_control_state();
                self.binding_message = format!("Aim bind: {bind}");
            }
            BindCaptureTarget::GamepadUsbToggle => {
                let bind = app_state::normalize_bind(&bind);
                self.gamepad_usb_toggle_bind = bind.clone();
                self.device_sync.queue_hot_parameter_for_key(
                    if self.active_game == GameId::Apex {
                        ProtocolContext::Secondary
                    } else {
                        ProtocolContext::Primary
                    },
                    "gamepad_usb_toggle_bind",
                    bind.clone(),
                    self.connected,
                );
                self.binding_message = format!("Physical controller toggle: {bind}");
            }
            BindCaptureTarget::Apex(field_id) => {
                let bind = app_state::normalize_bind(&bind);
                let target = match field_id {
                    12 => Some(&mut self.apex_settings.x1_bind),
                    13 => Some(&mut self.apex_settings.x2_bind),
                    14 => Some(&mut self.apex_settings.caps_bind),
                    15 => Some(&mut self.apex_settings.scroll_bind),
                    16 => Some(&mut self.apex_settings.shift_bind),
                    17 => Some(&mut self.apex_settings.e_bind),
                    18 => Some(&mut self.apex_settings.space_bind),
                    19 => Some(&mut self.apex_settings.w_bind),
                    20 => Some(&mut self.apex_settings.wheel_up_bind),
                    _ => None,
                };
                if let Some(target) = target {
                    *target = bind.clone();
                    self.apex_settings.sanitize();
                    self.request_apex_parameter(field_id, bind.clone());
                    self.binding_message = format!("{field_id}: {bind}");
                }
            }
            BindCaptureTarget::Gamepad(_) => unreachable!("handled by the gamepad event path"),
        }
    }

    fn dispatch_gamepad_action(&mut self, action: GamepadBinderAction) {
        match action {
            GamepadBinderAction::Close => {
                if matches!(self.binding_capture, Some(BindCaptureTarget::Gamepad(_))) {
                    self.binding_capture = None;
                    self.start_gamepad_worker(|interface| {
                        interface.cancel_bind_capture()?;
                        Ok(GamepadWorkerResult::Cancelled)
                    });
                }
            }
            GamepadBinderAction::CancelCapture => {
                self.binding_capture = None;
                self.start_gamepad_worker(|interface| {
                    interface.cancel_bind_capture()?;
                    Ok(GamepadWorkerResult::Cancelled)
                });
            }
            GamepadBinderAction::Refresh => {
                self.start_gamepad_worker(|interface| {
                    interface
                        .gamepad_mapping_snapshot()
                        .map(GamepadWorkerResult::Refreshed)
                });
            }
            GamepadBinderAction::BeginCapture { token, target } => {
                if !self.connected {
                    self.gamepad_binder
                        .reject_pending("Connect the controller before capturing an input.");
                    return;
                }
                self.binding_capture = Some(BindCaptureTarget::Gamepad(target));
                self.start_gamepad_worker(move |interface| {
                    interface.begin_gamepad_capture(token, target)?;
                    Ok(GamepadWorkerResult::CaptureArmed)
                });
            }
            GamepadBinderAction::Mutate(mutation) => {
                self.start_gamepad_worker(move |interface| {
                    interface.mutate_gamepad_mapping(mutation)?;
                    interface
                        .confirmed_gamepad_mapping()
                        .cloned()
                        .map(GamepadWorkerResult::Confirmed)
                        .ok_or_else(|| {
                            "Controller acknowledged a mapping without a confirmed snapshot."
                                .to_owned()
                        })
                });
            }
        }
    }

    fn start_gamepad_worker<F>(&mut self, operation: F)
    where
        F: FnOnce(&mut BusInterface) -> Result<GamepadWorkerResult, String> + Send + 'static,
    {
        if self.gamepad_worker_receiver.is_some() {
            self.gamepad_binder
                .reject_pending("Another controller mapping operation is still running.");
            return;
        }
        if !self.connected {
            self.gamepad_binder
                .reject_pending("Connect the controller to edit gamepad mappings.");
            return;
        }
        let bus = self.bus.clone();
        let (sender, receiver) = mpsc::channel();
        self.gamepad_worker_receiver = Some(receiver);
        std::thread::spawn(move || {
            let result = operation(&mut bus.lock());
            let _ = sender.send(result);
        });
    }

    fn poll_gamepad_worker(&mut self) {
        let Some(receiver) = self.gamepad_worker_receiver.as_ref() else {
            return;
        };
        let result = match receiver.try_recv() {
            Ok(result) => result,
            Err(TryRecvError::Empty) => return,
            Err(TryRecvError::Disconnected) => {
                Err("Controller mapping worker stopped unexpectedly.".to_owned())
            }
        };
        self.gamepad_worker_receiver = None;
        match result {
            Ok(
                GamepadWorkerResult::Refreshed(snapshot) | GamepadWorkerResult::Confirmed(snapshot),
            ) => {
                self.gamepad_binder.accept_confirmed(snapshot);
            }
            Ok(GamepadWorkerResult::CaptureArmed) => {
                self.binding_message =
                    "Press an input on the keyboard or mouse connected to ESP32-S3.".to_owned();
            }
            Ok(GamepadWorkerResult::Cancelled) => {
                self.binding_capture = None;
            }
            Err(error) => {
                if matches!(self.binding_capture, Some(BindCaptureTarget::Gamepad(_))) {
                    self.binding_capture = None;
                }
                if error.contains("in time") || error.contains("did not answer") {
                    self.gamepad_binder.mark_timeout(error.clone());
                } else {
                    self.gamepad_binder.reject_pending(error.clone());
                }
                self.console_log
                    .push(ConsoleSource::Sync, ConsoleKind::Error, error);
            }
        }
    }

    fn refresh_gamepad_binder_after_gap(&mut self) {
        if !self.gamepad_binder.is_open()
            || !self.gamepad_binder.is_fresh()
            || self.gamepad_worker_receiver.is_some()
        {
            return;
        }
        let refresh_required = self
            .bus
            .try_lock()
            .is_some_and(|interface| interface.gamepad_mapping_refresh_required());
        if refresh_required {
            let action = self.gamepad_binder.mark_event_gap();
            self.dispatch_gamepad_action(action);
        }
    }

    fn render_weapon_modules(&mut self, ui: &mut egui::Ui) {
        let viewport_height = ui.available_height().max(0.0);
        let scroll_output = egui::ScrollArea::vertical()
            .id_source("active_modules_scroll")
            .max_height(viewport_height)
            .auto_shrink([false, false])
            .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
            .enable_scrolling(false)
            .vertical_scroll_offset(self.active_modules_scroll_offset)
            .show(ui, |scroll_ui| {
                self.render_weapon_modules_content(scroll_ui)
            });
        render_external_scrollbar(
            ui,
            scroll_output.inner_rect,
            scroll_output.content_size.y,
            &mut self.active_modules_scroll_offset,
            &mut self.active_modules_scroll_drag_grab,
            egui::Id::new("active_modules_external_scrollbar"),
        );
    }

    fn render_weapon_modules_content(&mut self, ui: &mut egui::Ui) {
        if !self.profile_engine.is_loaded() {
            ui.label(
                RichText::new("Load the controller PMFW package to configure modules.")
                    .size(11.0)
                    .color(MUTED),
            );
            return;
        }
        let Some(availability) = self
            .profile_engine
            .module_availability(&self.selected_profile)
        else {
            return;
        };
        ui.label(
            RichText::new(&self.selected_profile)
                .size(15.0)
                .strong()
                .color(TEXT),
        );
        ui.add_space(5.0);
        let mut changed = false;
        let mut changed_fields = BTreeSet::new();
        let semi_auto = self
            .profile_engine
            .profile(&self.selected_profile)
            .is_some_and(|profile| profile.semi_auto);
        let prototype_17 = self.selected_profile.eq_ignore_ascii_case("PROTOTYPE 17");
        {
            let settings = self
                .saved_control
                .weapons
                .entry(self.selected_profile.clone())
                .or_insert_with(WeaponSettings::default);
            if !availability.sights.contains(&settings.sight.as_str()) {
                settings.sight = "None".to_string();
                changed = true;
                changed_fields.insert("sight");
            }
            // Migrate settings created by the older boolean-only UI into the
            // single controller-compatible muzzle selector.
            if !availability.muzzles.contains(&settings.muzzle.as_str()) {
                settings.muzzle = "None".to_string();
                changed = true;
                changed_fields.insert("muzzle");
            }
            if settings.muzzle == "None" {
                if settings.silencer && availability.silencer {
                    settings.muzzle = "Silencer".to_string();
                    changed = true;
                    changed_fields.insert("muzzle");
                } else if settings.muzzle_boost && availability.muzzle_boost {
                    settings.muzzle = "Muzzle Boost".to_string();
                    changed = true;
                    changed_fields.insert("muzzle");
                }
            }
            if !availability.silencer && settings.silencer {
                settings.silencer = false;
                changed = true;
                changed_fields.insert("muzzle");
            }
            if !availability.muzzle_boost && settings.muzzle_boost {
                settings.muzzle_boost = false;
                changed = true;
                changed_fields.insert("muzzle");
            }
            let selected_muzzle = settings.muzzle.clone();
            let next_silencer = selected_muzzle == "Silencer";
            let next_boost = selected_muzzle == "Muzzle Boost";
            if settings.silencer != next_silencer || settings.muzzle_boost != next_boost {
                settings.silencer = next_silencer;
                settings.muzzle_boost = next_boost;
                changed = true;
                changed_fields.insert("muzzle");
            }
            if !availability.burst && settings.burst {
                settings.burst = false;
                changed = true;
                changed_fields.insert("burst");
            }
            let bounded_burst_delay = settings.burst_delay_multiplier.clamp(0.5, 10.0);
            if (settings.burst_delay_multiplier - bounded_burst_delay).abs() > f32::EPSILON {
                settings.burst_delay_multiplier = bounded_burst_delay;
                changed = true;
                changed_fields.insert("burst_delay");
            }
            if !availability.gas && settings.gas {
                settings.gas = false;
                changed = true;
                changed_fields.insert("gas");
            }
            if !availability.extended_mags && settings.extended_mags {
                settings.extended_mags = false;
                changed = true;
                changed_fields.insert("extmag");
            }
            if prototype_17 {
                if !matches!(settings.fire_mode.as_str(), "Burst (3)" | "Semi-auto") {
                    settings.fire_mode = "Burst (3)".to_string();
                    changed = true;
                    changed_fields.insert("firemode");
                }
                // The explicit mode selector owns the burst-module bit. This
                // also migrates old saved states (which had no fire_mode) to
                // the currently working triple-shot default.
                let mode_burst = settings.fire_mode == "Burst (3)";
                if settings.burst != mode_burst {
                    settings.burst = mode_burst;
                    changed = true;
                    changed_fields.insert("burst");
                }
            }
            if settings.burst && settings.gas {
                // If a remote snapshot briefly contains both bits, keep Gas
                // as the winning selection. Local Burst/Gas handlers already
                // clear the opposite bit before queuing their hot update.
                settings.burst = false;
                changed = true;
                changed_fields.insert("burst");
            }
            if availability.sights.len() > 1 {
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), 32.0),
                    egui::Layout::left_to_right(egui::Align::Center),
                    |ui| {
                        ui.label(RichText::new("Sight").size(13.5).strong().color(TEXT));
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            let mut selection_changed = false;
                            egui::ComboBox::from_id_source("active_weapon_sight")
                                .width(128.0)
                                .selected_text(&settings.sight)
                                .show_ui(ui, |ui| {
                                    for sight in &availability.sights {
                                        selection_changed |= ui
                                            .selectable_value(
                                                &mut settings.sight,
                                                sight.to_string(),
                                                *sight,
                                            )
                                            .changed();
                                    }
                                })
                                .response;
                            let field_changed = selection_changed;
                            changed |= field_changed;
                            if field_changed {
                                changed_fields.insert("sight");
                            }
                        });
                    },
                );
            }
            if availability.muzzles.len() > 1 {
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), 32.0),
                    egui::Layout::left_to_right(egui::Align::Center),
                    |ui| {
                        ui.label(RichText::new("Muzzle").size(13.5).strong().color(TEXT));
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            let mut selection_changed = false;
                            egui::ComboBox::from_id_source("active_weapon_muzzle")
                                .width(128.0)
                                .selected_text(&settings.muzzle)
                                .show_ui(ui, |ui| {
                                    for muzzle in &availability.muzzles {
                                        selection_changed |= ui
                                            .selectable_value(
                                                &mut settings.muzzle,
                                                muzzle.to_string(),
                                                *muzzle,
                                            )
                                            .changed();
                                    }
                                })
                                .response;
                            let field_changed = selection_changed;
                            changed |= field_changed;
                            if field_changed {
                                changed_fields.insert("muzzle");
                            }
                        });
                    },
                );
            }
            if availability.burst && !prototype_17 {
                if ui
                    .checkbox(
                        &mut settings.burst,
                        RichText::new("Burst module")
                            .size(13.5)
                            .strong()
                            .color(TEXT),
                    )
                    .changed()
                {
                    changed = true;
                    changed_fields.insert("burst");
                    if settings.burst && settings.gas {
                        settings.gas = false;
                        changed_fields.insert("gas");
                    }
                }
            }
            if availability.burst ||
                (prototype_17 && settings.fire_mode == "Burst (3)") {
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), 32.0),
                    egui::Layout::left_to_right(egui::Align::Center),
                    |ui| {
                        ui.label(
                            RichText::new("Burst queue delay")
                                .size(13.5)
                                .strong()
                                .color(TEXT),
                        );
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            let field_changed = ui
                                .add_sized(
                                    [80.0, 32.0],
                                    egui::DragValue::new(&mut settings.burst_delay_multiplier)
                                        .range(0.5..=10.0)
                                        .speed(0.05)
                                        .fixed_decimals(2),
                                )
                                .changed();
                            changed |= field_changed;
                            if field_changed {
                                changed_fields.insert("burst_delay");
                            }
                        });
                    },
                );
            }
            if prototype_17 {
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), 32.0),
                    egui::Layout::left_to_right(egui::Align::Center),
                    |ui| {
                        ui.label(RichText::new("Fire mode").size(13.5).strong().color(TEXT));
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            let field_changed = egui::ComboBox::from_id_source("active_prototype17_fire_mode")
                                .width(128.0)
                                .selected_text(&settings.fire_mode)
                                .show_ui(ui, |ui| {
                                    let mut changed = false;
                                    for mode in ["Burst (3)", "Semi-auto"] {
                                        changed |= ui.selectable_value(
                                            &mut settings.fire_mode,
                                            mode.to_string(),
                                            mode,
                                        ).changed();
                                    }
                                    changed
                                })
                                .inner
                                .unwrap_or(false);
                            if field_changed {
                                let mode_burst = settings.fire_mode == "Burst (3)";
                                settings.burst = mode_burst;
                                changed_fields.insert("firemode");
                                changed_fields.insert("burst");
                                changed = true;
                            }
                        });
                    },
                );
            }
            if availability.gas {
                if ui
                    .checkbox(
                        &mut settings.gas,
                        RichText::new("Gas compression")
                            .size(13.5)
                            .strong()
                            .color(TEXT),
                    )
                    .changed()
                {
                    changed = true;
                    changed_fields.insert("gas");
                    if settings.gas && settings.burst {
                        settings.burst = false;
                        changed_fields.insert("burst");
                    }
                }
            }
            if availability.extended_mags {
                let field_changed = ui
                    .checkbox(
                        &mut settings.extended_mags,
                        RichText::new("Extended magazine")
                            .size(13.5)
                            .strong()
                            .color(TEXT),
                    )
                    .changed();
                changed |= field_changed;
                if field_changed {
                    changed_fields.insert("extmag");
                }
            }
            if semi_auto {
                let field_changed = ui
                    .checkbox(
                        &mut settings.auto_clicker,
                        RichText::new("Auto clicker")
                            .size(13.5)
                            .strong()
                            .color(TEXT),
                    )
                    .changed();
                changed |= field_changed;
                if field_changed {
                    changed_fields.insert("clicker");
                }
            }
            ui.allocate_ui_with_layout(
                Vec2::new(ui.available_width(), 32.0),
                egui::Layout::left_to_right(egui::Align::Center),
                |ui| {
                    ui.label(
                        RichText::new("Hip-fire modifier")
                            .size(13.5)
                            .strong()
                            .color(TEXT),
                    );
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        let field_changed = ui
                            .add_sized(
                                [80.0, 32.0],
                                egui::DragValue::new(&mut settings.hipfire_multiplier)
                                    .range(0.1..=3.0)
                                    .speed(0.05)
                                    .fixed_decimals(2),
                            )
                            .changed();
                        changed |= field_changed;
                        if field_changed {
                            changed_fields.insert("hipfire");
                        }
                    });
                },
            );
        }
        if changed {
            self.profile_status = self
                .profile_engine
                .summary(&self.selected_profile, &self.active_profile_options());
            let profile = self.selected_profile.clone();
            self.saved_control.sanitize();
            let context = if self.active_game == GameId::Apex {
                ProtocolContext::Secondary
            } else {
                ProtocolContext::Primary
            };
            for field in changed_fields {
                if let Some((key, value)) =
                    hot_parameter_for_weapon_field(&self.saved_control, &profile, field)
                {
                    self.device_sync.queue_hot_parameter_for_key(
                        context,
                        key,
                        value,
                        self.connected,
                    );
                }
            }
        }
    }

    fn render_macro_settings(&mut self, ui: &mut egui::Ui) {
        let mut control = self.saved_control.control.clone();
        let mut changed = false;
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 32.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                ui.label(RichText::new("Sensitivity").size(13.5).strong().color(TEXT));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    changed |= ui
                        .add_sized(
                            [80.0, 32.0],
                            egui::DragValue::new(&mut control.sensitivity)
                                .range(0.01..=5.0)
                                .speed(0.01),
                        )
                        .changed();
                });
            },
        );
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 32.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                ui.label(
                    RichText::new("ADS Sensitivity")
                        .size(13.5)
                        .strong()
                        .color(TEXT),
                );
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    changed |= ui
                        .add_sized(
                            [80.0, 32.0],
                            egui::DragValue::new(&mut control.ads_sensitivity)
                                .range(0.01..=5.0)
                                .speed(0.01),
                        )
                        .changed();
                });
            },
        );
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 32.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                ui.label(
                    RichText::new("Field of View")
                        .size(13.5)
                        .strong()
                        .color(TEXT),
                );
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    changed |= ui
                        .add_sized(
                            [80.0, 32.0],
                            egui::DragValue::new(&mut control.fov)
                                .range(1.0..=90.0)
                                .speed(1.0),
                        )
                        .changed();
                });
            },
        );
        if changed {
            self.saved_control.control = control;
            self.persist_hot_control_state();
        }
    }

    fn active_profile_options(&self) -> ProfileOptions {
        let weapon = self
            .saved_control
            .weapons
            .get(&self.selected_profile)
            .cloned()
            .unwrap_or_default();
        ProfileOptions {
            sensitivity: self.saved_control.control.sensitivity,
            ads_sensitivity: self.saved_control.control.ads_sensitivity,
            fov: self.saved_control.control.fov,
            // `crouch_enabled` only enables the modifier; it does not mean the
            // player is currently crouching.  Mirror the controller's runtime
            // stance so the viewer and the executed trajectory use the same
            // recoil scale.
            crouch: self
                .runtime_status
                .as_ref()
                .is_some_and(|status| status.crouching || status.keyboard_crouch),
            // The controller executes the advanced Rust kinematic curve.  The
            // desktop uses the same mode only for previews and never for
            // autonomous input generation.
            humanize: if self.saved_control.control.humanizer_enabled {
                HumanizeMode::Advanced
            } else {
                HumanizeMode::Off
            },
            humanize_strength: self.saved_control.control.humanizer_strength,
            sight: weapon.sight,
            muzzle_brake: weapon.muzzle == "Muzzle Brake",
            silencer: weapon.silencer || weapon.muzzle == "Silencer",
            muzzle_boost: weapon.muzzle_boost || weapon.muzzle == "Muzzle Boost",
            burst: weapon.burst,
            burst_delay_multiplier: weapon.burst_delay_multiplier,
            gas: weapon.gas,
            extended_mags: weapon.extended_mags,
            ..Default::default()
        }
    }

    fn start_bind_capture(&mut self, target: BindCaptureTarget) {
        if self.binding_capture.as_ref() == Some(&target) {
            self.binding_capture = None;
            self.binding_message = "Binding capture cancelled.".to_string();
            EventDispatcher::cancel_bind_capture();
            return;
        }
        if !self.connected {
            self.binding_message =
                "Connect the controller before assigning a physical binding.".to_string();
            return;
        }
        match EventDispatcher::begin_bind_capture() {
            Ok(_) => {
                self.binding_capture = Some(target);
                self.binding_message =
                    "Press a key or mouse button connected to the controller hub.".to_string();
            }
            Err(error) => {
                self.binding_capture = None;
                self.binding_message = format!("Binding capture failed: {error}");
            }
        }
    }

    fn select_profile(&mut self, weapon: &str) {
        if self.profile_engine.profile(weapon).is_none() {
            return;
        }
        if self.selected_profile == weapon {
            return;
        }
        self.selected_profile = weapon.to_string();
        self.pending_profile_selection = Some(self.selected_profile.clone());
        self.active_modules_scroll_offset = 0.0;
        self.saved_control.selected_weapon = Some(self.selected_profile.clone());
        // A profile click is one coalesced controller update: select the
        // profile and immediately apply its weapon-specific module state.
        // Sending only active_weapon leaves the ESP32 using stale/default
        // options until another restore or profile switch.
        self.device_sync.queue_profile_activation(
            if self.active_game == GameId::Apex {
                ProtocolContext::Secondary
            } else {
                ProtocolContext::Primary
            },
            &self.saved_control,
            &self.selected_profile,
            self.connected,
        );
        self.console_log.push(
            ConsoleSource::Profile,
            ConsoleKind::Info,
            format!("profile selected: {weapon}"),
        );
        self.profile_status = self
            .profile_engine
            .summary(&self.selected_profile, &self.active_profile_options());
        self.binding_message = format!("{} selected", self.selected_profile);
    }

    fn apply_rust_loadout(&mut self, loadout: RustLoadout) {
        if self.active_game != GameId::Rust || self.profile_engine.profile(&loadout.base_profile).is_none() {
            self.loadout_status = "Loadout base profile is unavailable in the current Rust PMFW.".to_string();
            return;
        }
        self.saved_control.weapons.insert(loadout.base_profile.clone(), WeaponSettings {
            sight: loadout.sight.clone(),
            muzzle: loadout.muzzle.clone(),
            silencer: loadout.muzzle.eq_ignore_ascii_case("Silencer"),
            muzzle_boost: loadout.muzzle.eq_ignore_ascii_case("Muzzle Boost"),
            burst: loadout.burst,
            gas: loadout.gas,
            extended_mags: loadout.extended_mags,
            auto_clicker: loadout.auto_clicker,
            fire_mode: loadout.fire_mode.clone(),
            hipfire_multiplier: loadout.hipfire_multiplier,
            burst_delay_multiplier: loadout.burst_delay_multiplier,
            ..self.saved_control.weapons.get(&loadout.base_profile).cloned().unwrap_or_default()
        });
        self.selected_profile = loadout.base_profile.clone();
        self.saved_control.selected_weapon = Some(self.selected_profile.clone());
        self.pending_profile_selection = Some(self.selected_profile.clone());
        self.device_sync.queue_profile_activation(
            ProtocolContext::Primary,
            &self.saved_control,
            &self.selected_profile,
            self.connected,
        );
        self.persist_control_state();
        self.profile_status = format!("Applied Rust loadout {}.", loadout.name);
    }

    fn rust_loadout_matches_active(&self, loadout: &RustLoadout) -> bool {
        if self.active_game != GameId::Rust || self.selected_profile != loadout.base_profile {
            return false;
        }
        let Some(settings) = self.saved_control.weapons.get(&loadout.base_profile) else { return false; };
        settings.sight == loadout.sight && settings.muzzle == loadout.muzzle &&
            settings.burst == loadout.burst && settings.gas == loadout.gas &&
            settings.extended_mags == loadout.extended_mags && settings.auto_clicker == loadout.auto_clicker &&
            settings.fire_mode == loadout.fire_mode &&
            (settings.hipfire_multiplier - loadout.hipfire_multiplier).abs() < f32::EPSILON &&
            (settings.burst_delay_multiplier - loadout.burst_delay_multiplier).abs() < f32::EPSILON
    }

    fn persist_control_state(&mut self) {
        self.saved_control.sanitize();
        self.device_sync.mark_archive_changed(self.connected);
    }

    fn persist_hot_control_state(&mut self) {
        self.saved_control.sanitize();
        for (key, value) in hot_parameters_for_control_state(&self.saved_control) {
            self.device_sync.queue_hot_parameter_for_key(
                if self.active_game == GameId::Apex {
                    ProtocolContext::Secondary
                } else {
                    ProtocolContext::Primary
                },
                key,
                value,
                self.connected,
            );
        }
    }

    fn set_joystick_enabled(&mut self, enabled: bool) {
        if self.saved_control.control.joystick_enabled == enabled {
            return;
        }
        self.saved_control.control.joystick_enabled = enabled;
        self.device_sync.queue_hot_parameter_for_key(
            ProtocolContext::Primary,
            "joystick_enabled",
            if enabled { "1" } else { "0" },
            self.connected,
        );
        self.profile_status = if enabled {
            "Virtual Xbox 360 controller enable requested".to_string()
        } else {
            "Virtual Xbox 360 controller disable requested".to_string()
        };
    }

    fn request_apex_parameter(&mut self, field_id: u16, value: impl Into<String>) {
        let key = format!("c{}.f{:02}", ProtocolContext::Secondary.wire_id(), field_id);
        self.device_sync.queue_hot_parameter_for_key(
            ProtocolContext::Secondary,
            key,
            value,
            self.connected,
        );
    }

    fn install_profile_engine(&mut self, engine: ProfileEngine) {
        let available = engine.profile_ids();
        self.profile_engine = engine;
        if self
            .profile_engine
            .profile(&self.selected_profile)
            .is_none()
        {
            self.selected_profile = available.first().cloned().unwrap_or_default();
            self.saved_control.selected_weapon =
                (!self.selected_profile.is_empty()).then(|| self.selected_profile.clone());
        }
    }

    fn mark_device_changed(&mut self) {
        self.device_sync.mark_changed(self.connected);
    }

    fn request_disconnect(&mut self) {
        if self.connected {
            if self.binding_capture.take().is_some() {
                EventDispatcher::cancel_bind_capture();
            }
            self.console_log
                .push(ConsoleSource::Ui, ConsoleKind::Info, "disconnect requested");
            // Signal cancellation without taking the bus mutex.  A profile
            // activation/runtime poll may currently own it; waiting for that
            // request to time out is what left the UI stuck on DISCONNECTING.
            self.bus_abort.request();
            self.connected = false;
            self.state.lock().is_attached = false;
            self.device_sync.on_disconnected();
            self.runtime_status = None;
            self.pending_profile_selection = None;
            self.context_selection.cancel();
            self.context_refresh_warning = None;
            self.context_receiver = None;
            self.gamepad_binder.replace_session();
            self.gamepad_worker_receiver = None;
            self.rust_profile_firmware_cache = Some(device_sync::bundled_profile_firmware());
            self.install_profile_engine(ProfileEngine::new());
            self.disconnect_requested = true;
            self.log_status =
                "Device link disconnected; releasing the controller handle…".to_string();
        }
    }

    fn process_pending_disconnect(&mut self) {
        if !self.disconnect_requested {
            return;
        }
        let Some(mut interface) = self.bus.try_lock() else {
            return;
        };
        interface.detach();
        drop(interface);
        // Keep the cancellation generation asserted until the next explicit
        // attach.  A worker that was queued on the mutex must not wake after
        // this detach and write into a newly attached controller before it
        // has observed the disconnect request. `BusInterface::attach` starts
        // the next generation by clearing the flag.
        self.disconnect_requested = false;
        self.log_status = "Device link disconnected.".to_string();
        self.console_log
            .push(ConsoleSource::Ui, ConsoleKind::Info, "disconnected");
    }

    fn request_context_change(&mut self, request: ContextRequest) {
        if !self.connected {
            return;
        }
        let Some(ticket) = self.context_selection.request(request) else {
            self.log_status = match self.context_selection.latest_target() {
                Some(ContextRequest::Game(game)) => {
                    format!("Queued latest controller context: {}.", game.as_wire())
                }
                Some(ContextRequest::InputMode(mode)) => {
                    format!("Queued latest input mode: {}.", mode.as_wire())
                }
                None => "Controller context switch is already in progress.".to_string(),
            };
            return;
        };
        self.start_context_worker(ticket);
    }

    fn start_context_worker(&mut self, ticket: SelectionTicket<ContextRequest>) {
        let request = ticket.target;
        // The controller has separate hot namespaces per game. A shadow from
        // the previous context must not suppress a same-valued write after
        // switching back.
        if matches!(request, ContextRequest::Game(_)) {
            self.device_sync.reset_hot_parameter_shadow();
        }
        let bus = self.bus.clone();
        let context_progress = self.context_progress.clone();
        let cached_rust_firmware =
            cached_rust_profile_firmware(self.rust_profile_firmware_cache.clone());
        let cached_hot_parameters = match request {
            ContextRequest::Game(game) => cached_context_hot_parameters(
                &self.hot_context_cache,
                if game == GameId::Apex {
                    ProtocolContext::Secondary
                } else {
                    ProtocolContext::Primary
                },
            ),
            ContextRequest::InputMode(_) => None,
        };
        *context_progress.lock() =
            SyncProgress::phase(SyncStage::Checking, "Switching controller context");
        let (sender, receiver) = mpsc::channel();
        self.context_receiver = Some(receiver);
        std::thread::spawn(move || {
            let result: Result<ContextWorkerResult, ContextWorkerFailure> = (|| {
                let mut interface = bus.lock();
                *context_progress.lock() =
                    SyncProgress::phase(SyncStage::Restoring, "Reading controller context");
                match request {
                    ContextRequest::Game(game) => {
                        if let Err(error) = interface.set_active_context(if game == GameId::Apex {
                            ProtocolContext::Secondary
                        } else {
                            ProtocolContext::Primary
                        }) {
                            return Err(ContextWorkerFailure { ticket, error });
                        }
                        let hot_parameters = if let Some(cached) = cached_hot_parameters {
                            Ok(cached)
                        } else {
                            load_hot_parameters_with_one_retry(|| interface.load_hot_parameters())
                        };
                        let hot_parameters = match hot_parameters {
                            Ok(parameters) => parameters,
                            Err(error) => {
                                return Ok(ContextWorkerResult {
                                    ticket,
                                    refresh: ContextRefresh::Degraded {
                                        cached_hot_parameters: None,
                                        error,
                                    },
                                });
                            }
                        };
                        *context_progress.lock() =
                            SyncProgress::transfer(SyncStage::Restoring, 1, 2);
                        let firmware = if game == GameId::Apex {
                            Ok(None)
                        } else if let Some(cached) = cached_rust_firmware.clone() {
                            Ok(Some(cached))
                        } else {
                            let progress = context_progress.clone();
                            device_sync::restore_controller_profile_firmware_with_progress(
                                &mut interface,
                                move |completed, total| {
                                    *progress.lock() = SyncProgress::transfer(
                                        SyncStage::Restoring,
                                        total.saturating_add(completed),
                                        total.saturating_mul(2).max(1),
                                    );
                                },
                            )
                            .map(Some)
                        };
                        match firmware {
                            Ok(firmware) => {
                                *context_progress.lock() =
                                    SyncProgress::transfer(SyncStage::Restoring, 2, 2);
                                Ok(ContextWorkerResult {
                                    ticket,
                                    refresh: ContextRefresh::Ready(ContextReadyPayload {
                                        firmware,
                                        hot_parameters,
                                    }),
                                })
                            }
                            Err(error) => Ok(ContextWorkerResult {
                                ticket,
                                refresh: ContextRefresh::Degraded {
                                    cached_hot_parameters: Some(hot_parameters),
                                    error,
                                },
                            }),
                        }
                    }
                    ContextRequest::InputMode(mode) => {
                        if let Err(error) = interface.set_input_mode(mode) {
                            return Err(ContextWorkerFailure { ticket, error });
                        }
                        *context_progress.lock() =
                            SyncProgress::transfer(SyncStage::Restoring, 1, 1);
                        Ok(ContextWorkerResult {
                            ticket,
                            refresh: ContextRefresh::Ready(ContextReadyPayload::default()),
                        })
                    }
                }
            })();
            if result.is_err() {
                *context_progress.lock() =
                    SyncProgress::phase(SyncStage::Error, "Controller context switch failed");
            }
            let _ = sender.send(result);
        });
    }

    fn request_connect(&mut self, port: String) {
        if self.connected || self.disconnect_requested || self.connection_receiver.is_some() {
            return;
        }
        let bus = self.bus.clone();
        let (sender, receiver) = mpsc::channel();
        self.connection_receiver = Some(receiver);
        self.log_status = format!("Connecting to {port}…");
        self.console_log.push(
            ConsoleSource::Ui,
            ConsoleKind::Info,
            format!("connection requested: {port}"),
        );
        std::thread::spawn(move || {
            let result = bus.lock().attach(&port).map(|message| (port, message));
            let _ = sender.send(result);
        });
    }

    fn poll_connect_request(&mut self) {
        let Some(receiver) = self.connection_receiver.as_ref() else {
            return;
        };
        let result = match receiver.try_recv() {
            Ok(result) => result,
            Err(TryRecvError::Empty) => return,
            Err(TryRecvError::Disconnected) => {
                Err("Connection worker stopped unexpectedly.".to_string())
            }
        };
        self.connection_receiver = None;
        match result {
            Ok((port, message)) => {
                self.state.lock().is_attached = true;
                self.connected = true;
                self.runtime_status = None;
                self.log_status = message;
                self.console_log.push(
                    ConsoleSource::Ui,
                    ConsoleKind::Info,
                    format!("connected to {port}"),
                );
                self.device_sync.begin_connection_sync(
                    self.bus.clone(),
                    self.saved_control.clone(),
                    self.active_game,
                );
            }
            Err(error) => {
                self.connected = false;
                self.state.lock().is_attached = false;
                self.console_log.push(
                    ConsoleSource::Ui,
                    ConsoleKind::Error,
                    format!("connection failed: {error}"),
                );
                self.log_status = format!("Connection failed: {error}");
            }
        }
    }

    fn poll_context_request(&mut self) {
        let Some(receiver) = self.context_receiver.as_ref() else {
            return;
        };
        let result = match receiver.try_recv() {
            Ok(result) => result,
            Err(TryRecvError::Empty) => return,
            Err(TryRecvError::Disconnected) => {
                self.context_receiver = None;
                self.context_selection.cancel();
                let error = "Context request worker stopped unexpectedly.".to_string();
                self.console_log
                    .push(ConsoleSource::Sync, ConsoleKind::Error, error.clone());
                self.log_status = format!("Controller context change failed: {error}");
                *self.context_progress.lock() = SyncProgress::phase(SyncStage::Error, error);
                return;
            }
        };
        self.context_receiver = None;
        match result {
            Ok(result) => {
                if let Some(next) = self.apply_context_worker_result(result) {
                    self.start_context_worker(next);
                }
            }
            Err(failure) => match self.context_selection.complete(failure.ticket) {
                Completion::Ignore => {
                    self.console_log.push(
                        ConsoleSource::Sync,
                        ConsoleKind::Info,
                        format!("ignored stale context failure: {}", failure.error),
                    );
                }
                Completion::Start(next) => {
                    self.console_log.push(
                        ConsoleSource::Sync,
                        ConsoleKind::Info,
                        format!("superseded context failure: {}", failure.error),
                    );
                    self.start_context_worker(next);
                }
                Completion::Publish => {
                    self.console_log.push(
                        ConsoleSource::Sync,
                        ConsoleKind::Error,
                        failure.error.clone(),
                    );
                    self.log_status =
                        format!("Controller context change failed: {}", failure.error);
                    *self.context_progress.lock() =
                        SyncProgress::phase(SyncStage::Error, failure.error);
                }
            },
        }
    }

    fn apply_confirmed_game_payload(&mut self, game: GameId, payload: ContextReadyPayload) {
        self.active_game = game;
        let context = if game == GameId::Apex {
            ProtocolContext::Secondary
        } else {
            ProtocolContext::Primary
        };
        self.hot_context_cache[context.wire_id() as usize] = Some(payload.hot_parameters.clone());
        self.device_sync
            .seed_hot_parameters(&payload.hot_parameters);
        if game == GameId::Apex {
            self.profile_engine = ProfileEngine::new();
            self.selected_profile.clear();
            self.saved_control.selected_weapon = None;
            self.apex_settings = ApexSettings::default();
            for (key, value) in payload.hot_parameters {
                self.apply_controller_parameter(&key, &value);
            }
            self.profile_status =
                "APEX action context selected; Rust PMFW is inactive.".to_string();
        } else {
            let bytes = rust_context_firmware_or_bundled(payload.firmware);
            self.rust_profile_firmware_cache = Some(bytes.clone());
            match ProfileEngine::from_bytes(&bytes) {
                Ok(engine) => {
                    self.install_profile_engine(engine);
                    for (key, value) in payload.hot_parameters {
                        self.apply_controller_parameter(&key, &value);
                    }
                    self.profile_status =
                        format!("{} PMFW package loaded from controller.", game.as_wire());
                }
                Err(error) => {
                    self.profile_status =
                        format!("{} PMFW package rejected: {error}", game.as_wire())
                }
            }
        }
        self.console_log.push(
            ConsoleSource::Sync,
            ConsoleKind::Info,
            format!("active game synchronized: {}", game.as_wire()),
        );
    }

    fn apply_confirmed_game_degraded(
        &mut self,
        game: GameId,
        cached_hot_parameters: Option<BTreeMap<String, String>>,
        error: &str,
    ) {
        self.active_game = game;
        let context = if game == GameId::Apex {
            ProtocolContext::Secondary
        } else {
            ProtocolContext::Primary
        };
        self.hot_context_cache[context.wire_id() as usize] = cached_hot_parameters.clone();

        if game == GameId::Apex {
            self.profile_engine = ProfileEngine::new();
            self.selected_profile.clear();
            self.saved_control.selected_weapon = None;
            self.apex_settings = ApexSettings::default();
        } else if let Some(bytes) =
            cached_rust_profile_firmware(self.rust_profile_firmware_cache.clone())
        {
            if let Ok(engine) = ProfileEngine::from_bytes(&bytes) {
                self.install_profile_engine(engine);
            }
        }

        if let Some(parameters) = cached_hot_parameters {
            self.device_sync.seed_hot_parameters(&parameters);
            for (key, value) in parameters {
                self.apply_controller_parameter(&key, &value);
            }
        }
        self.profile_status = format!(
            "{} context confirmed; settings refresh is temporarily unavailable.",
            game.as_wire()
        );
        self.log_status = format!(
            "{} context confirmed; settings refresh failed: {error}",
            game.as_wire()
        );
        self.console_log.push(
            ConsoleSource::Sync,
            ConsoleKind::Warn,
            format!(
                "{} context confirmed; refresh failed: {error}",
                game.as_wire()
            ),
        );
    }

    fn apply_context_worker_result(
        &mut self,
        result: ContextWorkerResult,
    ) -> Option<SelectionTicket<ContextRequest>> {
        match self.context_selection.complete(result.ticket) {
            Completion::Ignore => {
                self.console_log.push(
                    ConsoleSource::Sync,
                    ConsoleKind::Info,
                    "ignored stale context worker result",
                );
                None
            }
            Completion::Start(next) => Some(next),
            Completion::Publish => {
                let target = result.ticket.target;
                match (target, result.refresh) {
                    (ContextRequest::Game(game), ContextRefresh::Ready(payload)) => {
                        self.context_refresh_warning = None;
                        self.apply_confirmed_game_payload(game, payload);
                    }
                    (
                        ContextRequest::Game(game),
                        ContextRefresh::Degraded {
                            cached_hot_parameters,
                            error,
                        },
                    ) => {
                        self.context_refresh_warning = Some(error.clone());
                        self.apply_confirmed_game_degraded(game, cached_hot_parameters, &error);
                    }
                    (ContextRequest::InputMode(mode), ContextRefresh::Ready(_)) => {
                        self.context_refresh_warning = None;
                        self.input_mode = mode;
                        self.console_log.push(
                            ConsoleSource::Sync,
                            ConsoleKind::Info,
                            format!("input mode synchronized: {}", mode.as_wire()),
                        );
                    }
                    (ContextRequest::InputMode(mode), ContextRefresh::Degraded { error, .. }) => {
                        self.input_mode = mode;
                        self.log_status = format!(
                            "{} input mode confirmed; settings refresh failed: {error}",
                            mode.as_wire()
                        );
                        self.context_refresh_warning = Some(error);
                    }
                }
                *self.context_progress.lock() = SyncProgress::idle();
                None
            }
        }
    }

    fn poll_device_sync(&mut self) {
        self.poll_connect_request();
        if self.disconnect_requested {
            self.process_pending_disconnect();
            return;
        }
        self.poll_context_request();
        for event in self
            .device_sync
            .drain_controller_events(self.bus.clone(), self.connected)
        {
            self.apply_controller_event(event);
        }
        if let Some(result) = self.device_sync.poll_hot_parameters() {
            if let Err(error) = result {
                if error != "Controller operation cancelled." {
                    self.pending_profile_selection = None;
                    self.console_log
                        .push(ConsoleSource::Sync, ConsoleKind::Error, error.clone());
                    self.log_status = format!("Hot parameter sync failed: {error}");
                }
            }
        }
        if let Some(result) = self
            .device_sync
            .poll_profile_activation(self.bus.clone(), self.connected)
        {
            match result {
                Ok(profile) => {
                    self.log_status = format!("Active profile command acknowledged: {profile}.");
                    self.console_log.push(
                        ConsoleSource::Profile,
                        ConsoleKind::Info,
                        format!("UI profile acknowledged: {profile}"),
                    );
                }
                Err(error) => {
                    self.console_log.push(
                        ConsoleSource::Profile,
                        ConsoleKind::Error,
                        error.clone(),
                    );
                    self.log_status = format!("Profile activation failed: {error}");
                }
            }
        }
        if let Some(result) = self.device_sync.poll() {
            match result {
                DeviceSyncResult::ContextReady {
                    game,
                    hot_parameters,
                } => {
                    let context = if game == GameId::Apex {
                        ProtocolContext::Secondary
                    } else {
                        ProtocolContext::Primary
                    };
                    self.hot_context_cache[context.wire_id() as usize] =
                        Some(hot_parameters.clone());
                    if self.accept_async_game(game) {
                        self.active_game = game;
                    }
                    if game == GameId::Apex && self.active_game == GameId::Apex {
                        self.profile_engine = ProfileEngine::new();
                        self.selected_profile.clear();
                        self.saved_control.selected_weapon = None;
                        for (key, value) in hot_parameters {
                            self.apply_controller_parameter(&key, &value);
                        }
                        self.profile_status =
                            "Apex action context restored from controller.".to_string();
                    }
                }
                DeviceSyncResult::Restored { restored, firmware } => {
                    self.hot_context_cache[ProtocolContext::Primary.wire_id() as usize] = Some(
                        hot_parameters_for_control_state(&restored.control_state)
                            .into_iter()
                            .collect(),
                    );
                    self.apply_device_restore(restored);
                    if let Some(bytes) = firmware {
                        self.rust_profile_firmware_cache = Some(bytes.clone());
                        match ProfileEngine::from_bytes(&bytes) {
                            Ok(engine) => {
                                self.install_profile_engine(engine);
                                self.profile_status =
                                    "Controller PMFW package restored and validated.".to_string();
                            }
                            Err(error) => {
                                self.profile_status =
                                    format!("Controller PMFW package rejected: {error}")
                            }
                        }
                    }
                }
                DeviceSyncResult::Uploaded { firmware, .. } => {
                    if self.active_game == GameId::Rust {
                        self.hot_context_cache[ProtocolContext::Primary.wire_id() as usize] = Some(
                            hot_parameters_for_control_state(&self.saved_control)
                                .into_iter()
                                .collect(),
                        );
                    }
                    if let Some(bytes) = firmware {
                        self.rust_profile_firmware_cache = Some(bytes.clone());
                        match ProfileEngine::from_bytes(&bytes) {
                            Ok(engine) => {
                                self.install_profile_engine(engine);
                                self.profile_status =
                                    "Controller PMFW package loaded and validated.".to_string();
                            }
                            Err(error) => {
                                self.profile_status =
                                    format!("Controller PMFW package rejected: {error}")
                            }
                        }
                    }
                }
                DeviceSyncResult::Cancelled => {
                    self.log_status = "Previous save stopped for the selected profile.".to_string();
                    self.console_log.push(
                        ConsoleSource::Sync,
                        ConsoleKind::Warn,
                        "previous save cancelled",
                    );
                }
                DeviceSyncResult::Failed { error, .. } => {
                    self.console_log
                        .push(ConsoleSource::Sync, ConsoleKind::Error, error.clone());
                    self.log_status = format!("Device state sync failed: {error}");
                    if let Some(interface) = self.bus.try_lock() {
                        self.connected = interface.is_active();
                        self.state.lock().is_attached = self.connected;
                    }
                }
            }
        }
        self.device_sync
            .flush_hot_parameters(self.bus.clone(), self.connected);
        self.device_sync.begin_pending_export(
            self.bus.clone(),
            self.saved_control.clone(),
            self.connected,
        );
        if let Some(error) = self.device_sync.take_runtime_error() {
            self.console_log
                .push(ConsoleSource::Sync, ConsoleKind::Error, error.clone());
            self.log_status = format!("Controller status sync failed: {error}");
        }
    }

    fn apply_runtime_status(&mut self, status: ControllerRuntimeStatus, allow_profile_sync: bool) {
        let mut status = status;
        status.game = status.game.filter(|game| self.accept_async_game(*game));
        status.input_mode = status
            .input_mode
            .filter(|mode| self.accept_async_input_mode(*mode));
        if let Some(game) = status.game {
            self.active_game = game;
        }
        if let Some(mode) = status.input_mode {
            self.input_mode = mode;
        }
        EventDispatcher::set_macro_execution_enabled(status.macro_enabled);
        if allow_profile_sync
            && self
                .profile_engine
                .profile(&status.active_profile)
                .is_some()
        {
            let stale_for_pending_selection = self
                .pending_profile_selection
                .as_deref()
                .is_some_and(|pending| pending != status.active_profile);
            if stale_for_pending_selection {
                // A snapshot queued before the S active_weapon command is
                // still valid for pause/ADS state, but not for the profile
                // selector.  Keep the optimistic latest selection until its
                // matching parameter/runtime event arrives.
            } else {
                self.pending_profile_selection = None;
            }
            if !stale_for_pending_selection && self.selected_profile != status.active_profile {
                self.selected_profile = status.active_profile.clone();
                self.active_modules_scroll_offset = 0.0;
                self.saved_control.selected_weapon = Some(status.active_profile.clone());
                if self.active_game == GameId::Rust && self.connected {
                    self.device_sync.queue_profile_activation(
                        ProtocolContext::Primary,
                        &self.saved_control,
                        &status.active_profile,
                        true,
                    );
                }
            }
        }
        self.runtime_status = Some(status);
    }

    fn apply_device_restore(&mut self, restored: RestoredState) {
        self.saved_control = restored.control_state;
        self.selected_profile = self
            .saved_control
            .selected_weapon
            .clone()
            .unwrap_or_default();
        self.pending_profile_selection = None;
        self.profile_status =
            "Controller state restored; PMFW profile data remains controller-owned.".to_string();
        self.selected_pack = None;
        self.pending_pack_delete = None;
        self.pending_preset_delete = None;
        EventDispatcher::cancel_bind_capture();
        self.binding_capture = None;
        self.profile_drag = None;
        self.binding_message = "Controller state restored".to_string();
    }

    fn render_controls(&mut self, ui: &mut egui::Ui) {
        let viewport_height = ui.available_height().max(0.0);
        let scroll_output = egui::ScrollArea::vertical()
            .id_source("active_controls_scroll")
            .max_height(viewport_height)
            .auto_shrink([false, false])
            .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
            .enable_scrolling(false)
            .vertical_scroll_offset(self.active_controls_scroll_offset)
            .show(ui, |scroll_ui| self.render_controls_content(scroll_ui));
        render_external_scrollbar(
            ui,
            scroll_output.inner_rect,
            scroll_output.content_size.y,
            &mut self.active_controls_scroll_offset,
            &mut self.active_controls_scroll_drag_grab,
            egui::Id::new("active_controls_external_scrollbar"),
        );
    }

    fn render_controls_content(&mut self, ui: &mut egui::Ui) {
        let mut control = self.saved_control.control.clone();
        let mut changed = false;
        let mut capture_target = None;
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 30.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                ui.label(
                    RichText::new("Profile cycle · hold + wheel")
                        .size(13.0)
                        .strong()
                        .color(TEXT),
                );
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let capturing = self.binding_capture == Some(BindCaptureTarget::ProfileCycle);
                    let label = if capturing {
                        "PRESS KEY"
                    } else {
                        control.profile_cycle_bind.as_str()
                    };
                    if render_bind_button(ui, label, Vec2::new(128.0, 28.0), capturing).clicked() {
                        capture_target = Some(BindCaptureTarget::ProfileCycle);
                    }
                });
            },
        );
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 30.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                let macros_enabled = self
                    .runtime_status
                    .as_ref()
                    .map(|status| status.macro_enabled)
                    .unwrap_or_else(EventDispatcher::macro_execution_enabled);
                ui.label(
                    RichText::new("Execution pause · toggle")
                        .size(13.0)
                        .strong()
                        .color(TEXT),
                );
                ui.label(
                    RichText::new(if macros_enabled { "RUNNING" } else { "PAUSED" })
                        .size(9.0)
                        .strong()
                        .color(if macros_enabled {
                            Color32::from_rgb(74, 220, 156)
                        } else {
                            MUTED
                        }),
                );
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let capturing = self.binding_capture == Some(BindCaptureTarget::MacroToggle);
                    let label = if capturing {
                        "PRESS KEY"
                    } else {
                        control.macro_toggle_bind.as_str()
                    };
                    if render_bind_button(ui, label, Vec2::new(128.0, 28.0), capturing).clicked() {
                        capture_target = Some(BindCaptureTarget::MacroToggle);
                    }
                });
            },
        );
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 30.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                changed |= ui
                    .checkbox(
                        &mut control.crouch_enabled,
                        RichText::new("Crouch compensation")
                            .size(12.5)
                            .strong()
                            .color(TEXT),
                    )
                    .changed();
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let capturing = self.binding_capture == Some(BindCaptureTarget::Crouch);
                    let label = if capturing {
                        "PRESS KEY"
                    } else {
                        control.crouch_bind.as_str()
                    };
                    if render_bind_button(ui, label, Vec2::new(128.0, 28.0), capturing).clicked()
                        && control.crouch_enabled
                    {
                        capture_target = Some(BindCaptureTarget::Crouch);
                    }
                });
            },
        );
        ui.allocate_ui_with_layout(Vec2::new(ui.available_width(), 30.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
            changed |= ui.checkbox(&mut control.humanizer_enabled, RichText::new("Trajectory humanization").size(12.5).strong().color(TEXT)).on_hover_text("Bounded cumulative table randomization with a continuous WindMouse trajectory. The radius grows through the spray without uncontrolled drift.").changed();
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                changed |= ui.add_enabled(control.humanizer_enabled, egui::DragValue::new(&mut control.humanizer_strength).range(0.1..=2.0).speed(0.05).min_decimals(2).max_decimals(2)).changed();
            });
        });
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 30.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                changed |= ui
                    .checkbox(
                        &mut control.ads_only_enabled,
                        RichText::new("Only while aiming")
                            .size(12.5)
                            .strong()
                            .color(TEXT),
                    )
                    .changed();
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let capturing = self.binding_capture == Some(BindCaptureTarget::Ads);
                    let label = if capturing {
                        "PRESS KEY"
                    } else {
                        control.ads_bind.as_str()
                    };
                    if render_bind_button(ui, label, Vec2::new(128.0, 28.0), capturing).clicked()
                        && control.ads_only_enabled
                    {
                        capture_target = Some(BindCaptureTarget::Ads);
                    }
                });
            },
        );
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), 30.0),
            egui::Layout::left_to_right(egui::Align::Center),
            |ui| {
                changed |= ui
                    .checkbox(
                        &mut control.hipfire_enabled,
                        RichText::new("Hip-fire mode")
                            .size(12.5)
                            .strong()
                            .color(TEXT),
                    )
                    .changed();
            },
        );
        for (label, value) in [
            ("ST % (Crouch Timing)", &mut control.crouch_timing_percent),
            ("ST % (Stand Timing)", &mut control.stand_timing_percent),
        ] {
            ui.allocate_ui_with_layout(
                Vec2::new(ui.available_width(), 30.0),
                egui::Layout::left_to_right(egui::Align::Center),
                |ui| {
                    ui.label(RichText::new(label).size(12.5).strong().color(TEXT));
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        changed |= ui
                            .add_sized(
                                [80.0, 28.0],
                                egui::DragValue::new(value)
                                    .range(0.0..=100.0)
                                    .speed(1.0)
                                    .suffix("%"),
                            )
                            .changed();
                    });
                },
            );
        }
        if let Some(target) = capture_target {
            self.start_bind_capture(target);
        }
        if changed {
            self.saved_control.control = control;
            self.persist_hot_control_state();
        }
        ui.add_space(4.0);
        if ui
            .add_sized(
                [ui.available_width(), 32.0],
                egui::Button::new(RichText::new("PC CLEANER").size(11.0).strong()),
            )
            .clicked()
        {
            self.log_status = match runtime_storage::clear_legacy_local_state() {
                Ok(()) => "PC cleaner completed.".to_string(),
                Err(error) => format!("PC cleaner failed: {error}"),
            };
        }
        ui.add_space(4.0);
        if ui
            .add_sized(
                [ui.available_width(), 32.0],
                egui::Button::new(RichText::new("PATTERN VIEWER").size(11.0).strong()),
            )
            .on_hover_text("Compare the real vanilla table with bounded cumulative randomization and its WindMouse trajectory.")
            .clicked()
        {
            self.open_pattern_viewer();
        }
    }

    fn open_pattern_viewer(&mut self) {
        self.pattern_viewer.seed = next_pattern_seed(self.pattern_viewer.seed);
        self.pattern_viewer.cycle = 1;
        self.pattern_viewer.running = true;
        self.pattern_viewer.paused_elapsed_ms = 0.0;
        self.pattern_viewer.cycle_started = Instant::now();
        self.refresh_pattern_preview();
        self.pattern_viewer.open = self.pattern_viewer.preview.is_some();
        if !self.pattern_viewer.open {
            self.log_status =
                "Select a loaded Rust profile before opening the pattern viewer.".to_string();
        }
    }

    fn refresh_pattern_preview(&mut self) {
        self.pattern_viewer.preview = self.profile_engine.calculate_preview(
            &self.selected_profile,
            &self.active_profile_options(),
            self.pattern_viewer.seed,
        );
    }

    fn render_pattern_viewer(&mut self, ctx: &egui::Context) {
        if !self.pattern_viewer.open {
            return;
        }
        let now = Instant::now();
        let mut elapsed_ms = if self.pattern_viewer.running {
            now.duration_since(self.pattern_viewer.cycle_started)
                .as_secs_f32()
                * 1000.0
        } else {
            self.pattern_viewer.paused_elapsed_ms
        };
        let cycle_duration_ms = self
            .pattern_viewer
            .preview
            .as_ref()
            .map(|preview| preview.duration_ms + 850.0)
            .unwrap_or(850.0);
        if self.pattern_viewer.running && elapsed_ms >= cycle_duration_ms {
            self.pattern_viewer.seed = next_pattern_seed(self.pattern_viewer.seed);
            self.pattern_viewer.cycle = self.pattern_viewer.cycle.saturating_add(1);
            self.pattern_viewer.cycle_started = now;
            self.pattern_viewer.paused_elapsed_ms = 0.0;
            self.refresh_pattern_preview();
            elapsed_ms = 0.0;
        }

        let Some(preview) = self.pattern_viewer.preview.as_ref() else {
            self.pattern_viewer.open = false;
            return;
        };
        let active_ms = elapsed_ms.min(preview.duration_ms);
        let visible_shots = preview
            .randomized
            .shots
            .iter()
            .filter(|shot| shot.elapsed_ms <= active_ms)
            .count();
        let mut open = self.pattern_viewer.open;
        let mut toggle_running = false;
        let mut reseed = false;
        let running = self.pattern_viewer.running;
        let cycle = self.pattern_viewer.cycle;
        let strength = self.saved_control.control.humanizer_strength;

        egui::Window::new("PATTERN VIEWER")
            .open(&mut open)
            .collapsible(false)
            .resizable(false)
            .default_pos(pos2(28.0, 88.0))
            .default_width(684.0)
            .frame(
                Frame::window(&ctx.style())
                    .fill(BACKGROUND)
                    .stroke(Stroke::new(1.0, BORDER))
                    .rounding(Rounding::same(10.0))
                    .inner_margin(Margin::same(14.0)),
            )
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.label(
                            RichText::new(&preview.profile_label)
                                .size(18.0)
                                .strong()
                                .color(TEXT),
                        );
                        ui.label(
                            RichText::new(format!(
                                "{} shots · {:.0} ms per shot · WindMouse strength {:.2}",
                                preview.randomized.shots.len(),
                                preview.shot_period_ms,
                                strength,
                            ))
                            .size(11.0)
                            .color(MUTED),
                        );
                    });
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui.button("NEW SPREAD").clicked() {
                            reseed = true;
                        }
                        if ui
                            .button(if running { "PAUSE" } else { "CONTINUE" })
                            .clicked()
                        {
                            toggle_running = true;
                        }
                    });
                });
                ui.add_space(8.0);
                let bounds = pattern_preview_bounds(preview);
                let gap = 8.0;
                let lane_width = ((ui.available_width() - gap) / 2.0).max(120.0);
                ui.horizontal(|ui| {
                    ui.spacing_mut().item_spacing.x = gap;
                    render_pattern_lane(
                        ui,
                        lane_width,
                        "VANILLA TABLE",
                        "exact table points",
                        &preview.vanilla,
                        active_ms,
                        bounds,
                        Color32::from_rgb(56, 190, 255),
                    );
                    render_pattern_lane(
                        ui,
                        lane_width,
                        "RANDOMIZED + WINDMOUSE",
                        "bounded cumulative spread",
                        &preview.randomized,
                        active_ms,
                        bounds,
                        Color32::from_rgb(255, 104, 170),
                    );
                });
                ui.add_space(7.0);
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new(format!(
                            "CYCLE {cycle:02} · SHOT {visible_shots:02}/{:02}",
                            preview.randomized.shots.len()
                        ))
                        .size(10.0)
                        .strong()
                        .color(ACCENT_BRIGHT),
                    );
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        ui.label(
                            RichText::new(format!(
                                "same duration · {:.2} s",
                                preview.duration_ms / 1000.0
                            ))
                            .size(10.0)
                            .color(MUTED),
                        );
                    });
                });
            });

        self.pattern_viewer.open = open;
        if reseed {
            self.pattern_viewer.seed = next_pattern_seed(self.pattern_viewer.seed);
            self.pattern_viewer.cycle = self.pattern_viewer.cycle.saturating_add(1);
            self.pattern_viewer.cycle_started = Instant::now();
            self.pattern_viewer.paused_elapsed_ms = 0.0;
            self.refresh_pattern_preview();
        }
        if toggle_running {
            if self.pattern_viewer.running {
                self.pattern_viewer.paused_elapsed_ms = active_ms;
                self.pattern_viewer.running = false;
            } else {
                self.pattern_viewer.cycle_started = Instant::now()
                    - Duration::from_secs_f32(self.pattern_viewer.paused_elapsed_ms / 1000.0);
                self.pattern_viewer.running = true;
            }
        }
        if self.pattern_viewer.open && self.pattern_viewer.running {
            ctx.request_repaint_after(Duration::from_millis(16));
        }
    }
}

#[derive(Clone, Copy)]
struct PatternPreviewBounds {
    min_x: f32,
    max_x: f32,
    min_y: f32,
    max_y: f32,
    vertical_sign: f32,
}

fn next_pattern_seed(seed: u32) -> u32 {
    seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223)
}

fn pattern_preview_bounds(preview: &PatternPreview) -> PatternPreviewBounds {
    let start = preview
        .vanilla
        .samples
        .first()
        .copied()
        .unwrap_or(PatternPreviewSample {
            x: 0.0,
            y: 0.0,
            elapsed_ms: 0.0,
        });
    let end_y = preview
        .vanilla
        .samples
        .last()
        .map(|sample| sample.y)
        .unwrap_or(start.y);
    let vertical_sign = if end_y >= start.y { 1.0 } else { -1.0 };
    let mut min_x = 0.0_f32;
    let mut max_x = 0.0_f32;
    let mut min_y = 0.0_f32;
    let mut max_y = 1.0_f32;
    for sample in preview
        .vanilla
        .samples
        .iter()
        .chain(preview.randomized.samples.iter())
    {
        let x = sample.x - start.x;
        let y = (sample.y - start.y) * vertical_sign;
        min_x = min_x.min(x);
        max_x = max_x.max(x);
        min_y = min_y.min(y);
        max_y = max_y.max(y);
    }
    if max_x - min_x < 1.0 {
        min_x -= 0.5;
        max_x += 0.5;
    }
    if max_y - min_y < 1.0 {
        min_y -= 0.5;
        max_y += 0.5;
    }
    PatternPreviewBounds {
        min_x,
        max_x,
        min_y,
        max_y,
        vertical_sign,
    }
}

fn render_pattern_lane(
    ui: &mut egui::Ui,
    width: f32,
    title: &str,
    subtitle: &str,
    track: &PatternPreviewTrack,
    active_ms: f32,
    bounds: PatternPreviewBounds,
    color: Color32,
) {
    Frame::none()
        .fill(SURFACE)
        .stroke(Stroke::new(1.0, BORDER))
        .rounding(Rounding::same(8.0))
        .inner_margin(Margin::same(9.0))
        .show(ui, |ui| {
            ui.set_width(width - 18.0);
            ui.horizontal(|ui| {
                let (dot_rect, _) = ui.allocate_exact_size(Vec2::splat(9.0), egui::Sense::hover());
                ui.painter().circle_filled(dot_rect.center(), 4.0, color);
                ui.vertical(|ui| {
                    ui.label(RichText::new(title).size(10.0).strong().color(TEXT));
                    ui.label(RichText::new(subtitle).size(9.0).color(MUTED));
                });
            });
            ui.add_space(5.0);
            let (response, painter) =
                ui.allocate_painter(Vec2::new(ui.available_width(), 566.0), egui::Sense::hover());
            let rect = response.rect;
            painter.rect_filled(rect, Rounding::same(7.0), SURFACE_RAISED);
            painter.rect_stroke(rect, Rounding::same(7.0), Stroke::new(1.0, BORDER));
            for index in 1..9 {
                let y = egui::lerp(rect.top()..=rect.bottom(), index as f32 / 9.0);
                painter.line_segment(
                    [pos2(rect.left(), y), pos2(rect.right(), y)],
                    Stroke::new(0.7, Color32::from_rgba_unmultiplied(82, 110, 148, 55)),
                );
            }
            for index in 1..5 {
                let x = egui::lerp(rect.left()..=rect.right(), index as f32 / 5.0);
                painter.line_segment(
                    [pos2(x, rect.top()), pos2(x, rect.bottom())],
                    Stroke::new(0.7, Color32::from_rgba_unmultiplied(82, 110, 148, 42)),
                );
            }

            let map_sample = |sample: PatternPreviewSample| {
                let padding = 18.0;
                let inner = rect.shrink(padding);
                let x_ratio = (sample.x - bounds.min_x) / (bounds.max_x - bounds.min_x);
                let normalized_y = sample.y * bounds.vertical_sign;
                let y_ratio = (normalized_y - bounds.min_y) / (bounds.max_y - bounds.min_y);
                pos2(
                    egui::lerp(inner.left()..=inner.right(), x_ratio),
                    egui::lerp(inner.top()..=inner.bottom(), y_ratio),
                )
            };
            let center_sample = PatternPreviewSample {
                x: 0.0,
                y: 0.0,
                elapsed_ms: 0.0,
            };
            let center_x = map_sample(center_sample).x;
            let mut dash_y = rect.top() + 8.0;
            while dash_y < rect.bottom() - 8.0 {
                painter.line_segment(
                    [
                        pos2(center_x, dash_y),
                        pos2(center_x, (dash_y + 5.0).min(rect.bottom() - 8.0)),
                    ],
                    Stroke::new(1.0, Color32::from_rgba_unmultiplied(145, 171, 207, 80)),
                );
                dash_y += 11.0;
            }

            let mut visible = track
                .samples
                .iter()
                .copied()
                .take_while(|sample| sample.elapsed_ms <= active_ms)
                .collect::<Vec<_>>();
            if let Some(next) = track
                .samples
                .iter()
                .copied()
                .find(|sample| sample.elapsed_ms > active_ms)
            {
                if let Some(previous) = visible.last().copied() {
                    let span = (next.elapsed_ms - previous.elapsed_ms).max(0.001);
                    let factor = ((active_ms - previous.elapsed_ms) / span).clamp(0.0, 1.0);
                    visible.push(PatternPreviewSample {
                        x: previous.x + (next.x - previous.x) * factor,
                        y: previous.y + (next.y - previous.y) * factor,
                        elapsed_ms: active_ms,
                    });
                }
            }
            let points = visible.into_iter().map(map_sample).collect::<Vec<_>>();
            if points.len() >= 2 {
                painter.add(egui::Shape::line(
                    points.clone(),
                    Stroke::new(
                        8.0,
                        Color32::from_rgba_unmultiplied(color.r(), color.g(), color.b(), 34),
                    ),
                ));
                painter.add(egui::Shape::line(points, Stroke::new(2.2, color)));
            }
            for shot in track
                .shots
                .iter()
                .filter(|shot| shot.elapsed_ms <= active_ms)
            {
                let position = map_sample(*shot);
                painter.circle_filled(position, 3.5, color);
                painter.circle_stroke(position, 4.2, Stroke::new(1.0, TEXT));
            }
        });
}

fn render_bind_button(
    ui: &mut egui::Ui,
    label: &str,
    size: Vec2,
    capturing: bool,
) -> egui::Response {
    let accent_fill = Color32::from_rgb(20, 48, 82);
    let response = ui.add_sized(
        [size.x, size.y],
        egui::Button::new("")
            .fill(if capturing {
                accent_fill
            } else {
                SURFACE_RAISED
            })
            .stroke(Stroke::new(
                1.0,
                if capturing { ACCENT_BRIGHT } else { BORDER },
            ))
            .rounding(Rounding::same(5.0)),
    );

    let value_size = 12.0;
    ui.painter().text(
        egui::pos2(response.rect.left() + 9.0, response.rect.center().y),
        egui::Align2::LEFT_CENTER,
        label,
        FontId::proportional(value_size),
        if capturing {
            ACCENT_BRIGHT
        } else if label == "Unbound" {
            Color32::from_rgb(157, 166, 181)
        } else {
            TEXT
        },
    );
    if capturing {
        ui.painter().text(
            egui::pos2(response.rect.right() - 8.0, response.rect.center().y),
            egui::Align2::RIGHT_CENTER,
            "HUB",
            FontId::proportional(8.5),
            ACCENT_BRIGHT,
        );
    }

    response.on_hover_text("Click, then press a key on the keyboard connected to the controller hub. Click again to cancel.")
}

fn sync_modal_title(progress: &SyncProgress) -> &'static str {
    match progress.stage {
        SyncStage::Checking => "CHECKING CONTROLLER",
        SyncStage::Restoring => "RESTORING CONTROLLER STATE",
        SyncStage::Preparing => "PREPARING CONTROLLER STATE",
        SyncStage::Saving => "SAVING CONTROLLER STATE",
        SyncStage::Restored => "CONTROLLER STATE RESTORED",
        SyncStage::Saved => "CONTROLLER STATE SAVED",
        SyncStage::Error => "CONTROLLER SYNC FAILED",
        SyncStage::Idle => "DEVICE STATE",
    }
}

fn sync_modal_message(progress: &SyncProgress) -> String {
    if !progress.message.is_empty() {
        return progress.message.clone();
    }
    match progress.stage {
        SyncStage::Restoring => "Reading the saved archive from the controller.".to_string(),
        SyncStage::Saving => "Writing the current session to the controller.".to_string(),
        _ => "Synchronizing controller state.".to_string(),
    }
}

fn sync_modal_detail(progress: &SyncProgress) -> String {
    match progress.total_bytes {
        Some(total_bytes) => format!("{} B / {} B", progress.completed_bytes, total_bytes),
        None => match progress.stage {
            SyncStage::Restored | SyncStage::Saved => "COMPLETE".to_string(),
            SyncStage::Error => "CLOSE TO CONTINUE".to_string(),
            _ => "Please wait…".to_string(),
        },
    }
}

fn sync_modal_accent(progress: &SyncProgress) -> Color32 {
    match progress.stage {
        SyncStage::Restored | SyncStage::Saved => Color32::from_rgb(74, 220, 156),
        SyncStage::Error => Color32::from_rgb(255, 140, 150),
        _ => ACCENT_BRIGHT,
    }
}

fn render_profile_clear_bind_button(ui: &mut egui::Ui, rect: egui::Rect) -> egui::Response {
    let mut button_ui = ui.child_ui(rect, egui::Layout::left_to_right(egui::Align::Center), None);
    // Reuse the exact bind-button primitive: besides the allocated rect, it
    // preserves the same visual expansion and frame geometry at every DPI.
    // It deliberately inherits the tile/scroll viewport clip. Constraining it
    // to `rect` would crop that expansion, making the clear action look shorter
    // than the adjacent binding button.
    let response = render_bind_button(&mut button_ui, "", rect.size(), false);
    button_ui.painter().text(
        response.rect.center(),
        egui::Align2::CENTER_CENTER,
        "\u{00d7}",
        FontId::proportional(13.0),
        Color32::from_rgb(255, 150, 160),
    );
    response.on_hover_text("Clear bind")
}

fn render_external_scrollbar(
    ui: &mut egui::Ui,
    viewport_rect: egui::Rect,
    content_height: f32,
    offset: &mut f32,
    drag_grab: &mut Option<f32>,
    scrollbar_id: egui::Id,
) {
    let max_offset = (content_height - viewport_rect.height()).max(0.0);
    if max_offset <= 0.0 {
        *offset = 0.0;
        *drag_grab = None;
        return;
    }

    *offset = offset.clamp(0.0, max_offset);
    let scroll_style = ui.spacing().scroll;
    let full_width = scroll_style
        .bar_width
        .min(EXTERNAL_SCROLLBAR_RIGHT_GUTTER - EXTERNAL_SCROLLBAR_LEFT_INSET);
    let full_bar_rect = egui::Rect::from_min_max(
        egui::pos2(
            viewport_rect.right() + EXTERNAL_SCROLLBAR_LEFT_INSET,
            viewport_rect.top(),
        ),
        egui::pos2(
            viewport_rect.right() + EXTERNAL_SCROLLBAR_LEFT_INSET + full_width,
            viewport_rect.bottom(),
        ),
    );
    let response = ui.interact(full_bar_rect, scrollbar_id, egui::Sense::click_and_drag());
    let bar_hovered = response.hovered() || response.dragged();
    let hover_progress = ui
        .ctx()
        .animate_bool_responsive(scrollbar_id.with("hover"), bar_hovered);
    let displayed_width =
        scroll_style.floating_width + (full_width - scroll_style.floating_width) * hover_progress;
    let outer_scroll_rect = egui::Rect::from_min_max(
        full_bar_rect.min,
        egui::pos2(
            full_bar_rect.left() + displayed_width,
            full_bar_rect.bottom(),
        ),
    );

    let handle_height = (viewport_rect.height() * viewport_rect.height() / content_height)
        .max(scroll_style.handle_min_length)
        .min(viewport_rect.height());
    let travel = (viewport_rect.height() - handle_height).max(0.0);
    let handle_top = viewport_rect.top() + travel * (*offset / max_offset);
    let mut handle_rect = egui::Rect::from_min_size(
        egui::pos2(outer_scroll_rect.left(), handle_top),
        Vec2::new(outer_scroll_rect.width(), handle_height),
    );

    if response.drag_started() || response.clicked() {
        if let Some(pointer) = response.interact_pointer_pos() {
            *drag_grab = Some(if handle_rect.contains(pointer) {
                pointer.y - handle_rect.top()
            } else {
                handle_height * 0.5
            });
        }
    }
    if let (Some(grab), Some(pointer)) = (*drag_grab, response.interact_pointer_pos()) {
        if travel > 0.0 {
            *offset = ((pointer.y - grab - viewport_rect.top()) / travel * max_offset)
                .clamp(0.0, max_offset);
            ui.ctx().request_repaint();
        }
    }
    if !ui.input(|input| input.pointer.primary_down()) {
        *drag_grab = None;
    }

    if ui.rect_contains_pointer(viewport_rect) || response.hovered() {
        let scroll_delta = ui.input(|input| input.smooth_scroll_delta.y);
        if scroll_delta != 0.0 {
            *offset = (*offset - scroll_delta).clamp(0.0, max_offset);
            ui.ctx().request_repaint();
        }
    }

    let handle_hovered = response.hovered()
        && ui.input(|input| {
            input
                .pointer
                .latest_pos()
                .is_some_and(|pointer| handle_rect.contains(pointer))
        });
    let visuals = if response.is_pointer_button_down_on() {
        &ui.visuals().widgets.active
    } else if handle_hovered {
        &ui.visuals().widgets.hovered
    } else {
        &ui.visuals().widgets.inactive
    };
    let viewport_hovered = ui.rect_contains_pointer(viewport_rect);
    let viewport_hover_progress = ui
        .ctx()
        .animate_bool_responsive(scrollbar_id.with("viewport_hover"), viewport_hovered);
    let handle_opacity = if bar_hovered {
        scroll_style.interact_handle_opacity
    } else {
        scroll_style.dormant_handle_opacity
            + (scroll_style.active_handle_opacity - scroll_style.dormant_handle_opacity)
                * viewport_hover_progress
    };
    let background_opacity = if bar_hovered {
        scroll_style.interact_background_opacity
    } else if viewport_hovered {
        scroll_style.active_background_opacity
    } else {
        scroll_style.dormant_background_opacity
    };
    let handle_color = if scroll_style.foreground_color {
        visuals.fg_stroke.color
    } else {
        visuals.bg_fill
    };

    ui.painter().rect_filled(
        outer_scroll_rect,
        visuals.rounding,
        ui.visuals()
            .extreme_bg_color
            .gamma_multiply(background_opacity),
    );
    handle_rect.set_left(outer_scroll_rect.left());
    handle_rect.set_right(outer_scroll_rect.right());
    ui.painter().rect_filled(
        handle_rect,
        visuals.rounding,
        handle_color.gamma_multiply(handle_opacity),
    );
}

fn preview_profile_order(profiles: &[String], dragging: Option<(&str, usize)>) -> Vec<String> {
    let Some((dragged_profile, insertion_index)) = dragging else {
        return profiles.to_vec();
    };
    let Some(source_index) = profiles
        .iter()
        .position(|profile| profile == dragged_profile)
    else {
        return profiles.to_vec();
    };
    let mut preview = profiles.to_vec();
    let dragged_profile = preview.remove(source_index);
    preview.insert(insertion_index.min(preview.len()), dragged_profile);
    preview
}

fn profile_bind_width(content_width: f32, has_clear_action: bool) -> f32 {
    if has_clear_action {
        (content_width - PROFILE_BIND_CLEAR_WIDTH - PROFILE_BIND_GAP).max(0.0)
    } else {
        content_width.max(0.0)
    }
}

#[cfg(test)]
fn profile_tile_content_height() -> f32 {
    PROFILE_TILE_VERTICAL_PADDING * 2.0
        + PROFILE_TITLE_HEIGHT
        + PROFILE_TITLE_TO_BIND_GAP
        + PROFILE_BIND_HEIGHT
}

fn profile_grid_slot_rect(grid_rect: egui::Rect, tile_width: f32, index: usize) -> egui::Rect {
    let column = index % PROFILE_GRID_COLUMNS;
    let row = index / PROFILE_GRID_COLUMNS;
    let offset = Vec2::new(
        column as f32 * (tile_width + PROFILE_TILE_GAP),
        row as f32 * (PROFILE_TILE_HEIGHT + PROFILE_TILE_GAP),
    );
    egui::Rect::from_min_size(
        grid_rect.min + offset,
        Vec2::new(tile_width, PROFILE_TILE_HEIGHT),
    )
}

fn profile_grid_insertion_index(
    grid_rect: egui::Rect,
    tile_width: f32,
    pointer: egui::Pos2,
    profile_count: usize,
) -> usize {
    if profile_count <= 1 {
        return 0;
    }
    let column = ((pointer.x - grid_rect.left()) / (tile_width + PROFILE_TILE_GAP))
        .floor()
        .max(0.0) as usize;
    let row = ((pointer.y - grid_rect.top()) / (PROFILE_TILE_HEIGHT + PROFILE_TILE_GAP))
        .floor()
        .max(0.0) as usize;
    (row * PROFILE_GRID_COLUMNS + column.min(PROFILE_GRID_COLUMNS - 1)).min(profile_count - 1)
}

#[cfg(test)]
mod profile_grid_tests {
    use super::{
        footer_label_position, footer_layout_height, preview_profile_order, profile_bind_width,
        profile_tile_content_height, profile_tile_layout, render_bind_button,
        render_profile_clear_bind_button, setup_custom_styles, sync_modal_detail, sync_modal_title,
        PROFILE_BIND_HEIGHT, PROFILE_TILE_HEIGHT,
    };
    use crate::device_sync::{SyncProgress, SyncStage};

    #[test]
    fn dragging_a_profile_previews_a_shifted_row_major_order() {
        let profiles = vec![
            "AK47".to_string(),
            "LR300".to_string(),
            "P250".to_string(),
            "M92".to_string(),
        ];

        assert_eq!(
            preview_profile_order(&profiles, Some(("AK47", 2))),
            vec!["LR300", "P250", "AK47", "M92"]
        );
    }

    #[test]
    fn modal_copy_uses_the_restore_phase_and_byte_count() {
        let progress = SyncProgress::transfer(SyncStage::Restoring, 180, 540);

        assert_eq!(sync_modal_title(&progress), "RESTORING CONTROLLER STATE");
        assert_eq!(sync_modal_detail(&progress), "180 B / 540 B");
    }

    #[test]
    fn idle_progress_does_not_block_dashboard_interaction() {
        assert!(!SyncProgress::idle().blocks_interaction());
    }

    #[test]
    fn assigned_bind_keeps_space_for_its_clear_action_inside_the_tile() {
        assert_eq!(profile_bind_width(140.0, false), 140.0);
        assert_eq!(profile_bind_width(140.0, true), 116.0);
    }

    #[test]
    fn profile_tile_content_never_exceeds_its_fixed_grid_height() {
        assert!(profile_tile_content_height() <= PROFILE_TILE_HEIGHT);
    }

    #[test]
    fn profile_tile_has_a_clear_lower_inset_below_its_bind_control() {
        let tile_rect = egui::Rect::from_min_size(
            egui::pos2(10.0, 20.0),
            egui::vec2(160.0, PROFILE_TILE_HEIGHT),
        );
        let layout = profile_tile_layout(tile_rect, true);

        assert!(tile_rect.bottom() - layout.bind_rect.bottom() >= 12.0);
    }

    #[test]
    fn assigned_bind_and_clear_action_stay_inside_the_fixed_profile_tile() {
        let tile_rect = egui::Rect::from_min_size(
            egui::pos2(10.0, 20.0),
            egui::vec2(160.0, PROFILE_TILE_HEIGHT),
        );
        let layout = profile_tile_layout(tile_rect, true);

        assert_eq!(
            layout.bind_rect.height(),
            layout.clear_rect.unwrap().height()
        );
        assert_eq!(
            layout.bind_rect.center().y,
            layout.clear_rect.unwrap().center().y
        );
        assert!(layout.clear_rect.unwrap().right() <= tile_rect.right());
        assert!(layout.bind_rect.bottom() <= tile_rect.bottom());
    }

    #[test]
    fn clear_bind_button_renders_at_the_exact_bind_height() {
        let ctx = egui::Context::default();
        setup_custom_styles(&ctx);
        ctx.begin_frame(egui::RawInput::default());
        let mut bind_height = 0.0;
        let mut rendered_height = 0.0;
        egui::CentralPanel::default().show(&ctx, |ui| {
            bind_height =
                render_bind_button(ui, "A", egui::vec2(126.0, PROFILE_BIND_HEIGHT), false)
                    .rect
                    .height();
            let rect = egui::Rect::from_min_size(
                egui::pos2(20.0, 20.0),
                egui::vec2(18.0, PROFILE_BIND_HEIGHT),
            );
            rendered_height = render_profile_clear_bind_button(ui, rect).rect.height();
        });
        let output = ctx.end_frame();

        assert_eq!(rendered_height, bind_height);
        assert!(
            output
                .shapes
                .iter()
                .all(|shape| shape.clip_rect.height() > PROFILE_BIND_HEIGHT),
            "the clear button must share the tile viewport instead of clipping itself shorter"
        );
    }

    #[test]
    fn footer_label_uses_the_exact_center_of_the_empty_footer_area() {
        let footer_rect =
            egui::Rect::from_min_size(egui::pos2(12.0, 720.0), egui::vec2(700.0, 24.0));

        assert_eq!(footer_label_position(footer_rect), footer_rect.center());
    }

    #[test]
    fn footer_reserves_the_visible_bottom_margin_for_its_centered_label() {
        assert_eq!(footer_layout_height(0.0), 34.0);
        assert_eq!(footer_layout_height(8.0), 26.0);
    }
}

impl PeriphDashboard {
    fn game_selection_active(&self) -> bool {
        matches!(
            self.context_selection.in_flight_target(),
            Some(ContextRequest::Game(_))
        ) || matches!(
            self.context_selection.latest_target(),
            Some(ContextRequest::Game(_))
        )
    }

    fn input_mode_selection_active(&self) -> bool {
        matches!(
            self.context_selection.in_flight_target(),
            Some(ContextRequest::InputMode(_))
        ) || matches!(
            self.context_selection.latest_target(),
            Some(ContextRequest::InputMode(_))
        )
    }

    fn accept_async_game(&self, _game: GameId) -> bool {
        !self.game_selection_active()
    }

    fn accept_async_input_mode(&self, _mode: InputMode) -> bool {
        !self.input_mode_selection_active()
    }

    fn apply_controller_event(&mut self, event: ControllerEvent) {
        match event {
            ControllerEvent::Runtime(runtime) => {
                let previous_game = self.active_game;
                self.apply_runtime_status(
                    ControllerRuntimeStatus {
                        game: runtime.game,
                        input_mode: runtime.input_mode,
                        macro_enabled: runtime.macro_enabled,
                        streaming: runtime.streaming,
                        active_profile: runtime.active_profile,
                        crouching: runtime.crouching,
                        keyboard_crouch: runtime.keyboard_crouch,
                        keyboard_ads: runtime.keyboard_ads,
                        // Runtime events carry the authoritative state edges. The
                        // optional calculation counters are sampled explicitly
                        // from `PM1 RUNTIME` when diagnostics request them.
                        kinematic_last_us: None,
                        kinematic_max_us: None,
                        kinematic_late_ticks: None,
                        kinematic_total_ticks: None,
                        randomization_prepare_last_us: None,
                        randomization_prepare_max_us: None,
                    },
                    true,
                );
                if previous_game != self.active_game {
                    self.profile_status = "Controller context changed.".to_string();
                }
            }
            ControllerEvent::ApexRuntime(runtime) => {
                if self.active_game != GameId::Apex && self.accept_async_game(GameId::Apex) {
                    self.active_game = GameId::Apex;
                }
                if let Some(mode) = runtime
                    .input_mode
                    .filter(|mode| self.accept_async_input_mode(*mode))
                {
                    self.input_mode = mode;
                }
                self.apex_phase = runtime.phase;
                self.apex_jitter_active = runtime.jitter;
                self.apex_armor_armed = runtime.armor_armed;
                self.profile_status = format!(
                    "Apex controller phase {} · jitter {} · armor {}",
                    runtime.phase,
                    if runtime.jitter { "ON" } else { "OFF" },
                    if runtime.armor_armed {
                        "ARMED"
                    } else {
                        "READY"
                    },
                );
            }
            ControllerEvent::Parameter(parameter) => {
                let context = parameter
                    .context
                    .unwrap_or(if self.active_game == GameId::Apex {
                        ProtocolContext::Secondary
                    } else {
                        ProtocolContext::Primary
                    });
                self.hot_context_cache[context.wire_id() as usize]
                    .get_or_insert_with(BTreeMap::new)
                    .insert(parameter.key.clone(), parameter.value.clone());
                let active_context = if self.active_game == GameId::Apex {
                    ProtocolContext::Secondary
                } else {
                    ProtocolContext::Primary
                };
                if context == active_context && !self.game_selection_active() {
                    self.apply_controller_parameter(&parameter.key, &parameter.value);
                }
                self.console_log.push(
                    ConsoleSource::Sync,
                    ConsoleKind::Info,
                    format!("device parameter updated: {}", parameter.key),
                );
            }
            ControllerEvent::Host(host) => {
                self.console_log.push(
                    ConsoleSource::Sync,
                    ConsoleKind::Info,
                    format!(
                        "device host state: ready={} active={} addr={} iface={}",
                        host.ready, host.mouse_active, host.address, host.interface_number
                    ),
                );
            }
            ControllerEvent::BindCapture(capture) => {
                EventDispatcher::accept_bind_capture(capture.token, capture.label);
            }
            ControllerEvent::GamepadMapping(mapping) => {
                self.gamepad_binder
                    .accept_confirmed(mapping.snapshot.clone());
                self.console_log.push(
                    ConsoleSource::Sync,
                    ConsoleKind::Info,
                    format!(
                        "device mapping confirmed: revision {}",
                        mapping.snapshot.revision
                    ),
                );
            }
            ControllerEvent::GamepadCapture(capture) => {
                if self
                    .gamepad_binder
                    .accept_capture(capture.token, capture.source, capture.target)
                {
                    self.binding_capture = None;
                }
                self.console_log.push(
                    ConsoleSource::Sync,
                    ConsoleKind::Info,
                    format!(
                        "device mapping candidate: token {} target {} source {}",
                        capture.token,
                        capture.target.get(),
                        capture.source.get(),
                    ),
                );
            }
            ControllerEvent::Metadata {
                changed,
                game,
                input_mode,
                ..
            } => {
                let previous_game = self.active_game;
                if let Some(game) = game.filter(|game| self.accept_async_game(*game)) {
                    self.active_game = game;
                }
                if let Some(mode) = input_mode.filter(|mode| self.accept_async_input_mode(*mode)) {
                    self.input_mode = mode;
                }
                if previous_game != self.active_game {
                    self.profile_status = "Controller context changed.".to_string();
                }
                self.console_log.push(
                    ConsoleSource::Sync,
                    ConsoleKind::Info,
                    format!("device metadata changed: {changed}"),
                );
                self.profile_status = "Controller metadata changed; refresh available.".to_string();
            }
            ControllerEvent::Raw { kind, .. } => {
                self.console_log.push(
                    ConsoleSource::Sync,
                    ConsoleKind::Info,
                    format!("device event: {kind}"),
                );
            }
        }
    }

    fn apply_controller_parameter(&mut self, key: &str, value: &str) {
        fn flag(value: &str) -> Option<bool> {
            match value.trim() {
                "1" | "true" | "on" => Some(true),
                "0" | "false" | "off" => Some(false),
                _ => None,
            }
        }
        if key.starts_with("c1.f") {
            if self.apex_settings.apply_neutral_parameter(key, value) {
                self.profile_status = "Apex parameter synchronized.".to_string();
            }
            return;
        }
        let mut changed = false;
        match key {
            "gamepad_usb_toggle_bind" => {
                self.gamepad_usb_toggle_bind = app_state::normalize_bind(value);
                Some(())
            }
            "sensitivity" => value.parse::<f32>().ok().map(|v| {
                self.saved_control.control.sensitivity = v;
                changed = true;
            }),
            "ads_sensitivity" => value.parse::<f32>().ok().map(|v| {
                self.saved_control.control.ads_sensitivity = v;
                changed = true;
            }),
            "fov" => value.parse::<f32>().ok().map(|v| {
                self.saved_control.control.fov = v;
                changed = true;
            }),
            "crouch_enabled" => flag(value).map(|v| {
                self.saved_control.control.crouch_enabled = v;
                changed = true;
            }),
            "crouch_bind" => {
                self.saved_control.control.crouch_bind = app_state::normalize_bind(value);
                changed = true;
                Some(())
            }
            "joystick_enabled" => flag(value).map(|v| {
                self.saved_control.control.joystick_enabled = v;
                changed = true;
            }),
            "humanizer_enabled" => flag(value).map(|v| {
                self.saved_control.control.humanizer_enabled = v;
                changed = true;
            }),
            "humanizer_strength" => value.parse::<f32>().ok().map(|v| {
                self.saved_control.control.humanizer_strength = v;
                changed = true;
            }),
            "hipfire_en" => flag(value).map(|v| {
                self.saved_control.control.hipfire_enabled = v;
                changed = true;
            }),
            "stp_crouch" => value.parse::<f32>().ok().map(|v| {
                self.saved_control.control.crouch_timing_percent = v;
                changed = true;
            }),
            "stp_stand" => value.parse::<f32>().ok().map(|v| {
                self.saved_control.control.stand_timing_percent = v;
                changed = true;
            }),
            "cycle_bind" => {
                self.saved_control.control.profile_cycle_bind = app_state::normalize_bind(value);
                changed = true;
                Some(())
            }
            "toggle_bind" => {
                self.saved_control.control.macro_toggle_bind = app_state::normalize_bind(value);
                changed = true;
                Some(())
            }
            "ads_only" => flag(value).map(|v| {
                self.saved_control.control.ads_only_enabled = v;
                changed = true;
            }),
            "ads_bind" => {
                self.saved_control.control.ads_bind = app_state::normalize_bind(value);
                changed = true;
                Some(())
            }
            "active_weapon" => {
                if self
                    .pending_profile_selection
                    .as_deref()
                    .is_some_and(|pending| pending != value)
                {
                    // An older parameter event can be queued ahead of the
                    // acknowledgement for the latest profile click.  It is
                    // not authoritative while that click is pending.
                    return;
                }
                if self.profile_engine.profile(value).is_some() {
                    self.selected_profile = value.to_string();
                    self.saved_control.selected_weapon = Some(value.to_string());
                    if self.pending_profile_selection.as_deref() == Some(value) {
                        self.pending_profile_selection = None;
                    }
                    self.active_modules_scroll_offset = 0.0;
                    // A physical profile bind or wheel event can select a
                    // profile without passing through `select_profile`.
                    // Mirror that same controller-owned transition by
                    // applying the saved module state for the newly active
                    // profile; the hot shadow coalesces UI acknowledgements.
                    if self.active_game == GameId::Rust && self.connected {
                        self.device_sync.queue_profile_activation(
                            ProtocolContext::Primary,
                            &self.saved_control,
                            value,
                            true,
                        );
                    }
                    changed = true;
                }
                Some(())
            }
            "profile_order" => {
                if let Ok(order) = serde_json::from_str::<Vec<String>>(value) {
                    self.saved_control.profile_order = order;
                    changed = true;
                }
                Some(())
            }
            _ => {
                let Some(rest) = key.strip_prefix("w_") else {
                    return;
                };
                let Some((profile, field)) = rest.rsplit_once('_') else {
                    return;
                };
                let settings = self
                    .saved_control
                    .weapons
                    .entry(profile.to_string())
                    .or_default();
                match field {
                    "bind" => {
                        settings.activation_bind = app_state::normalize_bind(value);
                        changed = true;
                    }
                    "sight" => {
                        settings.sight = value.to_string();
                        changed = true;
                    }
                    "muzzle" => {
                        settings.muzzle = value.to_string();
                        settings.silencer = value.eq_ignore_ascii_case("Silencer");
                        settings.muzzle_boost = value.eq_ignore_ascii_case("Muzzle Boost");
                        changed = true;
                    }
                    "burst" => {
                        if let Some(v) = flag(value) {
                            settings.burst = v;
                            if v {
                                settings.gas = false;
                            }
                            changed = true;
                        }
                    }
                    "gas" => {
                        if let Some(v) = flag(value) {
                            settings.gas = v;
                            if v {
                                settings.burst = false;
                            }
                            changed = true;
                        }
                    }
                    "burst_delay" => {
                        if let Ok(v) = value.parse::<f32>() {
                            settings.burst_delay_multiplier = v.clamp(0.5, 10.0);
                            changed = true;
                        }
                    }
                    "extmag" => {
                        if let Some(v) = flag(value) {
                            settings.extended_mags = v;
                            changed = true;
                        }
                    }
                    "clicker" => {
                        if let Some(v) = flag(value) {
                            settings.auto_clicker = v;
                            changed = true;
                        }
                    }
                    "hipfire" => {
                        if let Ok(v) = value.parse::<f32>() {
                            settings.hipfire_multiplier = v;
                            changed = true;
                        }
                    }
                    "sil" => {
                        if let Some(v) = flag(value) {
                            settings.silencer = v;
                            changed = true;
                        }
                    }
                    "boost" => {
                        if let Some(v) = flag(value) {
                            settings.muzzle_boost = v;
                            changed = true;
                        }
                    }
                    _ => {}
                };
                Some(())
            }
        };
        if changed {
            self.saved_control.sanitize();
            self.profile_status = "Controller parameter synchronized.".to_string();
        }
    }
}

#[cfg(test)]
mod runtime_status_tests {
    use super::*;
    use std::sync::Arc;

    fn dashboard_fixture() -> PeriphDashboard {
        let profile_engine = ProfileEngine::from_bytes(include_bytes!(
            "../firmware/profile_packages/rust_universal_modules.pmfw"
        ))
        .expect("checked-in PMFW");
        let selected_profile = "SAR".to_string();
        let saved_control = SavedControlState {
            selected_weapon: Some(selected_profile.clone()),
            ..SavedControlState::default()
        };
        let bus = Arc::new(Mutex::new(BusInterface::create_instance()));
        let bus_abort = bus.lock().abort_handle();
        PeriphDashboard {
            state: Arc::new(Mutex::new(ControllerConfig::default())),
            bus,
            bus_abort,
            connected: true,
            disconnect_requested: false,
            detected_ports: Vec::new(),
            log_status: String::new(),
            page: DashboardPage::Control,
            vault_status: String::new(),
            selected_pack: None,
            pending_pack_delete: None,
            preset_draft: MacroPreset::default(),
            preset_status: String::new(),
            pending_preset_delete: None,
            loadout_draft: RustLoadout {
                name: "New Loadout".to_string(),
                base_profile: selected_profile.clone(),
                sight: "None".to_string(),
                muzzle: "None".to_string(),
                fire_mode: "Burst (3)".to_string(),
                hipfire_multiplier: 1.0,
                burst_delay_multiplier: 1.43,
                ..Default::default()
            },
            loadout_status: String::new(),
            pending_loadout_delete: None,
            profile_engine,
            rust_profile_firmware_cache: Some(device_sync::bundled_profile_firmware()),
            hot_context_cache: [None, None],
            selected_profile,
            pending_profile_selection: None,
            profile_status: String::new(),
            saved_control,
            binding_capture: None,
            binding_message: String::new(),
            gamepad_binder: GamepadBinderState::default(),
            gamepad_geometry: GamepadGeometry::load_embedded().expect("embedded Xbox 360 geometry"),
            gamepad_worker_receiver: None,
            profile_drag: None,
            profile_tile_positions: BTreeMap::new(),
            profile_scroll_offset: 0.0,
            profile_scroll_drag_grab: None,
            active_controls_scroll_offset: 0.0,
            active_controls_scroll_drag_grab: None,
            active_modules_scroll_offset: 0.0,
            active_modules_scroll_drag_grab: None,
            connection_log_scroll_offset: 0.0,
            connection_log_scroll_drag_grab: None,
            rename_dialog_profile: None,
            rename_dialog_draft: String::new(),
            rename_dialog_anchor: None,
            device_sync: DeviceSyncController::new(),
            runtime_status: None,
            console_log: ConsoleLog::new(),
            console_filter: ConsoleFilter::All,
            console_auto_scroll: true,
            console_scroll_offset: 0.0,
            console_scroll_drag_grab: None,
            active_game: GameId::Rust,
            input_mode: InputMode::Mouse,
            gamepad_usb_toggle_bind: "F8".to_string(),
            apex_settings: ApexSettings::default(),
            apex_phase: 0,
            apex_jitter_active: false,
            apex_armor_armed: false,
            context_selection: SelectionCoordinator::new(),
            context_refresh_warning: None,
            context_receiver: None,
            context_progress: Arc::new(Mutex::new(SyncProgress::idle())),
            connection_receiver: None,
            apex_action_binds_scroll_offset: 0.0,
            apex_action_binds_scroll_drag_grab: None,
            pattern_viewer: PatternViewerState::new(),
        }
    }

    #[test]
    fn console_line_keeps_multiline_payloads_on_one_wrappable_row() {
        assert_eq!(
            format_console_line("00:00:00.000", 7, "HID", "RX", "first\nsecond\r\nthird"),
            "00:00:00.000  0007  [HID / RX]  first ↵ second ↵ third",
        );
    }

    #[test]
    fn pause_status_updates_without_overwriting_pending_profile_selection() {
        let mut dashboard = dashboard_fixture();
        dashboard.device_sync.mark_changed(true);
        dashboard.apply_runtime_status(
            ControllerRuntimeStatus {
                game: None,
                input_mode: None,
                macro_enabled: false,
                streaming: false,
                active_profile: "T1_SMG".to_string(),
                crouching: false,
                keyboard_crouch: false,
                keyboard_ads: false,
                kinematic_last_us: None,
                kinematic_max_us: None,
                kinematic_late_ticks: None,
                kinematic_total_ticks: None,
                randomization_prepare_last_us: None,
                randomization_prepare_max_us: None,
            },
            false,
        );

        assert_eq!(dashboard.selected_profile, "SAR");
        assert_eq!(
            dashboard.saved_control.selected_weapon.as_deref(),
            Some("SAR")
        );
        assert_eq!(
            dashboard
                .runtime_status
                .as_ref()
                .map(|status| status.macro_enabled),
            Some(false)
        );
        assert_eq!(
            dashboard
                .runtime_status
                .as_ref()
                .map(|status| status.streaming),
            Some(false)
        );
    }

    #[test]
    fn stale_runtime_snapshot_does_not_roll_back_a_pending_profile_selection() {
        let mut dashboard = dashboard_fixture();
        dashboard.select_profile("AK47");
        assert_eq!(dashboard.pending_profile_selection.as_deref(), Some("AK47"));

        dashboard.apply_runtime_status(
            ControllerRuntimeStatus {
                game: None,
                input_mode: None,
                macro_enabled: true,
                streaming: false,
                active_profile: "SAR".to_string(),
                crouching: false,
                keyboard_crouch: false,
                keyboard_ads: false,
                kinematic_last_us: None,
                kinematic_max_us: None,
                kinematic_late_ticks: None,
                kinematic_total_ticks: None,
                randomization_prepare_last_us: None,
                randomization_prepare_max_us: None,
            },
            true,
        );

        assert_eq!(dashboard.selected_profile, "AK47");
        assert_eq!(dashboard.pending_profile_selection.as_deref(), Some("AK47"));

        dashboard.apply_runtime_status(
            ControllerRuntimeStatus {
                game: None,
                input_mode: None,
                macro_enabled: true,
                streaming: false,
                active_profile: "AK47".to_string(),
                crouching: false,
                keyboard_crouch: false,
                keyboard_ads: false,
                kinematic_last_us: None,
                kinematic_max_us: None,
                kinematic_late_ticks: None,
                kinematic_total_ticks: None,
                randomization_prepare_last_us: None,
                randomization_prepare_max_us: None,
            },
            true,
        );
        assert_eq!(dashboard.pending_profile_selection, None);
        assert_eq!(dashboard.selected_profile, "AK47");
    }

    #[test]
    fn stale_active_profile_parameter_does_not_roll_back_a_pending_selection() {
        let mut dashboard = dashboard_fixture();
        dashboard.select_profile("AK47");
        dashboard.apply_controller_parameter("active_weapon", "SAR");
        assert_eq!(dashboard.selected_profile, "AK47");
        assert_eq!(dashboard.pending_profile_selection.as_deref(), Some("AK47"));
        dashboard.apply_controller_parameter("active_weapon", "AK47");
        assert_eq!(dashboard.pending_profile_selection, None);
    }

    #[test]
    fn cancelled_context_worker_cannot_change_the_active_game() {
        let mut dashboard = dashboard_fixture();
        let ticket = dashboard
            .context_selection
            .request(ContextRequest::Game(GameId::Apex))
            .unwrap();
        dashboard.context_selection.cancel();

        let next = dashboard.apply_context_worker_result(ContextWorkerResult {
            ticket,
            refresh: ContextRefresh::Ready(ContextReadyPayload::default()),
        });

        assert_eq!(next, None);
        assert_eq!(dashboard.active_game, GameId::Rust);
    }

    #[test]
    fn confirmed_game_survives_a_settings_refresh_failure() {
        let mut dashboard = dashboard_fixture();
        let ticket = dashboard
            .context_selection
            .request(ContextRequest::Game(GameId::Apex))
            .unwrap();

        let next = dashboard.apply_context_worker_result(ContextWorkerResult {
            ticket,
            refresh: ContextRefresh::Degraded {
                cached_hot_parameters: None,
                error: "temporary L timeout".to_string(),
            },
        });

        assert_eq!(next, None);
        assert_eq!(dashboard.active_game, GameId::Apex);
        assert_eq!(
            dashboard.context_refresh_warning.as_deref(),
            Some("temporary L timeout")
        );
    }

    #[test]
    fn intermediate_context_result_starts_latest_intent_without_ui_rollback() {
        let mut dashboard = dashboard_fixture();
        let apex = dashboard
            .context_selection
            .request(ContextRequest::Game(GameId::Apex))
            .unwrap();
        assert_eq!(
            dashboard
                .context_selection
                .request(ContextRequest::Game(GameId::Rust)),
            None
        );

        let next = dashboard
            .apply_context_worker_result(ContextWorkerResult {
                ticket: apex,
                refresh: ContextRefresh::Ready(ContextReadyPayload::default()),
            })
            .expect("latest Rust intent must start next");

        assert_eq!(next.target, ContextRequest::Game(GameId::Rust));
        assert_eq!(dashboard.active_game, GameId::Rust);
    }

    #[test]
    fn asynchronous_runtime_cannot_change_game_during_local_selection() {
        let mut dashboard = dashboard_fixture();
        dashboard
            .context_selection
            .request(ContextRequest::Game(GameId::Apex))
            .unwrap();

        dashboard.apply_runtime_status(
            ControllerRuntimeStatus {
                game: Some(GameId::Apex),
                input_mode: None,
                macro_enabled: true,
                streaming: false,
                active_profile: String::new(),
                crouching: false,
                keyboard_crouch: false,
                keyboard_ads: false,
                kinematic_last_us: None,
                kinematic_max_us: None,
                kinematic_late_ticks: None,
                kinematic_total_ticks: None,
                randomization_prepare_last_us: None,
                randomization_prepare_max_us: None,
            },
            false,
        );

        assert_eq!(dashboard.active_game, GameId::Rust);
    }

    #[test]
    fn hipfire_is_not_a_global_active_control() {
        let source = include_str!("main.rs");
        let controls = source
            .split("fn render_controls_content")
            .nth(1)
            .and_then(|body| body.split("fn render_bind_button").next())
            .expect("active controls renderer");
        assert!(controls.contains("Hip-fire mode"));
        assert!(!controls.contains("control.hipfire_multiplier"));
        assert!(source.contains("Hip-fire modifier"));
    }

    #[test]
    fn hot_mutations_queue_parameters_without_marking_the_archive_dirty() {
        let mut dashboard = dashboard_fixture();
        dashboard.saved_control.control.sensitivity = 1.25;

        dashboard.persist_hot_control_state();

        assert!(!dashboard.device_sync.archive_needs_upload());
        assert!(dashboard
            .device_sync
            .pending_hot_parameters()
            .iter()
            .any(|change| change.key == "sensitivity" && change.value == "1.25"));
    }

    #[test]
    fn structural_mutations_still_mark_the_archive_dirty() {
        let mut dashboard = dashboard_fixture();

        dashboard.persist_control_state();

        assert!(dashboard.device_sync.archive_needs_upload());
    }

    #[test]
    fn disconnect_request_immediately_releases_the_dashboard_while_the_bus_is_busy() {
        let mut dashboard = dashboard_fixture();
        let bus = dashboard.bus.clone();
        let guard = bus.lock();

        dashboard.request_disconnect();

        assert!(
            !dashboard.connected,
            "Disconnect must not wait for an archive worker"
        );
        assert!(!dashboard.state.lock().is_attached);
        assert!(
            dashboard.disconnect_requested,
            "physical handle cleanup continues in the background"
        );
        assert!(
            dashboard.bus_abort.is_requested(),
            "in-flight transport operations must be cancelled"
        );

        drop(guard);
        dashboard.process_pending_disconnect();

        assert!(!dashboard.connected);
        assert!(!dashboard.disconnect_requested);
        assert!(!dashboard.state.lock().is_attached);
        assert!(
            dashboard.bus_abort.is_requested(),
            "cancel generation stays armed until the next attach"
        );
    }
}

fn footer_label_position(footer_rect: egui::Rect) -> egui::Pos2 {
    footer_rect.center()
}

fn footer_layout_height(bottom_frame_margin: f32) -> f32 {
    FOOTER_CONTENT_HEIGHT + CONTROL_FRAME_MARGIN - bottom_frame_margin
}

fn format_console_elapsed(elapsed_ms: u64) -> String {
    let hours = elapsed_ms / 3_600_000;
    let minutes = (elapsed_ms / 60_000) % 60;
    let seconds = (elapsed_ms / 1_000) % 60;
    let millis = elapsed_ms % 1_000;
    format!("{hours:02}:{minutes:02}:{seconds:02}.{millis:03}")
}

fn format_console_line(
    elapsed: &str,
    sequence: u64,
    source: &str,
    kind: &str,
    text: &str,
) -> String {
    let display_text = text.replace('\r', "").replace('\n', " ↵ ");
    format!("{elapsed}  {sequence:04}  [{source} / {kind}]  {display_text}")
}

fn render_panel_card<F>(
    ui: &mut egui::Ui,
    title: &str,
    description: &str,
    min_content_height: f32,
    content: F,
    app: &mut PeriphDashboard,
) where
    F: FnOnce(&mut egui::Ui, &mut PeriphDashboard),
{
    render_panel_card_impl(
        ui,
        title,
        description,
        min_content_height,
        false,
        content,
        app,
    );
}

/// Render two cards inside the exact width of their parent. `Ui::columns`
/// adds item spacing after each column, which makes the final card overflow
/// the centered shell by one gap. Allocating the gap-aware widths explicitly
/// keeps the header, profile library, and lower cards on the same edges.
fn render_two_column_row<L, R>(
    ui: &mut egui::Ui,
    fill_height: bool,
    left: L,
    right: R,
    app: &mut PeriphDashboard,
) where
    L: FnOnce(&mut egui::Ui, &mut PeriphDashboard),
    R: FnOnce(&mut egui::Ui, &mut PeriphDashboard),
{
    let gap = ui.spacing().item_spacing.x;
    let column_width = ((ui.available_width() - gap).max(0.0)) / 2.0;
    let row_height = if fill_height {
        ui.available_height().max(0.0)
    } else {
        0.0
    };
    ui.horizontal_top(|row| {
        row.allocate_ui_with_layout(
            Vec2::new(column_width, row_height),
            egui::Layout::top_down(egui::Align::Min),
            |column| left(column, app),
        );
        row.allocate_ui_with_layout(
            Vec2::new(column_width, row_height),
            egui::Layout::top_down(egui::Align::Min),
            |column| right(column, app),
        );
    });
}

fn render_fill_panel_card<F>(
    ui: &mut egui::Ui,
    title: &str,
    description: &str,
    min_content_height: f32,
    content: F,
    app: &mut PeriphDashboard,
) where
    F: FnOnce(&mut egui::Ui, &mut PeriphDashboard),
{
    render_panel_card_impl(
        ui,
        title,
        description,
        min_content_height,
        true,
        content,
        app,
    );
}

fn render_panel_card_impl<F>(
    ui: &mut egui::Ui,
    title: &str,
    description: &str,
    min_content_height: f32,
    fill_remaining_height: bool,
    content: F,
    app: &mut PeriphDashboard,
) where
    F: FnOnce(&mut egui::Ui, &mut PeriphDashboard),
{
    Frame::default()
        .fill(SURFACE)
        .stroke(Stroke::new(1.0, BORDER))
        .rounding(Rounding::same(7.0))
        .inner_margin(Margin::same(13.0))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(RichText::new(title).size(13.0).strong().color(TEXT));
            ui.label(RichText::new(description).size(11.0).color(MUTED));
            ui.add_space(7.0);
            ui.separator();
            ui.add_space(8.0);
            let content_top = ui.cursor().top();
            let remaining_height = ui.available_height();
            content(ui, app);
            let used_height = ui.cursor().top() - content_top;
            let target_height = if fill_remaining_height {
                min_content_height.max(remaining_height)
            } else {
                min_content_height
            };
            if used_height < target_height {
                ui.add_space(target_height - used_height);
            }
        });
}

fn render_status_pill(ui: &mut egui::Ui, text: &str, active: bool) {
    let color = if active {
        Color32::from_rgb(74, 220, 156)
    } else {
        Color32::from_rgb(130, 149, 180)
    };
    Frame::default()
        .fill(Color32::from_rgb(14, 27, 43))
        .stroke(Stroke::new(
            1.0,
            if active {
                Color32::from_rgb(39, 129, 101)
            } else {
                BORDER
            },
        ))
        .rounding(Rounding::same(12.0))
        .inner_margin(Margin::symmetric(10.0, 5.0))
        .show(ui, |ui| {
            ui.horizontal(|ui| {
                let (dot, _) = ui.allocate_exact_size(Vec2::new(6.0, 10.0), egui::Sense::hover());
                ui.painter().circle_filled(dot.center(), 2.0, color);
                ui.label(RichText::new(text).size(10.0).strong().color(color));
            });
        });
}

fn render_profile_marker(ui: &mut egui::Ui, selected: bool) {
    let (rect, _) = ui.allocate_exact_size(Vec2::new(13.0, 16.0), egui::Sense::hover());
    paint_profile_marker(ui.painter(), rect, selected);
}

fn paint_profile_marker(painter: &egui::Painter, rect: egui::Rect, selected: bool) {
    let center = rect.center();
    if selected {
        painter.add(egui::Shape::convex_polygon(
            vec![
                egui::pos2(center.x, center.y - 4.0),
                egui::pos2(center.x + 4.0, center.y),
                egui::pos2(center.x, center.y + 4.0),
                egui::pos2(center.x - 4.0, center.y),
            ],
            ACCENT_BRIGHT,
            Stroke::NONE,
        ));
    } else {
        painter.circle_stroke(center, 3.5, Stroke::new(1.2, MUTED));
    }
}

#[derive(Clone, Copy)]
struct ProfileTileLayout {
    marker_rect: egui::Rect,
    title_rect: egui::Rect,
    bind_rect: egui::Rect,
    clear_rect: Option<egui::Rect>,
}

fn profile_tile_layout(tile_rect: egui::Rect, has_clear_action: bool) -> ProfileTileLayout {
    let content_rect = tile_rect.shrink2(Vec2::new(8.0, PROFILE_TILE_VERTICAL_PADDING));
    let marker_rect =
        egui::Rect::from_min_size(content_rect.min, Vec2::new(13.0, PROFILE_TITLE_HEIGHT));
    let title_rect = egui::Rect::from_min_max(
        egui::pos2(marker_rect.right() + 6.0, content_rect.top()),
        egui::pos2(
            content_rect.right(),
            content_rect.top() + PROFILE_TITLE_HEIGHT,
        ),
    );
    let bind_top = content_rect.top() + PROFILE_TITLE_HEIGHT + PROFILE_TITLE_TO_BIND_GAP;
    let bind_width = profile_bind_width(content_rect.width(), has_clear_action);
    let bind_rect = egui::Rect::from_min_size(
        egui::pos2(content_rect.left(), bind_top),
        Vec2::new(bind_width, PROFILE_BIND_HEIGHT),
    );
    let clear_rect = has_clear_action.then(|| {
        egui::Rect::from_min_size(
            egui::pos2(bind_rect.right() + PROFILE_BIND_GAP, bind_top),
            Vec2::new(PROFILE_BIND_CLEAR_WIDTH, PROFILE_BIND_HEIGHT),
        )
    });
    ProfileTileLayout {
        marker_rect,
        title_rect,
        bind_rect,
        clear_rect,
    }
}

fn paint_profile_tile_shell(ui: &egui::Ui, tile_rect: egui::Rect, fill: Color32, stroke: Stroke) {
    ui.painter()
        .rect_filled(tile_rect, Rounding::same(5.0), fill);
    ui.painter()
        .rect_stroke(tile_rect, Rounding::same(5.0), stroke);
}

fn paint_profile_title(ui: &egui::Ui, title_rect: egui::Rect, display_name: &str, color: Color32) {
    ui.painter().with_clip_rect(title_rect).text(
        egui::pos2(title_rect.left(), title_rect.center().y),
        egui::Align2::LEFT_CENTER,
        display_name,
        FontId::proportional(11.5),
        color,
    );
}

fn render_profile_tile(
    ui: &mut egui::Ui,
    profile_id: &str,
    display_name: &str,
    binding: &str,
    selected: bool,
    capturing: bool,
) -> ProfileTileEvents {
    let tile_rect = ui.max_rect();
    let card_response = ui.interact(
        tile_rect,
        egui::Id::new(("profile_tile", profile_id)),
        egui::Sense::click_and_drag(),
    );
    if card_response.hovered() {
        ui.output_mut(|output| output.cursor_icon = egui::CursorIcon::PointingHand);
    }
    let mut events = ProfileTileEvents {
        select: card_response.clicked(),
        start_drag: card_response.drag_started(),
        ..Default::default()
    };
    card_response.context_menu(|menu_ui| {
        menu_ui.set_min_width(156.0);
        if menu_ui
            .add_sized(
                Vec2::new(menu_ui.available_width(), 26.0),
                egui::Button::new(
                    RichText::new("RENAME PROFILE")
                        .size(10.0)
                        .strong()
                        .color(ACCENT_BRIGHT),
                )
                .fill(SURFACE_RAISED)
                .stroke(Stroke::new(1.0, BORDER)),
            )
            .clicked()
        {
            events.rename = true;
            menu_ui.close_menu();
        }
    });

    let has_clear_action = binding != "Unbound";
    let layout = profile_tile_layout(tile_rect, has_clear_action);
    let hovered = card_response.hovered();
    let fill = if selected {
        Color32::from_rgb(19, 55, 99)
    } else if hovered {
        Color32::from_rgb(20, 35, 57)
    } else {
        SURFACE_RAISED
    };
    let stroke = Stroke::new(
        if selected { 1.4 } else { 1.0 },
        if selected {
            ACCENT_BRIGHT
        } else if hovered {
            Color32::from_rgb(54, 83, 124)
        } else {
            Color32::from_rgb(35, 53, 79)
        },
    );
    paint_profile_tile_shell(ui, tile_rect, fill, stroke);
    paint_profile_marker(ui.painter(), layout.marker_rect, selected);
    paint_profile_title(
        ui,
        layout.title_rect,
        display_name,
        if selected {
            TEXT
        } else {
            Color32::from_rgb(210, 222, 241)
        },
    );

    let bind_label = if capturing { "PRESS KEY" } else { binding };
    let mut bind_ui = ui.child_ui(
        layout.bind_rect,
        egui::Layout::left_to_right(egui::Align::Center),
        None,
    );
    // Keep the profile bind controls inside both the tile and the ScrollArea
    // viewport. Using only `tile_rect` let scrolled-off bind fields paint
    // above the Profile Library card.
    bind_ui.set_clip_rect(tile_rect.intersect(ui.clip_rect()));
    if render_bind_button(&mut bind_ui, bind_label, layout.bind_rect.size(), capturing).clicked() {
        events.begin_bind_capture = true;
    }
    if let Some(clear_rect) = layout.clear_rect {
        if render_profile_clear_bind_button(ui, clear_rect).clicked() {
            events.clear_bind = true;
        }
    }
    events
}

#[allow(dead_code)]
fn render_profile_tile_legacy(
    ui: &mut egui::Ui,
    profile_id: &str,
    display_name: &str,
    binding: &str,
    selected: bool,
    capturing: bool,
) -> ProfileTileEvents {
    ui.set_width(ui.available_width());
    ui.set_height(PROFILE_TILE_HEIGHT);
    let tile_rect = ui.max_rect();
    let card_response = ui.interact(
        tile_rect,
        egui::Id::new(("profile_tile", profile_id)),
        egui::Sense::click_and_drag(),
    );
    if card_response.hovered() {
        ui.output_mut(|output| output.cursor_icon = egui::CursorIcon::PointingHand);
    }
    let mut events = ProfileTileEvents {
        select: card_response.clicked(),
        start_drag: card_response.drag_started(),
        ..Default::default()
    };
    card_response.context_menu(|menu_ui| {
        menu_ui.set_min_width(156.0);
        if menu_ui
            .add_sized(
                Vec2::new(menu_ui.available_width(), 26.0),
                egui::Button::new(
                    RichText::new("RENAME PROFILE")
                        .size(10.0)
                        .strong()
                        .color(ACCENT_BRIGHT),
                )
                .fill(SURFACE_RAISED)
                .stroke(Stroke::new(1.0, BORDER)),
            )
            .clicked()
        {
            events.rename = true;
            menu_ui.close_menu();
        }
    });
    let tile_width = tile_rect.width();
    let inner_width = (tile_width - 16.0).max(0.0);
    let has_clear_action = binding != "Unbound";
    let hovered = card_response.hovered();
    Frame::default()
        .fill(if selected {
            Color32::from_rgb(19, 55, 99)
        } else if hovered {
            Color32::from_rgb(20, 35, 57)
        } else {
            SURFACE_RAISED
        })
        .stroke(Stroke::new(
            if selected { 1.4 } else { 1.0 },
            if selected {
                ACCENT_BRIGHT
            } else if hovered {
                Color32::from_rgb(54, 83, 124)
            } else {
                Color32::from_rgb(35, 53, 79)
            },
        ))
        .rounding(Rounding::same(5.0))
        .inner_margin(Margin::symmetric(8.0, PROFILE_TILE_VERTICAL_PADDING))
        .show(ui, |content_ui| {
            content_ui.set_width(inner_width);
            content_ui.spacing_mut().item_spacing.y = 0.0;
            content_ui.allocate_ui_with_layout(
                Vec2::new(inner_width, PROFILE_TITLE_HEIGHT),
                egui::Layout::left_to_right(egui::Align::Center),
                |row_ui| {
                    render_profile_marker(row_ui, selected);
                    let title_width = row_ui.available_width().max(0.0);
                    row_ui.allocate_ui_with_layout(
                        Vec2::new(title_width, PROFILE_TITLE_HEIGHT),
                        egui::Layout::left_to_right(egui::Align::Center),
                        |title_ui| {
                            title_ui.add(
                                egui::Label::new(
                                    RichText::new(display_name).size(11.5).strong().color(
                                        if selected {
                                            TEXT
                                        } else {
                                            Color32::from_rgb(210, 222, 241)
                                        },
                                    ),
                                )
                                .truncate(),
                            );
                        },
                    );
                },
            );
            content_ui.add_space(PROFILE_TITLE_TO_BIND_GAP);
            content_ui.allocate_ui_with_layout(
                Vec2::new(inner_width, PROFILE_BIND_HEIGHT),
                egui::Layout::left_to_right(egui::Align::Center),
                |row_ui| {
                    row_ui.spacing_mut().item_spacing.x = PROFILE_BIND_GAP;
                    let bind_label = if capturing { "PRESS KEY" } else { binding };
                    let bind_width = profile_bind_width(inner_width, has_clear_action);
                    if render_bind_button(
                        row_ui,
                        bind_label,
                        Vec2::new(bind_width, PROFILE_BIND_HEIGHT),
                        capturing,
                    )
                    .clicked()
                    {
                        events.begin_bind_capture = true;
                    }
                    if has_clear_action
                        && row_ui
                            .add_sized(
                                Vec2::new(PROFILE_BIND_CLEAR_WIDTH, PROFILE_BIND_HEIGHT),
                                egui::Button::new(
                                    RichText::new("×")
                                        .size(13.0)
                                        .color(Color32::from_rgb(255, 150, 160)),
                                )
                                .fill(SURFACE)
                                .stroke(Stroke::new(1.0, BORDER)),
                            )
                            .on_hover_text("Clear bind")
                            .clicked()
                    {
                        events.clear_bind = true;
                    }
                },
            );
        });
    events
}

fn render_profile_drag_preview(
    ui: &mut egui::Ui,
    tile_width: f32,
    display_name: &str,
    binding: &str,
) {
    let (tile_rect, _) = ui.allocate_exact_size(
        Vec2::new(tile_width, PROFILE_TILE_HEIGHT),
        egui::Sense::hover(),
    );
    let has_clear_action = binding != "Unbound";
    let layout = profile_tile_layout(tile_rect, has_clear_action);
    paint_profile_tile_shell(
        ui,
        tile_rect,
        Color32::from_rgb(24, 65, 113),
        Stroke::new(1.5, ACCENT_BRIGHT),
    );
    paint_profile_marker(ui.painter(), layout.marker_rect, true);
    paint_profile_title(ui, layout.title_rect, display_name, TEXT);
    let mut bind_ui = ui.child_ui(
        layout.bind_rect,
        egui::Layout::left_to_right(egui::Align::Center),
        None,
    );
    bind_ui.set_clip_rect(tile_rect);
    let _ = render_bind_button(&mut bind_ui, binding, layout.bind_rect.size(), false);
    if let Some(clear_rect) = layout.clear_rect {
        let _ = ui.put(
            clear_rect,
            egui::Button::new("\u{00d7}")
                .fill(SURFACE)
                .stroke(Stroke::new(1.0, BORDER)),
        );
    }
}
