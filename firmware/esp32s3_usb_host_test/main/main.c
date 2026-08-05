// Minimal, standalone ESP-IDF 5.3 USB Host diagnostic for YD-ESP32-23.
// It intentionally contains no macro, RP2040, or storage code: a mouse must
// first enumerate here before it can be forwarded by the main firmware.

#include <assert.h>
#include <inttypes.h>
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

static QueueHandle_t hid_events;

static const char *protocol_name(hid_protocol_t protocol)
{
    switch (protocol) {
    case HID_PROTOCOL_KEYBOARD: return "keyboard";
    case HID_PROTOCOL_MOUSE: return "mouse";
    default: return "generic";
    }
}

static void hid_interface_callback(hid_host_device_handle_t handle,
                                   const hid_host_interface_event_t event,
                                   void *arg)
{
    (void)arg;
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

    if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
        ESP_LOGI(TAG, "%s interface disconnected", protocol_name(params.proto));
        hid_host_device_close(handle);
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
        xQueueSend(hid_events, &message, 0);
    }
}

static void usb_host_task(void *arg)
{
    const usb_host_config_t config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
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
    ESP_ERROR_CHECK(hid_host_device_get_params(handle, &params));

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
    ESP_ERROR_CHECK(hid_host_device_open(handle, &config));
    if (params.sub_class == HID_SUBCLASS_BOOT_INTERFACE) {
        ESP_ERROR_CHECK(hid_class_request_set_protocol(handle, HID_REPORT_PROTOCOL_BOOT));
    }
    ESP_ERROR_CHECK(hid_host_device_start(handle));
}

void app_main(void)
{
    ESP_LOGI(TAG, "Starting standalone ESP-IDF USB HID Host diagnostic");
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
        hid_event_t event;
        if (xQueueReceive(hid_events, &event, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (event.event == HID_HOST_DRIVER_EVENT_CONNECTED) {
            start_hid_interface(event.handle);
        } else {
            ESP_LOGW(TAG, "unhandled HID driver event %d", (int)event.event);
        }
    }
}
