#include "aux_interfaces.h"
#include "usb_descriptors.h"
#include <string.h>

#define OPTIONAL_REPORT_QUEUE_LENGTH 8u
#define OPTIONAL_REPORT_MAX_BYTES CFG_TUD_HID_EP_BUFSIZE_KEYBOARD

static uint8_t keyboard_reports[OPTIONAL_REPORT_QUEUE_LENGTH][OPTIONAL_REPORT_MAX_BYTES];
static uint8_t keyboard_read;
static uint8_t keyboard_write;

static bool queue_report(uint8_t (*queue)[OPTIONAL_REPORT_MAX_BYTES],
                         uint8_t *read, uint8_t *write,
                         const uint8_t *report, size_t report_length)
{
    const uint8_t next = (uint8_t)((*write + 1u) % OPTIONAL_REPORT_QUEUE_LENGTH);
    if (next == *read || report == NULL || report_length > OPTIONAL_REPORT_MAX_BYTES) {
        return false;
    }
    memset(queue[*write], 0, OPTIONAL_REPORT_MAX_BYTES);
    memcpy(queue[*write], report, report_length);
    *write = next;
    return true;
}

static bool take_report(uint8_t (*queue)[OPTIONAL_REPORT_MAX_BYTES],
                        uint8_t *read, uint8_t write,
                        uint8_t *report, size_t report_length)
{
    if (*read == write || report == NULL || report_length > OPTIONAL_REPORT_MAX_BYTES) {
        return false;
    }
    memcpy(report, queue[*read], report_length);
    *read = (uint8_t)((*read + 1u) % OPTIONAL_REPORT_QUEUE_LENGTH);
    return true;
}

bool bridge_queue_keyboard_report(const uint8_t report[CFG_TUD_HID_EP_BUFSIZE_KEYBOARD])
{
    return queue_report(keyboard_reports, &keyboard_read, &keyboard_write,
                        report, CFG_TUD_HID_EP_BUFSIZE_KEYBOARD);
}

bool bridge_take_keyboard_report(uint8_t report[CFG_TUD_HID_EP_BUFSIZE_KEYBOARD])
{
    return take_report(keyboard_reports, &keyboard_read, keyboard_write,
                       report, CFG_TUD_HID_EP_BUFSIZE_KEYBOARD);
}

void bridge_flush_keyboard_reports(void)
{
    keyboard_read = 0;
    keyboard_write = 0;
}
