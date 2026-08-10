// Minimal, standalone ESP-IDF 5.5 USB Host diagnostic for YD-ESP32-23.
// It intentionally contains no macro, RP2040, or storage code: a mouse must
// first enumerate here before it can be forwarded by the main firmware.

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"
#include "usb/usb_host.h"
#include "usb/hid_host.h"

static const char *TAG = "mouse_host_test";

typedef struct {
    hid_host_device_handle_t handle;
    hid_host_driver_event_t event;
} hid_event_t;

typedef enum {
    HID_SLOT_IDLE,
    HID_SLOT_OPENING,
    HID_SLOT_OPEN,
    HID_SLOT_CLOSING,
} hid_slot_state_t;

typedef struct {
    hid_host_device_handle_t handle;
    hid_protocol_t protocol;
    hid_slot_state_t state;
    TickType_t next_close_retry;
    uint32_t close_failures;
    uint32_t callback_generation;
    bool disconnect_callback_seen;
} hid_slot_t;

#define HID_CLOSE_RETRY_MS 250
#define HID_EVENT_POLL_MS 50

static QueueHandle_t hid_events;
static TaskHandle_t app_task_handle;
static portMUX_TYPE hid_slots_lock = portMUX_INITIALIZER_UNLOCKED;
static hid_slot_t mouse_slot = {
    .handle = NULL,
    .protocol = HID_PROTOCOL_MOUSE,
    .state = HID_SLOT_IDLE,
};
static hid_slot_t keyboard_slot = {
    .handle = NULL,
    .protocol = HID_PROTOCOL_KEYBOARD,
    .state = HID_SLOT_IDLE,
};

static const char *protocol_name(hid_protocol_t protocol)
{
    switch (protocol) {
    case HID_PROTOCOL_KEYBOARD: return "keyboard";
    case HID_PROTOCOL_MOUSE: return "mouse";
    default: return "generic";
    }
}

static hid_slot_t *slot_for_protocol(hid_protocol_t protocol)
{
    switch (protocol) {
    case HID_PROTOCOL_MOUSE: return &mouse_slot;
    case HID_PROTOCOL_KEYBOARD: return &keyboard_slot;
    default: return NULL;
    }
}

static hid_slot_t *slot_for_handle(hid_host_device_handle_t handle)
{
    if (mouse_slot.handle == handle) {
        return &mouse_slot;
    }
    if (keyboard_slot.handle == handle) {
        return &keyboard_slot;
    }
    return NULL;
}

static bool reserve_slot_for_open(hid_slot_t *slot,
                                  hid_host_device_handle_t handle,
                                  hid_slot_state_t *busy_state)
{
    bool reserved = false;
    portENTER_CRITICAL(&hid_slots_lock);
    if (slot->state == HID_SLOT_IDLE) {
        slot->handle = handle;
        slot->state = HID_SLOT_OPENING;
        slot->next_close_retry = 0;
        slot->close_failures = 0;
        slot->callback_generation = 0;
        slot->disconnect_callback_seen = false;
        reserved = true;
    } else {
        *busy_state = slot->state;
    }
    portEXIT_CRITICAL(&hid_slots_lock);
    return reserved;
}

static void release_open_reservation(hid_slot_t *slot, hid_host_device_handle_t handle)
{
    portENTER_CRITICAL(&hid_slots_lock);
    if (slot->handle == handle && slot->state == HID_SLOT_OPENING) {
        slot->handle = NULL;
        slot->state = HID_SLOT_IDLE;
        slot->next_close_retry = 0;
        slot->close_failures = 0;
        slot->callback_generation = 0;
        slot->disconnect_callback_seen = false;
    }
    portEXIT_CRITICAL(&hid_slots_lock);
}

static bool publish_open_slot(hid_slot_t *slot, hid_host_device_handle_t handle)
{
    bool published = false;
    portENTER_CRITICAL(&hid_slots_lock);
    if (slot->handle == handle && slot->state == HID_SLOT_OPENING) {
        slot->state = HID_SLOT_OPEN;
        published = true;
    }
    portEXIT_CRITICAL(&hid_slots_lock);
    return published;
}

