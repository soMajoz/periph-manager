#include "ble_transport.hpp"

#include "ble_access_policy.h"
#include "ble_command_metrics.h"
#include "ble_ids.hpp"
#include "ble_notification_state.h"
#include "ble_owner_store.hpp"
#include "ble_pairing_state.h"
#include "ble_start_diagnostics.h"
#include "ble_stream_core.h"

#include <algorithm>
#include <string.h>

extern "C" {
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_hs_mbuf.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
}

extern "C" void ble_store_config_init(void);

namespace {

constexpr gpio_num_t PAIRING_BUTTON = GPIO_NUM_0;
constexpr uint32_t BUTTON_POLL_MS = 20;
constexpr uint32_t RADIO_RETRY_MS = 1000;
constexpr size_t COMMAND_QUEUE_LENGTH = 4;
constexpr size_t REPLY_STORAGE_SIZE = 64 * 1024;
constexpr size_t EVENT_STORAGE_SIZE = 32 * 1024;
constexpr size_t MAX_NOTIFY_PAYLOAD = 253;
constexpr uint16_t NO_CONNECTION = BLE_HS_CONN_HANDLE_NONE;

struct QueuedCommand {
    size_t length;
    uint32_t enqueued_ms;
    uint32_t stream_generation;
    uint8_t data[PM_BLE_RX_CAPACITY];
};

struct TransportState {
    SemaphoreHandle_t mutex;
    BleCommandSink command_sink;
    BleRouteResetSink route_reset_sink;
    pm_ble_lifecycle_state_t lifecycle;
    pm_ble_pairing_state_t pairing;
    pm_ble_owner_record_t owner;
    pm_ble_rx_state_t rx;
    pm_ble_tx_state_t tx;
    pm_ble_command_metrics_t metrics;
    QueuedCommand commands[COMMAND_QUEUE_LENGTH];
    size_t command_read;
    size_t command_write;
    size_t command_count;
    uint32_t stream_generation;
    uint8_t *reply_storage;
    uint8_t *event_storage;
    uint8_t pending_tx[MAX_NOTIFY_PAYLOAD];
    size_t pending_tx_length;
    uint16_t connection_handle;
    uint8_t own_address_type;
    bool initialized;
    bool radio_running;
    bool host_synced;
    bool advertising;
    bool connected;
    bool authorized;
    bool subscribed;
    pm_ble_notification_state_t notification;
    bool owner_present;
    bool owner_reset_requested;
    bool route_reset_requested;
    bool forced_suspend;
    bool endpoint_memory_failure;
    bool advertising_refresh_requested;
    uint32_t last_button_poll_ms;
    uint32_t radio_retry_after_ms;
    uint32_t connect_count;
    uint32_t disconnect_count;
    uint32_t rx_byte_count;
    uint32_t rx_line_count;
    uint32_t rx_drop_count;
    uint32_t tx_byte_count;
    uint32_t tx_reply_drop_count;
    uint32_t tx_event_drop_count;
    uint32_t security_reject_count;
    uint32_t allocation_failure_count;
    pm_ble_start_diagnostics_t start_diagnostics;
};

TransportState state = {};
uint16_t tx_value_handle = 0;

ble_uuid128_t make_uuid(const uint8_t (&bytes)[16])
{
    ble_uuid128_t uuid = {};
    uuid.u.type = BLE_UUID_TYPE_128;
    memcpy(uuid.value, bytes, sizeof(uuid.value));
    return uuid;
}

const ble_uuid128_t SERVICE_UUID = make_uuid(PM_BLE_SERVICE_UUID);
const ble_uuid128_t RX_UUID = make_uuid(PM_BLE_RX_UUID);
const ble_uuid128_t TX_UUID = make_uuid(PM_BLE_TX_UUID);

uint32_t now_ms()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void increment(uint32_t &value)
{
    if (value != UINT32_MAX) ++value;
}

void add(uint32_t &value, size_t amount)
{
    const uint64_t sum = static_cast<uint64_t>(value) + amount;
    value = sum > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(sum);
}

bool time_reached(uint32_t now, uint32_t deadline)
{
    return static_cast<int32_t>(now - deadline) >= 0;
}

void reset_streams_locked()
{
    ++state.stream_generation;
    pm_ble_rx_reset(&state.rx);
    if (state.reply_storage != nullptr && state.event_storage != nullptr) {
        pm_ble_tx_reset(&state.tx);
    }
    state.command_read = 0;
    state.command_write = 0;
    state.command_count = 0;
    state.pending_tx_length = 0;
    pm_ble_notification_reset(&state.notification);
}

void request_route_reset_locked()
{
    reset_streams_locked();
    state.route_reset_requested = true;
}

void collect_line_locked(const uint8_t *line, size_t length, void *context)
{
    bool *failed = static_cast<bool *>(context);
    if (length == PM_BLE_OWNER_RESET_OPCODE_SIZE &&
        memcmp(line, PM_BLE_OWNER_RESET_OPCODE, length) == 0) {
        state.owner_reset_requested = true;
        return;
    }
    if (state.command_count >= COMMAND_QUEUE_LENGTH) {
        increment(state.rx_drop_count);
        *failed = true;
        return;
    }
    QueuedCommand &command = state.commands[state.command_write];
    command.length = length;
    command.enqueued_ms = now_ms();
    command.stream_generation = state.stream_generation;
    if (length > 0) memcpy(command.data, line, length);
    state.command_write = (state.command_write + 1) % COMMAND_QUEUE_LENGTH;
    ++state.command_count;
    pm_ble_command_metrics_observe_queue(&state.metrics, state.command_count);
    increment(state.rx_line_count);
}

pm_ble_peer_identity_t identity_from(const ble_gap_conn_desc &description)
{
    pm_ble_peer_identity_t peer = {};
    peer.address_type = description.peer_id_addr.type;
    memcpy(peer.identity_address, description.peer_id_addr.val,
           PM_BLE_OWNER_ADDRESS_SIZE);
    return peer;
}

bool authorize_connection(uint16_t connection_handle)
{
    ble_gap_conn_desc description = {};
    if (ble_gap_conn_find(connection_handle, &description) != 0) return false;
    const pm_ble_peer_identity_t peer = identity_from(description);

    pm_ble_owner_record_t owner = {};
    bool owner_present = false;
    bool pairing_open = false;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    owner = state.owner;
    owner_present = state.owner_present;
    pairing_open = pm_ble_pairing_window_open(&state.pairing, now_ms());
    xSemaphoreGive(state.mutex);

    const pm_ble_access_decision_t decision = pm_ble_access_check(
        owner_present ? &owner : nullptr, &peer,
        description.sec_state.encrypted != 0,
        description.sec_state.bonded != 0, pairing_open);

    if (decision == PM_BLE_ACCESS_ACCEPT_PAIRING_CANDIDATE) {
        pm_ble_owner_record_t candidate = {};
        pm_ble_owner_record_make(&candidate, peer.address_type,
                                 peer.identity_address);
        if (!ble_owner_store_save(candidate)) {
            xSemaphoreTake(state.mutex, portMAX_DELAY);
            increment(state.security_reject_count);
            xSemaphoreGive(state.mutex);
            return false;
        }
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        state.owner = candidate;
        state.owner_present = true;
        state.authorized = true;
        state.advertising_refresh_requested = true;
        xSemaphoreGive(state.mutex);
        return true;
    }
    if (decision == PM_BLE_ACCESS_ACCEPT_OWNER) {
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        state.authorized = true;
        xSemaphoreGive(state.mutex);
        return true;
    }

    xSemaphoreTake(state.mutex, portMAX_DELAY);
    increment(state.security_reject_count);
    xSemaphoreGive(state.mutex);
    if (description.sec_state.bonded != 0 &&
        decision == PM_BLE_ACCESS_REJECT_FOREIGN) {
        (void)ble_store_util_delete_peer(&description.peer_id_addr);
    }
    return false;
}

int gatt_access(uint16_t connection_handle, uint16_t,
                ble_gatt_access_ctxt *context, void *)
{
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    }
    if (!authorize_connection(connection_handle)) {
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }

