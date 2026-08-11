#[test]
fn keyboard_packet_has_a_distinct_start_and_crc_path() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c").unwrap();
    assert!(source.contains("KEYBOARD_PACKET_START"));
    assert!(source.contains("hid_keyboard_output_set"));
    assert!(source.contains("hid_keyboard_output_retry"));
    assert!(!source.contains("keyboard_idle_sent"));
    assert!(source.contains("ring_flush(&mi01_rx_ring)"));
}

#[test]
fn rp2040_receives_physical_hid_on_uart1_with_rts_cts() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c").unwrap();
    assert!(source.contains("HID_UART_TX_PIN = 4"));
    assert!(source.contains("HID_UART_RX_PIN = 5"));
    assert!(source.contains("HID_UART_CTS_PIN = 6"));
    assert!(source.contains("HID_UART_RTS_PIN = 7"));
    assert!(source.contains("uart_set_hw_flow(HID_UART, true, true)"));
    assert!(source.contains("receive_hid_uart"));
}

#[test]
fn physical_hid_uses_the_dedicated_flow_controlled_uart() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    assert!(source.contains("static constexpr uart_port_t HID_UART = UART_NUM_2"));
    assert!(source.contains("HID_UART_TX_PIN = 16"));
    assert!(source.contains("HID_UART_RX_PIN = 15"));
    assert!(source.contains("HID_UART_RTS_PIN = 14"));
    assert!(source.contains("HID_UART_CTS_PIN = 13"));
    assert!(source.contains("hid_uart_config.flow_ctrl = UART_HW_FLOWCTRL_CTS_RTS"));
    assert!(source.contains("write_hid_uart(packet, sizeof(packet))"));
    assert!(source.contains("write_rp_uart(packet, 5 + payload_length)"));
    assert!(source.contains(
        "if (HID_UART_USE_LEGACY_FALLBACK ||\n        dedicated_hid_link_ready.load"
    ));
    assert!(!source.contains("uxQueueSpacesAvailable(rp_responses)"));
}

#[test]
fn transfer_error_neutralizes_and_schedules_local_endpoint_recovery() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    assert!(source.contains("recover_from_transfer_error(role, handle)"));
    assert!(source.contains("neutralize_hid_role(role, false)"));
    assert!(source.contains("recovery.pending = true"));
    assert!(source.contains("hid_host_device_stop(handle)"));
    assert!(source.contains("hid_host_device_start(handle)"));
    assert!(source.contains("HID_TRANSFER_RECOVERY_MAX_ATTEMPTS = 3"));
    assert!(source.contains("runtime_root_recovery_requested.store(true"));
}

#[test]
fn gaming_mouse_keyboard_interface_cannot_block_the_real_keyboard() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    assert!(source.contains("MAX_KEYBOARD_INTERFACES = 4"));
    assert!(source.contains("active_keyboards[MAX_KEYBOARD_INTERFACES]"));
    assert!(source.contains("physical_keyboard_sources[MAX_KEYBOARD_INTERFACES]"));
    assert!(source.contains("hid_keyboard_merge_sources(physical_keyboard_sources"));
    assert!(source.contains("keyboard_address == mouse_address"));
}

#[test]
fn self_powered_hub_connect_event_waits_for_the_hid_client_without_delayed_root_power() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    let host_task = source
        .split("static void usb_host_task(void *arg)")
        .nth(1)
        .unwrap()
        .split("HostBridgeStatus host_bridge_status()")
        .next()
        .unwrap();
    let install = source.find("ESP_ERROR_CHECK(hid_host_install(&hid_config))").unwrap();
    let release_event_pump = source
        .find("xTaskNotifyGive(usb_host_task_handle)")
        .unwrap();
    assert!(source.contains(".root_port_unpowered = false"));
    let line_probe = source
        .split("static void sample_usb_line_state_before_host_install()")
        .nth(1)
        .unwrap()
        .split("static void usb_host_task")
        .next()
        .unwrap();
    assert!(line_probe.contains(".mode = GPIO_MODE_DISABLE"));
    assert!(line_probe.contains(".pull_up_en = GPIO_PULLUP_DISABLE"));
    assert!(!line_probe.contains("gpio_reset_pin(GPIO_NUM"));
    assert!(host_task.contains("ulTaskNotifyTake(pdTRUE, portMAX_DELAY)"));
    assert!(
        install < release_event_pump,
        "USB event pump was released before the HID client was registered"
    );
}