static bool mark_slot_closing(hid_host_device_handle_t handle, bool from_disconnect_callback)
{
    bool tracked = false;
    portENTER_CRITICAL(&hid_slots_lock);
    hid_slot_t *slot = slot_for_handle(handle);
    if (slot != NULL && slot->state != HID_SLOT_IDLE) {
        if (slot->state != HID_SLOT_CLOSING) {
            slot->state = HID_SLOT_CLOSING;
            slot->next_close_retry = 0;
            slot->close_failures = 0;
        }
        if (from_disconnect_callback) {
            slot->disconnect_callback_seen = true;
            ++slot->callback_generation;
        }
        tracked = true;
    }
    portEXIT_CRITICAL(&hid_slots_lock);

    if (tracked && app_task_handle != NULL) {
        xTaskNotifyGive(app_task_handle);
    }
    return tracked;
}

static bool should_log_close_failure(uint32_t failures)
{
    return failures == 1 || (failures & (failures - 1)) == 0;
}

static bool finish_callback_close(hid_host_device_handle_t handle,
                                  esp_err_t result,
                                  TickType_t now,
                                  uint32_t *failures)
{
    bool closed = false;
    *failures = 0;
    portENTER_CRITICAL(&hid_slots_lock);
    hid_slot_t *slot = slot_for_handle(handle);
    if (slot != NULL && slot->state == HID_SLOT_CLOSING) {
        if (result == ESP_OK) {
            slot->handle = NULL;
            slot->state = HID_SLOT_IDLE;
            slot->next_close_retry = 0;
            slot->close_failures = 0;
            slot->callback_generation = 0;
            slot->disconnect_callback_seen = false;
            closed = true;
        } else {
            slot->next_close_retry = now + pdMS_TO_TICKS(HID_CLOSE_RETRY_MS);
            *failures = ++slot->close_failures;
        }
    }
    portEXIT_CRITICAL(&hid_slots_lock);
    return closed;
}

static bool finish_main_close_attempt(hid_slot_t *slot,
                                      hid_host_device_handle_t handle,
                                      uint32_t callback_generation_before_close,
                                      esp_err_t result,
                                      TickType_t now,
                                      uint32_t *failures)
{
    bool closed = false;
    *failures = 0;
    portENTER_CRITICAL(&hid_slots_lock);
    if (slot->state == HID_SLOT_CLOSING && slot->handle == handle) {
        bool callback_ran_during_close =
            slot->callback_generation != callback_generation_before_close;
        if (result == ESP_OK && slot->disconnect_callback_seen && !callback_ran_during_close) {
            slot->handle = NULL;
            slot->state = HID_SLOT_IDLE;
            slot->next_close_retry = 0;
            slot->close_failures = 0;
            slot->callback_generation = 0;
            slot->disconnect_callback_seen = false;
            closed = true;
        } else {
            slot->next_close_retry = now + pdMS_TO_TICKS(HID_CLOSE_RETRY_MS);
            if (result != ESP_OK) {
                *failures = ++slot->close_failures;
            }
        }
    }
    portEXIT_CRITICAL(&hid_slots_lock);
    return closed;
}

static void retry_hid_close(hid_slot_t *slot, TickType_t now)
{
    hid_host_device_handle_t handle = NULL;
    hid_protocol_t protocol = slot->protocol;
    uint32_t callback_generation_before_close = 0;

    portENTER_CRITICAL(&hid_slots_lock);
    if (slot->state == HID_SLOT_CLOSING &&
        (slot->next_close_retry == 0 || (int32_t)(now - slot->next_close_retry) >= 0)) {
        handle = slot->handle;
        callback_generation_before_close = slot->callback_generation;
        slot->next_close_retry = now + pdMS_TO_TICKS(HID_CLOSE_RETRY_MS);
    }
    portEXIT_CRITICAL(&hid_slots_lock);

    if (handle == NULL) {
        return;
    }

    esp_err_t result = hid_host_device_close(handle);
    uint32_t failures = 0;
    bool closed = finish_main_close_attempt(slot, handle, callback_generation_before_close,
                                            result, now, &failures);

    if (closed) {
        ESP_LOGI(TAG, "%s interface closed", protocol_name(protocol));
    } else if (failures != 0 && should_log_close_failure(failures)) {
        ESP_LOGW(TAG, "%s close retry %" PRIu32 " failed: %s",
                 protocol_name(protocol), failures, esp_err_to_name(result));
    }
}

