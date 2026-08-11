#include "xinput_device.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tusb.h"
#include "usb_descriptors.h"

enum {
    XINPUT_ENDPOINT_PACKET_SIZE = 32,
    XINPUT_REPORT_SIZE = 20,
};

typedef struct {
    uint8_t endpoint;
    uint8_t bytes[XINPUT_ENDPOINT_PACKET_SIZE];
} xinput_out_endpoint_t;

static uint8_t control_in_endpoint;
static xinput_out_endpoint_t control_out;
static xinput_out_endpoint_t audio_out;
static xinput_out_endpoint_t aux_out;
static uint8_t input_report[XINPUT_REPORT_SIZE];

static void xinput_reset_state(void)
{
    control_in_endpoint = 0;
    memset(&control_out, 0, sizeof(control_out));
    memset(&audio_out, 0, sizeof(audio_out));
    memset(&aux_out, 0, sizeof(aux_out));
    memset(input_report, 0, sizeof(input_report));
}

static void xinput_init(void)
{
    xinput_reset_state();
}

static bool xinput_deinit(void)
{
    xinput_reset_state();
    return true;
}

static void xinput_reset(uint8_t rhport)
{
    (void)rhport;
    xinput_reset_state();
}

static xinput_out_endpoint_t *out_state_for_endpoint(uint8_t endpoint)
{
    switch (endpoint) {
    case EPNUM_XINPUT_OUT:
        return &control_out;
    case EPNUM_XINPUT_AUDIO_OUT:
        return &audio_out;
    case EPNUM_XINPUT_AUX_OUT:
        return &aux_out;
    default:
        return NULL;
    }
}

static bool arm_out_endpoint(xinput_out_endpoint_t *state)
{
    if (state == NULL || state->endpoint == 0 ||
        !usbd_edpt_ready(0, state->endpoint)) {
        return false;
    }
    if (!usbd_edpt_claim(0, state->endpoint)) {
        return false;
    }
    return usbd_edpt_xfer(0, state->endpoint, state->bytes,
                          sizeof(state->bytes));
}

static bool xinput_interface_supported(const tusb_desc_interface_t *interface)
{
    if (interface->bInterfaceClass != TUSB_CLASS_VENDOR_SPECIFIC) {
        return false;
    }
    if (interface->bInterfaceSubClass == 0x5D) {
        return interface->bInterfaceProtocol == 0x01 ||
               interface->bInterfaceProtocol == 0x02 ||
               interface->bInterfaceProtocol == 0x03;
    }
    return interface->bInterfaceSubClass == 0xFD &&
           interface->bInterfaceProtocol == 0x13;
}

static uint16_t xinput_open_interface(uint8_t rhport,
                                      const tusb_desc_interface_t *interface,
                                      uint16_t max_length)
{
    if (interface == NULL || !xinput_interface_supported(interface) ||
        max_length < sizeof(*interface) + 2u) {
        return 0;
    }

    const uint8_t *cursor = (const uint8_t *)interface;
    uint16_t consumed = sizeof(*interface);
    cursor = tu_desc_next(cursor);
    const uint8_t expected_class_type =
        interface->bInterfaceSubClass == 0xFD ? 0x41 : 0x21;
    if (cursor[0] < 2 || cursor[1] != expected_class_type ||
        consumed + cursor[0] > max_length) {
        return 0;
    }
    consumed = (uint16_t)(consumed + cursor[0]);
    cursor = tu_desc_next(cursor);

    for (uint8_t index = 0; index < interface->bNumEndpoints; ++index) {
        if (consumed + sizeof(tusb_desc_endpoint_t) > max_length ||
            cursor[0] != sizeof(tusb_desc_endpoint_t) ||
            cursor[1] != TUSB_DESC_ENDPOINT) {
            return 0;
        }
        const tusb_desc_endpoint_t *endpoint =
            (const tusb_desc_endpoint_t *)cursor;
        if (endpoint->bmAttributes.xfer != TUSB_XFER_INTERRUPT ||
            endpoint->wMaxPacketSize != XINPUT_ENDPOINT_PACKET_SIZE ||
            !usbd_edpt_open(rhport, endpoint)) {
            return 0;
        }

        const uint8_t address = endpoint->bEndpointAddress;
        if (address == EPNUM_XINPUT_IN) {
            control_in_endpoint = address;
        } else if (tu_edpt_dir(address) == TUSB_DIR_OUT) {
            xinput_out_endpoint_t *state = out_state_for_endpoint(address);
            if (state == NULL) {
                return 0;
            }
            state->endpoint = address;
        }
        consumed = (uint16_t)(consumed + sizeof(tusb_desc_endpoint_t));
        cursor = tu_desc_next(cursor);
    }

    return consumed;
}

