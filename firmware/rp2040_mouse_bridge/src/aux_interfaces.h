#ifndef AUX_INTERFACES_H
#define AUX_INTERFACES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

uint16_t handle_aux_get_report(uint8_t instance, uint8_t report_id, uint8_t *buffer, uint16_t reqlen);
bool handle_aux_set_report(uint8_t instance, uint8_t report_id, const uint8_t *buffer, uint16_t bufsize);

#endif // AUX_INTERFACES_H