    const uint16_t length = OS_MBUF_PKTLEN(context->om);
    if (length == 0 || length > MAX_NOTIFY_PAYLOAD) {
        if (length > MAX_NOTIFY_PAYLOAD) {
            xSemaphoreTake(state.mutex, portMAX_DELAY);
            pm_ble_command_metrics_record_rx_oversize(&state.metrics);
            xSemaphoreGive(state.mutex);
        }
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t bytes[MAX_NOTIFY_PAYLOAD] = {};
    uint16_t copied = 0;
    if (ble_hs_mbuf_to_flat(context->om, bytes, sizeof(bytes), &copied) != 0 ||
        copied != length) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    bool failed = false;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    add(state.rx_byte_count, copied);
    const pm_ble_rx_result_t result = pm_ble_rx_push(
        &state.rx, bytes, copied, collect_line_locked, &failed);
    if (result != PM_BLE_RX_OK) {
        increment(state.rx_drop_count);
        if (result == PM_BLE_RX_LINE_TOO_LONG) {
            pm_ble_command_metrics_record_rx_oversize(&state.metrics);
        }
        failed = true;
    }
    xSemaphoreGive(state.mutex);
    return failed ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
}

const ble_gatt_chr_def CHARACTERISTICS[] = {
    {&RX_UUID.u, gatt_access, nullptr, nullptr,
     BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
     0, nullptr, nullptr},
    {&TX_UUID.u, gatt_access, nullptr, nullptr,
     BLE_GATT_CHR_F_NOTIFY,
     0, &tx_value_handle, nullptr},
    {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr, nullptr},
};

const ble_gatt_svc_def SERVICES[] = {
    {BLE_GATT_SVC_TYPE_PRIMARY, &SERVICE_UUID.u, nullptr, CHARACTERISTICS},
    {0, nullptr, nullptr, nullptr},
};

bool advertising_allowed_locked(uint32_t now)
{
    return state.radio_running && state.host_synced && !state.connected &&
           (state.owner_present ||
            pm_ble_pairing_window_open(&state.pairing, now));
}

int gap_event(ble_gap_event *event, void *)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        state.advertising = false;
        if (event->connect.status == 0) {
            reset_streams_locked();
            state.connection_handle = event->connect.conn_handle;
            state.connected = true;
            state.authorized = false;
            state.subscribed = false;
            if (state.connect_count > 0u) {
                pm_ble_command_metrics_record_reconnect(&state.metrics);
            }
            increment(state.connect_count);
        } else {
            state.advertising_refresh_requested = true;
        }
        xSemaphoreGive(state.mutex);
        if (event->connect.status == 0 &&
            ble_gap_security_initiate(event->connect.conn_handle) != 0) {
            (void)ble_gap_terminate(event->connect.conn_handle,
                                    BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        state.connection_handle = NO_CONNECTION;
        state.connected = false;
        state.authorized = false;
        state.subscribed = false;
        increment(state.disconnect_count);
        request_route_reset_locked();
        state.advertising_refresh_requested = true;
        xSemaphoreGive(state.mutex);
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status != 0 ||
            !authorize_connection(event->enc_change.conn_handle)) {
            (void)ble_gap_terminate(event->enc_change.conn_handle,
                                    BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == tx_value_handle) {
            xSemaphoreTake(state.mutex, portMAX_DELAY);
            state.subscribed = event->subscribe.cur_notify != 0;
            xSemaphoreGive(state.mutex);
        }
        return 0;

    case BLE_GAP_EVENT_NOTIFY_TX:
        if (event->notify_tx.attr_handle == tx_value_handle) {
            xSemaphoreTake(state.mutex, portMAX_DELAY);
            pm_ble_notification_complete(&state.notification);
            if (event->notify_tx.status != 0) increment(state.tx_event_drop_count);
            xSemaphoreGive(state.mutex);
        }
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        state.advertising = false;
        state.advertising_refresh_requested = true;
        xSemaphoreGive(state.mutex);
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        ble_gap_conn_desc description = {};
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle,
                              &description) != 0) {
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        bool allow_retry = false;
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        allow_retry = !state.owner_present &&
                      pm_ble_pairing_window_open(&state.pairing, now_ms());
        xSemaphoreGive(state.mutex);
        if (allow_retry) {
            (void)ble_store_util_delete_peer(&description.peer_id_addr);
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }

    default:
        return 0;
    }
}

