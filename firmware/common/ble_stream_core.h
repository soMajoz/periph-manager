#ifndef PM_BLE_STREAM_CORE_H
#define PM_BLE_STREAM_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PM_BLE_RX_CAPACITY = 384u,
};

typedef enum {
    PM_BLE_RX_OK = 0,
    PM_BLE_RX_LINE_TOO_LONG = 1,
} pm_ble_rx_result_t;

typedef void (*pm_ble_line_callback_t)(const uint8_t *line,
                                       size_t size,
                                       void *context);

typedef struct {
    uint8_t line[PM_BLE_RX_CAPACITY];
    size_t length;
    bool discarding_oversized_line;
} pm_ble_rx_state_t;

void pm_ble_rx_init(pm_ble_rx_state_t *state);
void pm_ble_rx_reset(pm_ble_rx_state_t *state);
pm_ble_rx_result_t pm_ble_rx_push(pm_ble_rx_state_t *state,
                                  const uint8_t *bytes,
                                  size_t size,
                                  pm_ble_line_callback_t callback,
                                  void *context);

typedef enum {
    PM_BLE_TX_REPLY = 0,
    PM_BLE_TX_EVENT = 1,
} pm_ble_tx_class_t;

typedef struct {
    uint8_t *storage;
    size_t capacity;
    size_t read_index;
    size_t write_index;
    size_t used;
} pm_ble_tx_ring_t;

typedef struct {
    pm_ble_tx_ring_t replies;
    pm_ble_tx_ring_t events;
    size_t active_remaining;
    pm_ble_tx_class_t active_class;
    bool active_record;
} pm_ble_tx_state_t;

void pm_ble_tx_init(pm_ble_tx_state_t *state,
                    uint8_t *reply_storage,
                    size_t reply_capacity,
                    uint8_t *event_storage,
                    size_t event_capacity);
void pm_ble_tx_reset(pm_ble_tx_state_t *state);
bool pm_ble_tx_enqueue(pm_ble_tx_state_t *state,
                       pm_ble_tx_class_t message_class,
                       const uint8_t *bytes,
                       size_t size);
size_t pm_ble_tx_take(pm_ble_tx_state_t *state,
                      uint8_t *output,
                      size_t output_capacity);

#ifdef __cplusplus
}
#endif

#endif