static uint16_t xinput_open(uint8_t rhport,
                            const tusb_desc_interface_t *interface,
                            uint16_t max_length)
{
    if (interface == NULL ||
        interface->bInterfaceNumber != ITF_NUM_XINPUT_CONTROL) {
        return 0;
    }

    const uint8_t *cursor = (const uint8_t *)interface;
    uint16_t total = 0;
    for (uint8_t interface_number = ITF_NUM_XINPUT_CONTROL;
         interface_number <= ITF_NUM_XINPUT_SECURITY;
         ++interface_number) {
        if ((uint16_t)(max_length - total) < 2u ||
            cursor[1] != TUSB_DESC_INTERFACE) {
            return 0;
        }
        const tusb_desc_interface_t *current =
            (const tusb_desc_interface_t *)cursor;
        if (current->bInterfaceNumber != interface_number) {
            return 0;
        }
        const uint16_t consumed =
            xinput_open_interface(rhport, current,
                                  (uint16_t)(max_length - total));
        if (consumed < sizeof(*current)) {
            return 0;
        }
        total = (uint16_t)(total + consumed);
        cursor += consumed;
    }

    (void)arm_out_endpoint(&control_out);
    (void)arm_out_endpoint(&audio_out);
    (void)arm_out_endpoint(&aux_out);
    return total;
}

static bool xinput_control_xfer(uint8_t rhport, uint8_t stage,
                                const tusb_control_request_t *request)
{
    (void)rhport;
    (void)stage;
    (void)request;
    return false;
}

static bool xinput_xfer(uint8_t rhport, uint8_t endpoint,
                        xfer_result_t result, uint32_t transferred)
{
    (void)rhport;
    (void)result;
    (void)transferred;
    xinput_out_endpoint_t *state = out_state_for_endpoint(endpoint);
    if (state != NULL) {
        (void)arm_out_endpoint(state);
    }
    return true;
}

static const usbd_class_driver_t xinput_driver = {
    .name = "XINPUT",
    .init = xinput_init,
    .deinit = xinput_deinit,
    .reset = xinput_reset,
    .open = xinput_open,
    .control_xfer_cb = xinput_control_xfer,
    .xfer_cb = xinput_xfer,
    .sof = NULL,
};

usbd_class_driver_t const *xinput_device_driver(void)
{
    return &xinput_driver;
}

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count)
{
    if (driver_count != NULL) {
        *driver_count = 1;
    }
    return xinput_device_driver();
}

bool xinput_device_ready(void)
{
    return control_in_endpoint != 0 && tud_ready() &&
           usbd_edpt_ready(0, control_in_endpoint);
}

bool xinput_device_submit(const pm_xinput_report_t *report)
{
    if (report == NULL || !xinput_device_ready() ||
        !usbd_edpt_claim(0, control_in_endpoint)) {
        return false;
    }
    memcpy(input_report, report, sizeof(input_report));
    return usbd_edpt_xfer(0, control_in_endpoint, input_report,
                          sizeof(input_report));
}

_Static_assert(sizeof(input_report) == XINPUT_REPORT_SIZE,
               "XInput report must remain 20 bytes");
