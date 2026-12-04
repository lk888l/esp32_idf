#include <cstdio>

#include "c3/ble_ota.hpp"
#include "c3/ota.hpp"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "receiver.hpp"
#include "sdkconfig.h"

extern "C"
{
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
}

#if !CONFIG_BT_NIMBLE_SM_SC_ONLY || CONFIG_BT_NIMBLE_SM_LEGACY || CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS
#error "BLE OTA requires NimBLE Secure Connections only, with production keys"
#endif

namespace c3::ble_ota
{
namespace
{
constexpr ble_uuid128_t uuid(uint8_t id)
{
    ble_uuid128_t result{};
    result.u.type = BLE_UUID_TYPE_128;
    for (size_t i = 0; i < sizeof(service_uuid_le); ++i) result.value[i] = service_uuid_le[i];
    result.value[12] = id;
    return result;
}
constexpr auto service = uuid(0x10), control = uuid(0x11), data = uuid(0x12), status = uuid(0x13);
Receiver receiver;
Backend backend;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Guard
{
    Guard() { portENTER_CRITICAL(&mux); }
    ~Guard() { portEXIT_CRITICAL(&mux); }
};
TaskHandle_t worker_handle{};
SemaphoreHandle_t worker_exited{};
StaticSemaphore_t exit_storage{};
bool stopping{};
// Only the host thread touches the active handle and long-read snapshot.
uint16_t link = BLE_HS_CONN_HANDLE_NONE;
char snapshot[BLE_ATT_ATTR_MAX_LEN + 1]{};
size_t snapshot_size{};

// Host-thread state for one inbound transfer. The central decides whether
// to accept either update. Disconnect discards the link's timing settings.
ble_npl_callout timing_timer{};
bool timing_timer_ready{};
struct TransferTiming
{
    uint32_t job{};
    uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
    ble_gap_upd_params previous{};
    bool requested{};
} timing;

bool check_timing_later()
{
    return ble_npl_callout_reset(&timing_timer, ble_npl_time_ms_to_ticks32(1000)) == 0;
}

void check_timing(ble_npl_event*)
{
    if (!timing.job) return;
    const auto s = backend.status(backend.context);
    if (link == timing.handle && timing.job == s.job && !std::strcmp(s.state, "receiving") &&
        check_timing_later()) return;
    // The fast request may still be in flight when a short transfer cancels.
    if (timing.requested &&
        ble_gap_update_params(timing.handle, &timing.previous) == BLE_HS_EALREADY &&
        check_timing_later()) return;
    timing = {};
}

void request_transfer_timing(const ble_gap_conn_desc& conn, uint32_t owned, const ota::Status& s)
{
    if (!timing_timer_ready || timing.job || !owned || owned != s.job ||
        std::strcmp(s.state, "receiving") || conn.role != BLE_GAP_ROLE_SLAVE ||
        (conn.conn_itvl <= 12 && conn.conn_latency == 0)) return;

    // The authenticated status read delivering the BEGIN receipt is the first
    // point where this host thread knows the writer granted this link the job.
    if (!check_timing_later()) return;
    timing.job = owned;
    timing.handle = conn.conn_handle;
    timing.previous.itvl_min = timing.previous.itvl_max = conn.conn_itvl;
    timing.previous.latency = conn.conn_latency;
    timing.previous.supervision_timeout = conn.supervision_timeout;
    auto fast = timing.previous;
    fast.itvl_min = 6;   // 7.5 ms, units of 1.25 ms
    fast.itvl_max = 12;  // 15 ms
    fast.latency = 0;
    const int result = ble_gap_update_params(timing.handle, &fast);
    ESP_LOGI("ble_ota", "request 7.5-15 ms from interval %u x 1.25 ms, result %d",
             unsigned(conn.conn_itvl), result);
    timing.requested = result == 0;
    if (result == BLE_HS_EALREADY) timing = {}; // Retry after the peer's current update.
}

// Numeric fields are bounded by the backend types. Escape every string so even
// an application-supplied running version cannot alter the JSON envelope.
bool string_field(char*& out, const char* key, const char* value)
{
    const auto end = snapshot + sizeof(snapshot) - 1;
    const auto append = [&](char c)
    {
        if (out == end) return false;
        *out++ = c;
        return true;
    };
    const auto key_size = std::strlen(key);
    if (size_t(end - out) < key_size + 5) return false;
    *out++ = ',';
    *out++ = '"';
    std::memcpy(out, key, key_size);
    out += key_size;
    *out++ = '"';
    *out++ = ':';
    *out++ = '"';
    constexpr char hex[] = "0123456789abcdef";
    while (*value)
    {
        const auto ch = static_cast<unsigned char>(*value++);
        if (ch < 0x20)
        {
            if (size_t(end - out) < 6) return false;
            *out++ = '\\';
            *out++ = 'u';
            *out++ = '0';
            *out++ = '0';
            *out++ = hex[ch >> 4];
            *out++ = hex[ch & 15];
        }
        else
        {
            if ((ch == '"' || ch == '\\') && !append('\\')) return false;
            if (!append(char(ch))) return false;
        }
    }
    return append('"');
}

bool capture_status(const ble_gap_conn_desc& conn)
{
    uint8_t req;
    uint32_t owned;
    char result[sizeof(receiver.result)];
    {
        Guard lock;
        req = receiver.last_req;
        owned = receiver.owned_job();
        std::memcpy(result, receiver.result, sizeof(result));
    }
    const auto s = backend.status(backend.context);
    request_transfer_timing(conn, owned, s);
    const int n = std::snprintf(
        snapshot, sizeof(snapshot),
        "{\"job\":%lu,\"received\":%lu,\"size\":%lu,\"busy\":%s,\"https_configured\":%s,\"req\":%u",
        static_cast<unsigned long>(s.job), static_cast<unsigned long>(s.received),
        static_cast<unsigned long>(s.size), s.busy ? "true" : "false",
        s.https_configured ? "true" : "false", unsigned(req));
    if (n < 0 || size_t(n) >= sizeof(snapshot)) return false;
    char* out = snapshot + n;
    if (!string_field(out, "state", s.state) || !string_field(out, "error", s.error) ||
        !string_field(out, "version", s.version) || !string_field(out, "running", s.running) ||
        !string_field(out, "slot", s.slot) || !string_field(out, "result", result) ||
        out == snapshot + sizeof(snapshot) - 1)
        return false;
    *out++ = '}';
    *out = 0;
    snapshot_size = size_t(out - snapshot);
    return true;
}

int access(uint16_t handle, uint16_t, ble_gatt_access_ctxt* ctx, void*)
{
    ble_gap_conn_desc conn{};
    if (handle == BLE_HS_CONN_HANDLE_NONE || handle != link || ble_gap_conn_find(handle, &conn) ||
        !conn.sec_state.encrypted || !conn.sec_state.authenticated || !conn.sec_state.bonded ||
        conn.sec_state.key_size != 16)
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;

    if (ctx->chr->uuid == &status.u)
    {
        if (ctx->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
        if (!ctx->offset)
        {
            snapshot_size = 0;
            if (!capture_status(conn)) return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (!snapshot_size || ctx->offset > snapshot_size) return BLE_ATT_ERR_INVALID_OFFSET;
        // NimBLE slices the complete callback value at offset for Read Blob.
        return os_mbuf_append(ctx->om, snapshot, snapshot_size) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_READ_NOT_PERMITTED;
    const auto n = OS_MBUF_PKTLEN(ctx->om);
    uint8_t bytes[BLE_ATT_ATTR_MAX_LEN];
    if (!n || n > sizeof(bytes)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (os_mbuf_copydata(ctx->om, 0, n, bytes)) return BLE_ATT_ERR_UNLIKELY;
    Input accepted;
    if (ctx->chr->uuid == &control.u)
    {
        uint32_t observed;
        {
            Guard lock;
            observed = receiver.owned_job();
        }
        const auto s = observed ? backend.status(backend.context) : ota::Status{};
        Guard lock;
        receiver.observe(observed, s.job, std::strcmp(s.state, "receiving") == 0);
        accepted = receiver.control({bytes, n});
    }
    else
    {
        Guard lock;
        accepted = receiver.data({bytes, n});
    }
    if (accepted == Input::ready) xTaskNotifyGive(worker_handle);
    if (accepted == Input::busy) return BLE_ATT_ERR_INSUFFICIENT_RES;
    return accepted == Input::invalid ? BLE_ATT_ERR_VALUE_NOT_ALLOWED : 0;
}

constexpr uint16_t write_flags =
    BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_AUTHEN | BLE_GATT_CHR_F_WRITE_ENC;
constexpr uint16_t read_flags =
    BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_AUTHEN | BLE_GATT_CHR_F_READ_ENC;
constexpr ble_gatt_chr_def characteristic(const ble_uuid128_t& id, uint16_t flags)
{
    ble_gatt_chr_def chr{};
    chr.uuid = &id.u;
    chr.access_cb = access;
    chr.flags = flags;
    chr.min_key_size = 16;
    return chr;
}
constexpr ble_gatt_chr_def characteristics[] = {characteristic(control, write_flags),
                                                characteristic(data, write_flags),
                                                characteristic(status, read_flags),
                                                {}};
const ble_gatt_svc_def services[] = {{.type = BLE_GATT_SVC_TYPE_PRIMARY,
                                      .uuid = &service.u,
                                      .includes = nullptr,
                                      .characteristics = characteristics},
                                     {}};

bool execute(const Work& w, uint32_t& job)
{
    const auto& c = w.command;
    switch (c.op)
    {
        case Op::begin:
            return backend.begin(backend.context, c.size, c.digest, c.version, job);
        case Op::flush:
            return backend.write(backend.context, c.job, c.offset, w.block.data(), w.block.size());
        case Op::finish:
            return backend.finish(backend.context, c.job);
        case Op::cancel:
            return backend.cancel(backend.context, c.job);
    }
    return false;
}

void run(void*)
{
    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        bool done = false;
        for (;;)
        {
            Work work;
            const char* error;
            {
                Guard lock;
                if (!receiver.next(work))
                {
                    done = stopping;
                    break;
                }
                error = receiver.validate(work);
            }
            uint32_t assigned_job{};
            ota::Status state;
            if (!error && !execute(work, assigned_job))
            {
                state = backend.status(backend.context);
                if (work.cleanup && state.job == work.command.job &&
                    std::strcmp(state.state, "receiving") == 0)
                {
                    // The writer can temporarily run out of queue space or memory.
                    // Keep this orphan quarantined until cancellation or backend expiry.
                    vTaskDelay(pdMS_TO_TICKS(100));
                    continue;
                }
                error = state.error[0] ? state.error : state.busy ? "busy" : "ota_error";
            }
            Guard lock;
            receiver.complete(work, assigned_job, error);
        }
        if (done) break;
    }
    xSemaphoreGive(worker_exited);
    vTaskDelete(nullptr);
}
}  // namespace

esp_err_t register_service(const Backend& supplied)
{
    if (worker_handle) return ESP_ERR_INVALID_STATE;
    if (!supplied.status || !supplied.begin || !supplied.write || !supplied.finish ||
        !supplied.cancel)
        return ESP_ERR_INVALID_ARG;
    if (ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return ESP_FAIL;
    backend = supplied;
    worker_exited = xSemaphoreCreateBinaryStatic(&exit_storage);
    stopping = false;
    if (xTaskCreate(run, "ble_ota", 3072, nullptr, 3, &worker_handle) != pdPASS)
    {
        worker_handle = nullptr;
        return ESP_ERR_NO_MEM;
    }
    timing_timer_ready = ble_npl_callout_init(&timing_timer, nimble_port_get_dflt_eventq(),
                                              check_timing, nullptr) == 0;
    return ESP_OK;
}

void reset_link()
{
    if (timing.requested) ble_gap_update_params(timing.handle, &timing.previous);
    timing = {};
    link = BLE_HS_CONN_HANDLE_NONE;
    snapshot_size = 0;
    if (!worker_handle) return;
    {
        Guard lock;
        receiver.disconnect();
    }
    xTaskNotifyGive(worker_handle);
}

void on_gap_event(const ble_gap_event& e)
{
    if (e.type == BLE_GAP_EVENT_DISCONNECT && timing.handle == e.disconnect.conn.conn_handle)
        timing = {};
    if (e.type == BLE_GAP_EVENT_CONN_UPDATE && timing.handle == e.conn_update.conn_handle) {
        if (e.conn_update.status != 0) timing.requested = false;
        ble_gap_conn_desc conn{};
        if (ble_gap_conn_find(timing.handle, &conn) == 0)
            ESP_LOGI("ble_ota", "interval %u x 1.25 ms, latency %u, update status %d",
                     unsigned(conn.conn_itvl), unsigned(conn.conn_latency), e.conn_update.status);
    }
    if (e.type == BLE_GAP_EVENT_CONNECT && !e.connect.status && link == BLE_HS_CONN_HANDLE_NONE)
    {
        reset_link();
        link = e.connect.conn_handle;
    }
    else if (e.type == BLE_GAP_EVENT_DISCONNECT && e.disconnect.conn.conn_handle == link)
        reset_link();
    else if (e.type == BLE_GAP_EVENT_REPEAT_PAIRING && e.repeat_pairing.conn_handle == link)
        reset_link();
    else if (e.type == BLE_GAP_EVENT_ENC_CHANGE)
    {
        if (e.enc_change.status && e.enc_change.conn_handle == link)
            reset_link();
        else if (!e.enc_change.status && link == BLE_HS_CONN_HANDLE_NONE)
            link = e.enc_change.conn_handle;
    }
}

void shutdown()
{
    if (!worker_handle) return;
    if (timing_timer_ready)
    {
        ble_npl_callout_stop(&timing_timer);
        ble_npl_callout_deinit(&timing_timer);
        timing_timer_ready = false;
    }
    timing = {};
    {
        Guard lock;
        receiver.disconnect();
        stopping = true;
    }
    xTaskNotifyGive(worker_handle);
    xSemaphoreTake(worker_exited, portMAX_DELAY);
    worker_handle = nullptr;
    link = BLE_HS_CONN_HANDLE_NONE;
    snapshot_size = 0;
}
}  // namespace c3::ble_ota
