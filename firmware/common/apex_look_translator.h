#ifndef APEX_LOOK_TRANSLATOR_H
#define APEX_LOOK_TRANSLATOR_H

#include <stdbool.h>
#include <stdint.h>

enum {
    /* Xbox 360 controllers expose fresh input at 250 Hz.  Accumulating the
     * 1000 Hz mouse into the same cadence avoids report-rate-dependent stick
     * pulses while keeping the added latency below one controller frame. */
    APEX_LOOK_FRAME_MS = 4,
};

typedef struct {
    int32_t pending_x;
    int32_t pending_y;
    int64_t residue_x_q8_mdeg;
    int64_t residue_y_q8_mdeg;
    uint32_t last_frame_ms;
    int16_t output_x;
    int16_t output_y;
    bool clock_known;
} apex_look_translator_t;

#ifdef __cplusplus
extern "C" {
#endif

void apex_look_translator_init(apex_look_translator_t *translator);
void apex_look_translator_add(apex_look_translator_t *translator,
                              int32_t mouse_x, int32_t mouse_y);
bool apex_look_translator_service(apex_look_translator_t *translator,
                                  uint32_t now_ms,
                                  uint16_t native_sensitivity_q8_8,
                                  int16_t *stick_x, int16_t *stick_y);
// Converts one relative mouse delta into the right-stick velocity that covers
// the same calibrated angular distance during hold_us. This stateless path is
// used for generated jitter so opposite relative deltas remain distinct
// controller phases instead of cancelling in the physical 4 ms accumulator.
bool apex_look_delta_to_stick(int32_t mouse_x, int32_t mouse_y,
                              uint32_t hold_us,
                              uint16_t native_sensitivity_q8_8,
                              int16_t *stick_x, int16_t *stick_y);

#ifdef __cplusplus
}
#endif

#endif
