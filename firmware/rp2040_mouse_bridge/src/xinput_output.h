#ifndef XINPUT_OUTPUT_H
#define XINPUT_OUTPUT_H

#include <stdbool.h>
#include <stdint.h>

#include "pm_gamepad_link.h"
#include "pm_gamepad_state.h"

typedef struct {
    pm_gamepad_mailbox_t mailbox;
    pm_gamepad_state_t transient;
    pm_gamepad_state_t latest_base;
    pm_xinput_report_t last_report;
    uint32_t last_accepted_ms;
    uint32_t transient_until_ms;
    uint16_t last_sequence;
    bool sequence_known;
    bool accepted_once;
    bool stale_neutral_queued;
    bool retry_pending;
    bool last_report_valid;
    bool transient_pending;
    bool transient_active;
    bool transient_release_pending;
    bool base_update_pending;
    bool latest_base_known;
    bool transient_left_stick;
} xinput_output_t;

enum { XINPUT_TRANSIENT_HOLD_MS = 16 };

#ifdef __cplusplus
extern "C" {
#endif

void xinput_output_init(xinput_output_t *output);
bool xinput_output_accept(xinput_output_t *output,
                          uint32_t now_ms,
                          uint16_t sequence,
                          uint8_t flags,
                          const pm_gamepad_state_t *state);
bool xinput_output_take(xinput_output_t *output,
                        pm_xinput_report_t *report);
bool xinput_output_take_at(xinput_output_t *output, uint32_t now_ms,
                           pm_xinput_report_t *report);
void xinput_output_retry(xinput_output_t *output);
bool xinput_output_service_stale(xinput_output_t *output,
                                 uint32_t now_ms,
                                 uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