static void retry_pending_hid_closes(void)
{
    TickType_t now = xTaskGetTickCount();
    retry_hid_close(&mouse_slot, now);
    retry_hid_close(&keyboard_slot, now);
}

static void close_from_disconnect_callback(hid_host_device_handle_t handle)
{
    bool tracked = mark_slot_closing(handle, true);
    esp_err_t result = hid_host_device_close(handle);
    uint32_t failures = 0;
    bool closed = finish_callback_close(handle, result, xTaskGetTickCount(), &failures);

    if (closed) {
        ESP_LOGI(TAG, "HID interface closed");
    } else if (result != ESP_OK && (!tracked || should_log_close_failure(failures))) {
        ESP_LOGW(TAG, "HID callback close failed: %s", esp_err_to_name(result));
    }
}

static void hid_interface_callback(hid_host_device_handle_t handle,
                                   const hid_host_interface_event_t event,
                                   void *arg)
{
    (void)arg;
    if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
        close_from_disconnect_callback(handle);
        return;
    }

    hid_host_dev_params_t params;
    if (hid_host_device_get_params(handle, &params) != ESP_OK) {
        ESP_LOGE(TAG, "cannot read HID interface parameters");
        return;
    }

    if (event == HID_HOST_INTERFACE_EVENT_INPUT_REPORT) {
        uint8_t report[64] = {0};
        size_t report_length = 0;
        esp_err_t result = hid_host_device_get_raw_input_report_data(
            handle, report, sizeof(report), &report_length);
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "%s report: %u byte(s)", protocol_name(params.proto), (unsigned)report_length);
            ESP_LOG_BUFFER_HEX_LEVEL(TAG, report, report_length, ESP_LOG_INFO);
        } else {
            ESP_LOGW(TAG, "input report read failed: %s", esp_err_to_name(result));
        }
        return;
    }

    if (event == HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR) {
        ESP_LOGW(TAG, "%s transfer error", protocol_name(params.proto));
        return;
    }

    ESP_LOGW(TAG, "unhandled interface event %d", (int)event);
}

static void hid_device_callback(hid_host_device_handle_t handle,
                                const hid_host_driver_event_t event,
                                void *arg)
{
    (void)arg;
    const hid_event_t message = {.handle = handle, .event = event};
    if (hid_events != NULL) {
        if (xQueueSend(hid_events, &message, 0) != pdTRUE) {
            ESP_LOGW(TAG, "HID event queue full; dropping event %d", (int)event);
        }
    }
    if (app_task_handle != NULL) {
        xTaskNotifyGive(app_task_handle);
    }
}

static void usb_host_task(void *arg)
{
    const usb_host_config_t config = {
        .skip_phy_setup = false,
        .root_port_unpowered = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
        .enum_filter_cb = NULL,
        .fifo_settings_custom = {
            .nptx_fifo_lines = 0,
            .ptx_fifo_lines = 0,
            .rx_fifo_lines = 0,
        },
        .peripheral_map = 0,
    };
    ESP_ERROR_CHECK(usb_host_install(&config));
    xTaskNotifyGive((TaskHandle_t)arg);
    ESP_LOGI(TAG, "USB Host Library running on GPIO19 (D-) / GPIO20 (D+)");

    while (true) {
        uint32_t flags = 0;
        esp_err_t result = usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "USB Host event loop: %s", esp_err_to_name(result));
        } else if (flags != 0) {
            ESP_LOGI(TAG, "USB Host Library event flags: 0x%02" PRIx32, flags);
        }
    }
}