void start_advertising()
{
    pm_ble_owner_record_t owner = {};
    bool owner_present = false;
    bool allowed = false;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    allowed = advertising_allowed_locked(now_ms());
    owner_present = state.owner_present;
    owner = state.owner;
    state.advertising_refresh_requested = false;
    xSemaphoreGive(state.mutex);
    if (!allowed || ble_gap_adv_active()) return;

    ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = reinterpret_cast<uint8_t *>(
        const_cast<char *>(PM_BLE_DEVICE_NAME));
    fields.name_len = sizeof(PM_BLE_DEVICE_NAME) - 1;
    fields.name_is_complete = 1;
    fields.uuids128 = const_cast<ble_uuid128_t *>(&SERVICE_UUID);
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    const int fields_result = ble_gap_adv_set_fields(&fields);
    if (fields_result != 0) {
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        pm_ble_start_diagnostics_record(&state.start_diagnostics, 6u,
                                        fields_result);
        xSemaphoreGive(state.mutex);
        return;
    }

    ble_gap_adv_params parameters = {};
    parameters.conn_mode = BLE_GAP_CONN_MODE_UND;
    parameters.disc_mode = BLE_GAP_DISC_MODE_GEN;
    if (owner_present) {
        ble_addr_t address = {};
        address.type = owner.address_type;
        memcpy(address.val, owner.identity_address, sizeof(address.val));
        const int whitelist_result = ble_gap_wl_set(&address, 1);
        if (whitelist_result != 0) {
            xSemaphoreTake(state.mutex, portMAX_DELAY);
            pm_ble_start_diagnostics_record(&state.start_diagnostics, 7u,
                                            whitelist_result);
            xSemaphoreGive(state.mutex);
            return;
        }
        parameters.filter_policy = BLE_HCI_ADV_FILT_CONN;
    } else {
        (void)ble_gap_wl_set(nullptr, 0);
        parameters.filter_policy = BLE_HCI_ADV_FILT_NONE;
    }
    const int result = ble_gap_adv_start(state.own_address_type, nullptr,
                                         BLE_HS_FOREVER, &parameters,
                                         gap_event, nullptr);
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.advertising = result == 0;
    if (result == 0) {
        pm_ble_start_diagnostics_success(&state.start_diagnostics);
    } else {
        pm_ble_start_diagnostics_record(&state.start_diagnostics, 8u, result);
    }
    xSemaphoreGive(state.mutex);
}

