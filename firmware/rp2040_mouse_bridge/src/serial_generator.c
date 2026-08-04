#include "serial_generator.h"
#include "pico/unique_id.h"
#include <string.h>
#include <stdio.h>
#include <assert.h>

static_assert(BRIDGE_SERIAL_LEN == 12, "Bridge serial length must be exactly 12 characters");
static_assert(BRIDGE_SERIAL_BUF_LEN == 13, "Bridge serial buffer length must be 13 bytes including null terminator");

void generate_g502_serial(char* output_buffer, size_t max_len) {
    if (output_buffer == NULL || max_len < BRIDGE_SERIAL_BUF_LEN) {
        return; // Need at least 12 characters + null terminator
    }
    char board_id[17];
    pico_get_unique_board_id_string(board_id, sizeof(board_id));

    // Derive 16 bits of deterministic unique ID from the board ID string using DJB2 hash folded to 16 bits
    uint32_t hash = 5381;
    for (size_t i = 0; board_id[i] != '\0' && i < sizeof(board_id); ++i) {
        hash = ((hash << 5) + hash) + (uint8_t)board_id[i];
    }
    uint16_t unique_16 = (uint16_t)((hash >> 16) ^ (hash & 0xFFFF));

    // Format: 6 chars prefix ("157832") + 4 hex chars unique ID + 2 chars suffix ("4B") = 12 chars
    int written = snprintf(output_buffer, max_len, "157832%04X4B", (unsigned int)unique_16);
    if (written < 0 || (size_t)written >= max_len) {
        output_buffer[0] = '\0'; // Safeguard against truncation or format failure
    }
}

void generate_corsair_serial(char* output_buffer, size_t max_len) {
    // Maintained for compatibility with existing usb_descriptors.c invocation
    generate_g502_serial(output_buffer, max_len);
}