static void start_hid_interface(hid_host_device_handle_t handle)
{
    hid_host_dev_params_t params;
    esp_err_t result = hid_host_device_get_params(handle, &params);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "cannot read HID interface parameters: %s", esp_err_to_name(result));
        return;
    }

    hid_slot_t *slot = slot_for_protocol(params.proto);
    if (slot == NULL) {
        ESP_LOGI(TAG, "ignoring unsupported HID interface %u (%s)",
                 params.iface_num, protocol_name(params.proto));
        return;
    }
    hid_slot_state_t busy_state = HID_SLOT_IDLE;
    if (!reserve_slot_for_open(slot, handle, &busy_state)) {
        ESP_LOGI(TAG, "ignoring extra %s interface %u while the slot is %s",
                 protocol_name(params.proto), params.iface_num,
                 busy_state == HID_SLOT_CLOSING ? "closing" :
                 busy_state == HID_SLOT_OPENING ? "opening" : "open");
        return;
    }

    hid_host_dev_info_t info = {0};
    if (hid_host_get_device_info(handle, &info) == ESP_OK) {
        ESP_LOGI(TAG, "HID attached: VID:PID %04X:%04X, %s, interface %u",
                 info.VID, info.PID, protocol_name(params.proto), params.iface_num);
    } else {
        ESP_LOGI(TAG, "HID attached: %s, interface %u",
                 protocol_name(params.proto), params.iface_num);
    }

    const hid_host_device_config_t config = {
        .callback = hid_interface_callback,
        .callback_arg = NULL,
    };
    result = hid_host_device_open(handle, &config);
    if (result != ESP_OK) {
        release_open_reservation(slot, handle);
        ESP_LOGE(TAG, "%s open failed: %s", protocol_name(params.proto), esp_err_to_name(result));
        return;
    }
    if (!publish_open_slot(slot, handle)) {
        ESP_LOGW(TAG, "%s disconnected while opening; cleanup remains pending",
                 protocol_name(params.proto));
        return;
    }

    if (params.sub_class == HID_SUBCLASS_BOOT_INTERFACE) {
        result = hid_class_request_set_protocol(handle, HID_REPORT_PROTOCOL_BOOT);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "%s boot protocol request failed: %s",
                     protocol_name(params.proto), esp_err_to_name(result));
            mark_slot_closing(handle, false);
            retry_hid_close(slot, xTaskGetTickCount());
            return;
        }
    }
    result = hid_host_device_start(handle);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "%s start failed: %s", protocol_name(params.proto), esp_err_to_name(result));
        mark_slot_closing(handle, false);
        retry_hid_close(slot, xTaskGetTickCount());
        return;
    }
    ESP_LOGI(TAG, "%s interface started", protocol_name(params.proto));
}

void app_main(void)
{
    ESP_LOGI(TAG, "Starting standalone ESP-IDF USB HID Host diagnostic");
    app_task_handle = xTaskGetCurrentTaskHandle();
    hid_events = xQueueCreate(12, sizeof(hid_event_t));
    assert(hid_events != NULL);

    BaseType_t task_created = xTaskCreatePinnedToCore(
        usb_host_task, "usb_host", 4096, xTaskGetCurrentTaskHandle(), 2, NULL, 0);
    assert(task_created == pdTRUE);
    assert(ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1500)) != 0);

    const hid_host_driver_config_t config = {
        .create_background_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = 0,
        .callback = hid_device_callback,
        .callback_arg = NULL,
    };
    ESP_ERROR_CHECK(hid_host_install(&config));
    ESP_LOGI(TAG, "Waiting for a USB HID device...");

    while (true) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(HID_EVENT_POLL_MS));
        hid_event_t event;
        while (xQueueReceive(hid_events, &event, 0) == pdTRUE) {
            if (event.event == HID_HOST_DRIVER_EVENT_CONNECTED) {
                start_hid_interface(event.handle);
            } else {
                ESP_LOGW(TAG, "unhandled HID driver event %d", (int)event.event);
            }
        }
        retry_pending_hid_closes();
    }
}