#[test]
fn bloody_auxiliary_mouse_cannot_claim_the_real_mouse_slot() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    assert!(source.contains("const bool bloody_auxiliary_mouse"));
    assert!(source.contains("protocol == HID_PROTOCOL_MOUSE && bloody_naraka"));
    assert!(source.contains("hid_lifecycle_role_t role = bloody_auxiliary_mouse"));
}

#[test]
fn startup_recovery_requires_a_keyboard_device_distinct_from_the_mouse() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    assert!(source.contains("separate_keyboard_device"));
    assert!(source.contains("active_keyboard_addrs[index] != active_mouse_addr"));
    assert!(source.contains("USB_STARTUP_MAX_RECOVERY_ATTEMPTS = 3"));
    assert!(source.contains("service_usb_startup_recovery()"));
}

#[test]
fn keyboard_lock_leds_use_a_coalesced_input_priority_reverse_path() {
    let rp = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c").unwrap();
    let esp = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    let protocol =
        std::fs::read_to_string("firmware/common/hid_keyboard_led_protocol.h").unwrap();
    let mailbox =
        std::fs::read_to_string("firmware/common/hid_keyboard_led_mailbox.c").unwrap();
    let report_descriptor = std::fs::read_to_string(
        "firmware/common/hid_keyboard_report_descriptor.c",
    )
    .unwrap();
    let hid_driver = std::fs::read_to_string(
        "firmware/esp32s3_controller/components/espressif__usb_host_hid/hid_host.c",
    )
    .unwrap();

    assert!(protocol.contains("PM_HID_KEYBOARD_LED_PACKET_START = 0xC5"));
    assert!(rp.contains("instance == ITF_NUM_KEYBOARD"));
    assert!(rp.contains("report_type == HID_REPORT_TYPE_OUTPUT"));
    assert!(rp.contains("keyboard_led_update_pending = true"));
    assert!(rp.contains("uart_is_writable(HID_UART)"));
    assert!(!rp.contains("uart_write_blocking(HID_UART"));

    assert!(esp.contains("pm_hid_keyboard_led_parser_consume"));
    assert!(esp.contains("hid_class_request_set_report("));
    assert!(esp.contains("hid_host_device_send_output_report("));
    assert!(esp.contains("active_keyboard_addrs[index] != active_mouse_addr"));
    assert!(esp.contains("pm_hid_keyboard_led_mailbox_try_begin"));
    assert!(esp.contains("pm_hid_keyboard_led_mailbox_has_pending"));
    assert!(esp.contains("pm_hid_keyboard_led_mailbox_observe_input"));
    assert!(esp.contains("keyboard_led_output_supported[index]"));
    assert!(esp.contains("pm_hid_report_descriptor_has_keyboard_led_output"));
    assert!(esp.contains("PHYSICAL_KEYBOARD_LED_INTERRUPT_OUT_ENABLED = true"));
    assert!(esp.contains(
        "hid_class_request_set_protocol(handle, HID_REPORT_PROTOCOL_REPORT)"
    ));
    assert!(!esp.contains("HID_REPORT_PROTOCOL_BOOT"));
    assert!(hid_driver.contains("get_iface_ep_out"));
    assert!(hid_driver.contains("USB_TRANSFER_TYPE_INTR"));
    assert!(hid_driver.contains("HID_HOST_INTERFACE_EVENT_OUTPUT_REPORT"));
    assert!(mailbox.contains("mailbox->desired_mask == led_mask"));
    assert!(mailbox.contains("mailbox->desired_generation != mailbox->submitted_generation"));
    assert!(!mailbox.contains("idle_opportunity"));
    assert!(mailbox.contains("mailbox->enabled = false"));
    assert!(report_descriptor.contains("HID_USAGE_PAGE_LED"));
    assert!(report_descriptor.contains("HID_MAIN_TAG_OUTPUT"));

    let led_service = esp
        .split("static void service_keyboard_led_output()")
        .nth(1)
        .unwrap()
        .split("static bool expected_startup_hid_targets_ready")
        .next()
        .unwrap();
    assert!(!led_service.contains("hid_host_device_stop"));
    assert!(!led_service.contains("hid_host_device_start"));
    assert!(led_service.contains("hid_class_request_set_report"));
    assert!(led_service.contains("request_keyboard_led_input_pause"));
    assert!(led_service.contains("hid_host_device_resume_input"));
    assert!(esp.contains("HID_HOST_INTERFACE_EVENT_INPUT_PAUSED"));
    assert!(esp.contains("keyboard_report_presses_lock_key"));
    assert!(esp.contains("KEYBOARD_LED_PAUSE_FAILSAFE_MS = 100"));
}

