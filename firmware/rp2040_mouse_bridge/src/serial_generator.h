#ifndef SERIAL_GENERATOR_H
#define SERIAL_GENERATOR_H
#include <stdint.h>
#include <stddef.h>

#define BRIDGE_SERIAL_LEN 12
#define BRIDGE_SERIAL_BUF_LEN (BRIDGE_SERIAL_LEN + 1)

void generate_g502_serial(char* output_buffer, size_t max_len);

// Maintained for compatibility with existing usb_descriptors.c calls
void generate_corsair_serial(char* output_buffer, size_t max_len);

#endif // SERIAL_GENERATOR_H
