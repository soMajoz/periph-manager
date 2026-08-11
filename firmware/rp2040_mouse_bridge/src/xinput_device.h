#ifndef XINPUT_DEVICE_H
#define XINPUT_DEVICE_H

#include <stdbool.h>

#include "device/usbd_pvt.h"
#include "pm_gamepad_state.h"

usbd_class_driver_t const *xinput_device_driver(void);
bool xinput_device_ready(void);
bool xinput_device_submit(const pm_xinput_report_t *report);

#endif // XINPUT_DEVICE_H