void on_sync()
{
    if (ble_hs_util_ensure_addr(0) != 0) return;
    uint8_t address_type = 0;
    if (ble_hs_id_infer_auto(0, &address_type) != 0) return;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.own_address_type = address_type;
    state.host_synced = true;
    state.advertising_refresh_requested = true;
    xSemaphoreGive(state.mutex);
}

void on_reset(int)
{
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.host_synced = false;
    state.advertising = false;
    state.connected = false;
    state.authorized = false;
    state.subscribed = false;
    request_route_reset_locked();
    xSemaphoreGive(state.mutex);
}

void host_task(void *)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

bool allocate_transport_buffers()
{
    state.reply_storage = static_cast<uint8_t *>(heap_caps_malloc(
        REPLY_STORAGE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    state.event_storage = static_cast<uint8_t *>(heap_caps_malloc(
        EVENT_STORAGE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (state.reply_storage == nullptr || state.event_storage == nullptr) {
        heap_caps_free(state.reply_storage);
        heap_caps_free(state.event_storage);
        state.reply_storage = nullptr;
        state.event_storage = nullptr;
        increment(state.allocation_failure_count);
        pm_ble_start_diagnostics_record(&state.start_diagnostics, 1u,
                                        ESP_ERR_NO_MEM);
        return false;
    }
    pm_ble_tx_init(&state.tx, state.reply_storage, REPLY_STORAGE_SIZE,
                   state.event_storage, EVENT_STORAGE_SIZE);
    return true;
}

void release_transport_buffers()
{
    heap_caps_free(state.reply_storage);
    heap_caps_free(state.event_storage);
    state.reply_storage = nullptr;
    state.event_storage = nullptr;
}

bool start_radio()
{
    if (!allocate_transport_buffers()) return false;
    const esp_err_t init_result = nimble_port_init();
    if (init_result != ESP_OK) {
        release_transport_buffers();
        pm_ble_start_diagnostics_record(&state.start_diagnostics, 2u,
                                        init_result);
        return false;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC |
                                 BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC |
                                   BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int host_result = ble_gatts_count_cfg(SERVICES);
    uint32_t error_stage = 3;
    if (host_result == 0) {
        host_result = ble_gatts_add_svcs(SERVICES);
        error_stage = 4;
    }
    if (host_result == 0) {
        host_result = ble_svc_gap_device_name_set(PM_BLE_DEVICE_NAME);
        error_stage = 5;
    }
    if (host_result != 0) {
        (void)nimble_port_deinit();
        release_transport_buffers();
        pm_ble_start_diagnostics_record(&state.start_diagnostics, error_stage,
                                        host_result);
        return false;
    }
    ble_store_config_init();
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.radio_running = true;
    state.host_synced = false;
    state.advertising = false;
    state.connected = false;
    state.authorized = false;
    state.subscribed = false;
    pm_ble_start_diagnostics_success(&state.start_diagnostics);
    reset_streams_locked();
    xSemaphoreGive(state.mutex);
    nimble_port_freertos_init(host_task);
    return true;
}

void stop_radio()
{
    uint16_t connection = NO_CONNECTION;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (!state.radio_running) {
        xSemaphoreGive(state.mutex);
        return;
    }
    connection = state.connection_handle;
    state.advertising_refresh_requested = false;
    xSemaphoreGive(state.mutex);

    if (ble_gap_adv_active()) (void)ble_gap_adv_stop();
    if (connection != NO_CONNECTION) {
        (void)ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
    }
    (void)nimble_port_stop();
    (void)nimble_port_deinit();

    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.radio_running = false;
    state.host_synced = false;
    state.advertising = false;
    state.connected = false;
    state.authorized = false;
    state.subscribed = false;
    state.connection_handle = NO_CONNECTION;
    request_route_reset_locked();
    release_transport_buffers();
    xSemaphoreGive(state.mutex);
}

void service_owner_reset()
{
    uint16_t connection = NO_CONNECTION;
    ble_addr_t address = {};
    bool have_address = false;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (!state.owner_reset_requested) {
        xSemaphoreGive(state.mutex);
        return;
    }
    state.owner_reset_requested = false;
    connection = state.connection_handle;
    if (state.owner_present) {
        address.type = state.owner.address_type;
        memcpy(address.val, state.owner.identity_address, sizeof(address.val));
        have_address = true;
    }
    xSemaphoreGive(state.mutex);

    if (!ble_owner_store_clear()) return;
    if (have_address) (void)ble_store_util_delete_peer(&address);

    xSemaphoreTake(state.mutex, portMAX_DELAY);
    memset(&state.owner, 0, sizeof(state.owner));
    state.owner_present = false;
    state.authorized = false;
    pm_ble_pairing_open_window(&state.pairing, now_ms());
    request_route_reset_locked();
    state.advertising_refresh_requested = true;
    xSemaphoreGive(state.mutex);
    if (connection != NO_CONNECTION) {
        (void)ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
    }
}

void service_button()
{
    const uint32_t now = now_ms();
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (!time_reached(now, state.last_button_poll_ms + BUTTON_POLL_MS)) {
        xSemaphoreGive(state.mutex);
        return;
    }
    state.last_button_poll_ms = now;
    const bool pressed = gpio_get_level(PAIRING_BUTTON) == 0;
    const pm_ble_pairing_action_t action = pm_ble_pairing_poll(
        &state.pairing, pressed, state.owner_present, now);
    if (action == PM_BLE_PAIRING_OPEN_WINDOW) {
        state.advertising_refresh_requested = true;
    } else if (action == PM_BLE_PAIRING_RESET_OWNER_AND_OPEN) {
        state.owner_reset_requested = true;
    }
    const bool allowed = advertising_allowed_locked(now);
    const bool should_stop = state.advertising && !allowed;
    xSemaphoreGive(state.mutex);
    if (should_stop && ble_gap_adv_active()) (void)ble_gap_adv_stop();
}

void service_command_queue()
{
    QueuedCommand command = {};
    bool present = false;
    BleCommandSink sink = nullptr;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (state.command_count > 0 && state.connected && state.authorized) {
        command = state.commands[state.command_read];
        present = true;
        sink = state.command_sink;
    }
    xSemaphoreGive(state.mutex);
    if (!present || sink == nullptr || !sink(command.data, command.length)) return;

    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (state.command_count > 0 &&
        state.stream_generation == command.stream_generation) {
        pm_ble_command_metrics_record_completed(
            &state.metrics, now_ms() - command.enqueued_ms);
        state.command_read = (state.command_read + 1) % COMMAND_QUEUE_LENGTH;
        --state.command_count;
    }
    xSemaphoreGive(state.mutex);
}

void service_notification()
{
    uint16_t connection = NO_CONNECTION;
    size_t length = 0;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (state.connected && state.authorized && state.subscribed &&
        !state.notification.in_flight) {
        if (state.pending_tx_length == 0) {
            const uint16_t mtu = ble_att_mtu(state.connection_handle);
            const size_t capacity = std::min(
                MAX_NOTIFY_PAYLOAD,
                mtu > 3 ? static_cast<size_t>(mtu - 3) : static_cast<size_t>(20));
            state.pending_tx_length = pm_ble_tx_take(
                &state.tx, state.pending_tx, capacity);
        }
        connection = state.connection_handle;
        length = state.pending_tx_length;
        if (length > 0) {
            (void)pm_ble_notification_try_begin(&state.notification);
        }
    }
    xSemaphoreGive(state.mutex);
    if (connection == NO_CONNECTION || length == 0) return;

    os_mbuf *buffer = ble_hs_mbuf_from_flat(state.pending_tx,
                                             static_cast<uint16_t>(length));
    if (buffer == nullptr) {
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        pm_ble_notification_finish_attempt(&state.notification,
                                           false, true);
        increment(state.allocation_failure_count);
        xSemaphoreGive(state.mutex);
        return;
    }
    const int result = ble_gatts_notify_custom(connection, tx_value_handle,
                                                buffer);
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    const bool same_connection = state.connected &&
                                 state.connection_handle == connection;
    pm_ble_notification_finish_attempt(&state.notification,
                                       result == 0, same_connection);
    if (result == 0 && same_connection) {
        add(state.tx_byte_count, length);
        state.pending_tx_length = 0;
    } else if (!same_connection) {
        state.pending_tx_length = 0;
    }
    xSemaphoreGive(state.mutex);
}

void service_route_reset()
{
    BleRouteResetSink sink = nullptr;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (state.route_reset_requested) {
        state.route_reset_requested = false;
        sink = state.route_reset_sink;
    }
    xSemaphoreGive(state.mutex);
    if (sink != nullptr) sink();
}

}  // namespace

bool ble_transport_init(BleCommandSink command_sink,
                        BleRouteResetSink route_reset_sink)
{
    if (command_sink == nullptr || route_reset_sink == nullptr) return false;
    if (state.initialized) return true;
    state.mutex = xSemaphoreCreateMutex();
    if (state.mutex == nullptr) return false;
    state.command_sink = command_sink;
    state.route_reset_sink = route_reset_sink;
    state.connection_handle = NO_CONNECTION;
    pm_ble_lifecycle_init(&state.lifecycle);
    pm_ble_rx_init(&state.rx);
    pm_ble_command_metrics_init(&state.metrics);
    state.owner_present = ble_owner_store_load(&state.owner);
    pm_ble_pairing_init(&state.pairing, state.owner_present, now_ms());
    gpio_config_t button = {};
    button.pin_bit_mask = 1ULL << PAIRING_BUTTON;
    button.mode = GPIO_MODE_INPUT;
    button.pull_up_en = GPIO_PULLUP_ENABLE;
    button.pull_down_en = GPIO_PULLDOWN_DISABLE;
    button.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&button) != ESP_OK) return false;
    state.last_button_poll_ms = now_ms();
    state.initialized = true;
    return true;
}

void ble_transport_service(pm_ble_usb_state_t usb_state)
{
    if (!state.initialized) return;
    bool forced = false;
    bool endpoint_failure = false;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    forced = state.forced_suspend;
    endpoint_failure = state.endpoint_memory_failure;
    state.endpoint_memory_failure = false;
    xSemaphoreGive(state.mutex);
    if (endpoint_failure) usb_state = PM_BLE_USB_ENDPOINT_MEMORY_FAILURE;
    else if (forced) usb_state = PM_BLE_USB_ROOT_RECOVERY;

    const pm_ble_radio_action_t action = pm_ble_lifecycle_poll(
        &state.lifecycle, usb_state);
    if (action == PM_BLE_RADIO_STOP ||
        action == PM_BLE_RADIO_STOP_AND_REQUEST_USB_RECOVERY) {
        stop_radio();
    } else if (action == PM_BLE_RADIO_START) {
        const uint32_t now = now_ms();
        if (time_reached(now, state.radio_retry_after_ms) && !start_radio()) {
            pm_ble_lifecycle_init(&state.lifecycle);
            state.radio_retry_after_ms = now + RADIO_RETRY_MS;
        }
    }

    bool running = false;
    bool refresh = false;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    running = state.radio_running;
    refresh = state.advertising_refresh_requested;
    xSemaphoreGive(state.mutex);
    if (!running) {
        service_route_reset();
        return;
    }
    service_button();
    service_owner_reset();
    service_route_reset();
    service_command_queue();
    if (refresh) start_advertising();
    service_notification();
}

void ble_transport_suspend_for_usb_recovery()
{
    if (!state.initialized) return;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.forced_suspend = true;
    xSemaphoreGive(state.mutex);
}

void ble_transport_resume_after_usb_recovery()
{
    if (!state.initialized) return;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.forced_suspend = false;
    xSemaphoreGive(state.mutex);
}

void ble_transport_endpoint_memory_failure()
{
    if (!state.initialized) return;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    state.endpoint_memory_failure = true;
    xSemaphoreGive(state.mutex);
}

void ble_transport_reply_output(const uint8_t *bytes, size_t length)
{
    if (!state.initialized || bytes == nullptr || length == 0) return;
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(2000);
    while (true) {
        bool connected = false;
        bool enqueued = false;
        xSemaphoreTake(state.mutex, portMAX_DELAY);
        connected = state.connected && state.authorized && state.subscribed &&
                    state.reply_storage != nullptr;
        if (connected) {
            enqueued = pm_ble_tx_enqueue(&state.tx, PM_BLE_TX_REPLY,
                                         bytes, length);
        }
        xSemaphoreGive(state.mutex);
        if (enqueued || !connected) return;
        if (time_reached(static_cast<uint32_t>(xTaskGetTickCount()),
                         static_cast<uint32_t>(deadline))) {
            xSemaphoreTake(state.mutex, portMAX_DELAY);
            increment(state.tx_reply_drop_count);
            xSemaphoreGive(state.mutex);
            return;
        }
        vTaskDelay(1);
    }
}

void ble_transport_event_output(const uint8_t *bytes, size_t length)
{
    if (!state.initialized || bytes == nullptr || length == 0) return;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    if (state.connected && state.authorized && state.subscribed &&
        state.event_storage != nullptr &&
        !pm_ble_tx_enqueue(&state.tx, PM_BLE_TX_EVENT, bytes, length)) {
        increment(state.tx_event_drop_count);
    }
    xSemaphoreGive(state.mutex);
}

BleTransportStatus ble_transport_status()
{
    BleTransportStatus status = {};
    pm_ble_command_metrics_t metrics = {};
    if (!state.initialized) return status;
    xSemaphoreTake(state.mutex, portMAX_DELAY);
    status.radio_running = state.radio_running;
    status.host_synced = state.host_synced;
    status.advertising = state.advertising;
    status.connected = state.connected;
    status.authorized = state.authorized;
    status.owner_present = state.owner_present;
    status.pairing_window_open =
        pm_ble_pairing_window_open(&state.pairing, now_ms());
    status.connect_count = state.connect_count;
    status.disconnect_count = state.disconnect_count;
    status.rx_byte_count = state.rx_byte_count;
    status.rx_line_count = state.rx_line_count;
    status.rx_drop_count = state.rx_drop_count;
    metrics = state.metrics;
    status.tx_byte_count = state.tx_byte_count;
    status.tx_reply_drop_count = state.tx_reply_drop_count;
    status.tx_event_drop_count = state.tx_event_drop_count;
    status.security_reject_count = state.security_reject_count;
    status.allocation_failure_count = state.allocation_failure_count;
    status.start_failure_count = state.start_diagnostics.failure_count;
    status.last_start_error_stage = state.start_diagnostics.last_error_stage;
    status.last_start_error_code = state.start_diagnostics.last_error_code;
    xSemaphoreGive(state.mutex);
    status.rx_oversize_count = metrics.rx_oversize_count;
    status.command_count = metrics.command_count;
    status.command_queue_high_water = metrics.queue_high_water;
    status.command_latency_p95_ms = pm_ble_command_metrics_p95_ms(&metrics);
    status.command_latency_p99_ms = pm_ble_command_metrics_p99_ms(&metrics);
    status.reconnect_count = metrics.reconnect_count;
    return status;
}
