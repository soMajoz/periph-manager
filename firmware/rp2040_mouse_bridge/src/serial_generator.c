#include "serial_generator.h"
#include "pico/unique_id.h"
#include <string.h>
#include <stdio.h>

void generate_corsair_serial(char* output_buffer, size_t max_len) {
    if (max_len < 33) return; // Need 32 characters + null terminator
    char board_id[17];
    pico_get_unique_board_id_string(board_id, sizeof(board_id));
    
    // Format: 12 chars prefix + 16 chars board ID + 4 chars suffix = 32 chars
    snprintf(output_buffer, max_len, "1302200CAA3E%s1A4B", board_id);
}