#[test]
fn bloody_keeps_boot_and_nkro_input_active_while_leds_use_boot_interface() {
    let esp = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    let descriptor = std::fs::read_to_string(
        "firmware/common/hid_keyboard_report_descriptor.c",
    )
    .unwrap();

    assert!(esp.contains("BLOODY_NARAKA_VID = 0x09DA"));
    assert!(esp.contains("BLOODY_NARAKA_PID = 0x79C6"));
    assert!(esp.contains("BLOODY_NARAKA_NKRO_INTERFACE = 2"));
    assert!(esp.contains("pm_hid_report_descriptor_parse_keyboard_nkro"));
    assert!(esp.contains("pm_hid_keyboard_normalize_nkro"));
    assert!(esp.contains("hid_class_request_set_idle(handle, 0, 0)"));
    assert!(esp.contains("keyboard_bloody_boot_interfaces[index]"));
    assert!(esp.contains("const esp_err_t start_result = hid_host_device_start(handle)"));
    assert!(!esp.contains("park_bloody_led_control_input"));
    assert!(!esp.contains("keyboard_led_control_ready"));
    assert!(esp.contains("if (bloody_boot_interface) {\n            // Match Windows"));
    assert!(esp.contains("treat the endpoint that actually reports as authoritative"));
    assert!(!esp.contains("Never forward boot reports as a duplicate source"));
    assert!(descriptor.contains("candidate->has_modifiers"));
    assert!(descriptor.contains("candidate->has_key_bitmap"));
    assert!(descriptor.contains("HID_KEYBOARD_ERROR_ROLLOVER"));

    let start = esp
        .split("static void start_hid_interface(hid_host_device_handle_t handle)")
        .nth(1)
        .unwrap()
        .split("static void usb_host_task")
        .next()
        .unwrap();
    assert!(
        start.find("hid_host_device_open(handle, &config)").unwrap()
            < start.find("hid_host_get_report_descriptor(handle").unwrap(),
        "the HID driver exposes the report descriptor only after open"
    );
}

#[test]
fn physical_keyboard_bindings_execute_and_capture_inside_the_esp_after_forwarding() {
    let bridge = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    let protocol = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/state_protocol.cpp",
    ).unwrap();
    let queue_block = bridge
        .split("while (xQueueReceive(keyboard_events")
        .nth(1)
        .unwrap()
        .split("MouseEvent event")
        .next()
        .unwrap();
    let forward = queue_block.find("publish_pending_keyboard_state()").unwrap();
    let gamepad = queue_block
        .find("gamepad_runtime_on_keyboard_report(physical_merged)")
        .unwrap();
    let runtime = queue_block.find("process_physical_keyboard_runtime(physical_merged)").unwrap();
    assert!(
        forward < gamepad && gamepad < runtime,
        "physical forwarding and fixed-state publication must precede scripts/capture"
    );
    assert!(bridge.contains("profile_runtime_on_keyboard_binding(label, pressed)"));
    assert!(bridge.contains("apex_runtime_on_physical_keyboard_binding(label, pressed,"));
    assert!(bridge.contains("state_protocol_capture_physical_binding(usage, label)"));
    assert!(protocol.contains("constexpr char OP_BIND_CAPTURE_START[] = \"ZD\""));
    assert!(protocol.contains("constexpr char EVENT_BIND_CAPTURE[] = \"ZG\""));
    assert!(!protocol.contains("apply_keyboard_event"));
}
