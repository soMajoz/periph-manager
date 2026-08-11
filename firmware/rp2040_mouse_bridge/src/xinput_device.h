#ifndef XINPUT_DEVICE_H
#define XINPUT_DEVICE_H

#include <stdbool.h>

#include "device/usbd_pvt.h"

usbd_class_driver_t const *xinput_device_driver(void);
bool xinput_device_send_neutral(void);

#endif // XINPUT_DEVICE_H
