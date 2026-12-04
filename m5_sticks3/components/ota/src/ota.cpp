#include "c3/ota_release_source.hpp"
#include "ota_platform.hpp"
#include "writer.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

#if !CONFIG_SECURE_SIGNED_ON_UPDATE || !CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME || !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "OTA requires ESP-IDF signature verification on update, RSA-signed images, and application rollback."
#endif

namespace c3::ota
{
namespace
{
constexpr int64_t idle_us = 120000000;
Status info;
Status published;
portMUX_TYPE snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
void publish()
{
    portENTER_CRITICAL(&snapshot_lock);
    published = info;
    portEXIT_CRITICAL(&snapshot_lock);
}
detail::Release available;
detail::ReleaseSource provider{};
SemaphoreHandle_t mutex()
{
    static StaticSemaphore_t storage;
    static const auto handle = xSemaphoreCreateMutexStatic(&storage);
    return handle;
}
struct Lock
{
    Lock() { xSemaphoreTake(mutex(), portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex()); }
};
bool ready{};
esp_ota_handle_t stream{};
const esp_partition_t* target{};
mbedtls_sha256_context hash{};
uint8_t expected[32]{};
int64_t last_write{}, reboot_at{};

template <size_t N> void copy(char (&out)[N], const char* value)
{
    const auto size = strnlen(value, N - 1);
    std::memcpy(out, value, size);
    out[size] = '\0';
}
bool state(const char* name) { return std::strcmp(info.state, name) == 0; }
void set(const char* name, bool busy, const char* reason = "")
{
    copy(info.state, name);
    copy(info.error, reason);
    info.busy = busy;
    publish();
}
struct Record
{
    uint32_t job, size;
    char state[24], error[40], version[32], target[8];
};
bool persist()
{
    nvs_handle_t nvs;
    if (nvs_open("c3_ota", NVS_READWRITE, &nvs) != ESP_OK) return false;
    Record rec{info.job, info.size, {}, {}, {}, {}};
    copy(rec.state, info.state);
    copy(rec.error, info.error);
    copy(rec.version, info.version);
    if (target) copy(rec.target, target->label);
    const bool ok = nvs_set_blob(nvs, "result1", &rec, sizeof(rec)) == ESP_OK && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return ok;
}
void close_stream()
{
    if (stream) esp_ota_abort(stream);
    stream = 0;
    mbedtls_sha256_free(&hash);
}
bool fail(const char* reason)
{
    close_stream();
    set("failed", false, reason);
    if (!persist()) ESP_LOGE("ota", "Cannot persist OTA failure");
    return false;
}
int digit(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}
bool digest(const char* hex, uint8_t (&out)[32])
{
    if (!hex || strnlen(hex, 65) != 64) return false;
    for (size_t i = 0; i < sizeof(out); ++i)
    {
        const int hi = digit(hex[2 * i]), lo = digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = uint8_t((hi << 4) | lo);
    }
    return true;
}
bool numbers(const char* text, uint32_t (&parts)[3])
{
    if (!text || strnlen(text, 32) == 32) return false;
    for (size_t i = 0; i < 3; ++i)
    {
        if (*text < '0' || *text > '9' || (*text == '0' && text[1] >= '0' && text[1] <= '9')) return false;
        uint32_t value = 0;
        while (*text >= '0' && *text <= '9')
        {
            const auto number = uint32_t(*text++ - '0');
            if (value > (UINT32_MAX - number) / 10) return false;
            value = 10 * value + number;
        }
        parts[i] = value;
        if (i < 2 && *text++ != '.') return false;
    }
    return *text == 0;
}
bool newer(const char* version)
{
    uint32_t latest[3], running[3];
    if (!numbers(version, latest) || !numbers(esp_app_get_description()->version, running)) return false;
    for (size_t i = 0; i < 3; ++i)
        if (latest[i] != running[i]) return latest[i] > running[i];
    return false;
}
uint32_t next_job()
{
    uint32_t id;
    do { id = esp_random(); } while (!id || id == info.job);
    return id;
}
bool setup(uint32_t size, const char* sha256, const char* version)
{
    info.received = info.size = 0;
    info.version[0] = 0;
    target = esp_ota_get_next_update_partition(nullptr);
    if (!target || size < sizeof(esp_app_desc_t) || size > target->size) return fail("invalid_size");
    if (!newer(version)) return fail("invalid_version");
    if (!digest(sha256, expected)) return fail("invalid_sha256");
    info.received = 0;
    info.size = size;
    copy(info.version, version);
    set("receiving", true);
    if (!persist()) return fail("storage_error");
    if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &stream) != ESP_OK) return fail("flash_begin");
    mbedtls_sha256_init(&hash);
    if (mbedtls_sha256_starts(&hash, 0) != 0) return fail("sha256_init");
    last_write = esp_timer_get_time();
    return true;
}
bool image_matches()
{
    esp_app_desc_t desc{};
    const auto valid_field = [](const char (&s)[32]) { return std::memchr(s, 0, sizeof(s)) != nullptr; };
    const esp_partition_pos_t image{target->address, info.size};
    esp_image_metadata_t metadata{};
    constexpr uint32_t sector = 4096;
    // Bound metadata to the received object. Never borrow an old signature sector
    // that remains in the inactive slot after a truncated upload.
    if (esp_image_get_metadata(&image, &metadata) != ESP_OK ||
        ((metadata.image_len + sector - 1) / sector + 1) * sector != info.size) return false;
    return esp_ota_get_partition_description(target, &desc) == ESP_OK &&
           valid_field(desc.project_name) && valid_field(desc.version) &&
           std::strcmp(desc.project_name, esp_app_get_description()->project_name) == 0 &&
           std::strcmp(desc.version, info.version) == 0;
}
}

bool initialize()
{
    return detail::initialize_with_source({});
}
bool detail::initialize_with_source(ReleaseSource source)
{
    Lock lock;
    if (ready) return true;
    info = {};
    available = {};
    target = nullptr;
    const auto* running = esp_ota_get_running_partition();
    const auto* descriptor = esp_app_get_description();
    if (!running || !descriptor || !descriptor->project_name[0] ||
        !std::memchr(descriptor->project_name, 0, sizeof(descriptor->project_name)) ||
        !std::memchr(descriptor->version, 0, sizeof(descriptor->version)))
        return false;
    copy(info.slot, running->label);
    copy(info.running, descriptor->version);
    provider = source;
    info.https_configured = provider.active && provider.launch;
    nvs_handle_t nvs;
    if (nvs_open("c3_ota", NVS_READWRITE, &nvs) != ESP_OK) return false;
    Record rec{};
    size_t length = sizeof(rec);
    const auto result = nvs_get_blob(nvs, "result1", &rec, &length);
    nvs_close(nvs);
    if (result != ESP_ERR_NVS_NOT_FOUND)
    {
        if (result != ESP_OK || length != sizeof(rec)) return false;
        rec.state[sizeof(rec.state)-1] = rec.error[sizeof(rec.error)-1] = 0;
        rec.version[sizeof(rec.version)-1] = rec.target[sizeof(rec.target)-1] = 0;
        info.job = rec.job;
        info.size = rec.size;
        if (std::strcmp(rec.state, "confirmed") == 0) info.received = info.size;
        copy(info.version, rec.version);
        set(rec.state, false, rec.error);
        if (state("reboot_pending"))
        {
            if (strcmp(rec.target, info.slot) != 0)
            {
                const auto* rejected = esp_ota_get_last_invalid_partition();
                if (rejected && strcmp(rejected->label, rec.target) == 0) set("rolled_back", false, "boot_validation");
                else set("failed", false, "activation_interrupted");
            }
            else if (pending_boot()) set("validating", true);
            else { info.received = info.size; set("confirmed", false); }
            if (!state("validating") && !persist()) return false;
        }
        else if (state("receiving") || state("checking") || state("downloading"))
        {
            set("failed", false, "interrupted");
            if (!persist()) return false;
        }
    }
    ready = true;
    publish();
    return true;
}
static void stop_writer()
{
    Lock lock;
    // Keep the activation record intact until the *previous* slot can observe
    // a failed boot. Startup cleanup may run immediately before rollback.
    if (info.busy && !state("validating")) fail("stopped");
}
void deinitialize()
{
    // With no in-flight transfer no OTA handle exists and no writer is needed.
    {
        Lock lock;
        if (!ready || reboot_at) return;
        ready = false;
        if (!stream)
        {
            if (info.busy && !state("validating")) fail("stopped");
            return;
        }
    }
    detail::Command stop{detail::Operation::stop};
    if (!detail::submit(stop)) ESP_LOGE("ota", "Writer shutdown did not complete");
}
bool pending_boot()
{
    const auto* running = esp_ota_get_running_partition();
    esp_ota_img_states_t image_state{};
    return running && esp_ota_get_state_partition(running, &image_state) == ESP_OK &&
           image_state == ESP_OTA_IMG_PENDING_VERIFY;
}
bool suspend_if_idle()
{
    Lock lock;
    if (info.busy || reboot_at) return false;
    ready = false;
    return true;
}
bool confirm_boot(bool healthy)
{
    if (!pending_boot()) return true;
    if (!healthy) return esp_ota_mark_app_invalid_rollback_and_reboot() == ESP_OK;
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) return false;
    Lock lock;
    if (ready)
    {
        info.received = info.size;
        set("confirmed", false);
        return persist();
    }
    return true;
}
Status status()
{
    portENTER_CRITICAL(&snapshot_lock);
    const auto current = published;
    portEXIT_CRITICAL(&snapshot_lock);
    return current;
}
static bool begin_local(uint32_t size, const char* sha256, const char* version, uint32_t& job)
{
    Lock lock;
    if (!ready || info.busy || pending_boot()) return false;
    info.job = job = next_job();
    return setup(size, sha256, version);
}
static bool append(uint32_t job, uint32_t offset, const uint8_t* bytes, size_t length)
{
    Lock lock;
    if (!ready || !job || job != info.job || !state("receiving") || !bytes || !length ||
        offset != info.received || length > info.size - offset) return false;
    if (esp_ota_write(stream, bytes, length) != ESP_OK) return fail("flash_write");
    if (mbedtls_sha256_update(&hash, bytes, length) != 0) return fail("sha256_update");
    info.received += length;
    last_write = esp_timer_get_time();
    publish();
    return true;
}
static bool activate(uint32_t job)
{
    Lock lock;
    if (!ready || !job || job != info.job || !state("receiving") || info.received != info.size) return false;
    uint8_t actual[32];
    if (mbedtls_sha256_finish(&hash, actual) != 0 || memcmp(actual, expected, sizeof(actual))) return fail("sha256_mismatch");
    set("verifying", true);
    const auto err = esp_ota_end(stream);
    stream = 0; // IDF releases the handle on both success and failure.
    if (err != ESP_OK) return fail("image_verification");
    if (!image_matches()) return fail("image_metadata");
    mbedtls_sha256_free(&hash);
    set("reboot_pending", true);
    if (!persist()) return fail("storage_error");
    if (esp_ota_set_boot_partition(target) != ESP_OK) return fail("activation_failed");
    reboot_at = esp_timer_get_time() + 1000000;
    return true;
}
static bool cancel_writer(uint32_t job)
{
    Lock lock;
    if (!ready || !job || job != info.job || !(state("checking") || state("downloading") || state("receiving"))) return false;
    close_stream();
    set("canceled", false);
    return persist();
}
bool check_https(uint32_t& job)
{
    Lock lock;
    if (!ready || info.busy || !info.https_configured || provider.active() || pending_boot()) return false;
    info.job = job = next_job();
    info.size = info.received = info.available_size = 0;
    info.available_version[0] = info.version[0] = 0;
    available = {};
    set("checking", true);
    return provider.launch(job, nullptr) || fail("https_worker");
}
bool start_https(uint32_t& job)
{
    Lock lock;
    if (!ready || info.busy || !info.https_configured || provider.active() || !state("available") ||
        !available.size || pending_boot()) return false;
    info.job = job = next_job();
    set("downloading", true);
    return provider.launch(job, &available) || fail("https_worker");
}
bool begin(Source source, uint32_t size, const char* sha256, const char* version, uint32_t& job)
{
    if (source != Source::local || !version || !sha256) return false;
    detail::Command cmd{detail::Operation::begin_local};
    cmd.size = size;
    if (strnlen(version, sizeof(cmd.version)) < sizeof(cmd.version)) copy(cmd.version, version);
    if (strnlen(sha256, sizeof(cmd.sha256)) < sizeof(cmd.sha256)) copy(cmd.sha256, sha256);
    const bool result = detail::submit(cmd);
    job = cmd.job;
    return result;
}
bool write(uint32_t job, uint32_t offset, const uint8_t* bytes, size_t length)
{
    if (!bytes || !length || length > UINT32_MAX - offset) return false;
    detail::Command cmd{detail::Operation::append};
    cmd.job = job;
    for (size_t sent = 0; sent < length; sent += cmd.length)
    {
        cmd.offset = offset + sent;
        cmd.data = bytes + sent;
        cmd.length = std::min(length - sent, detail::writer_block);
        if (!detail::submit(cmd)) return false;
    }
    return true;
}
bool finish(uint32_t job)
{
    detail::Command cmd{detail::Operation::finish};
    cmd.job = job;
    return detail::submit(cmd);
}
bool cancel(uint32_t job)
{
    detail::Command cmd{detail::Operation::cancel};
    cmd.job = job;
    return detail::submit(cmd);
}
namespace detail
{
bool validate_release(const Release& release)
{
    uint8_t bytes[32];
    uint32_t parts[3];
    const auto* slot = esp_ota_get_next_update_partition(nullptr);
    return slot && release.size >= sizeof(esp_app_desc_t) && release.size <= slot->size &&
           numbers(release.version, parts) && digest(release.sha256, bytes);
}
bool begin_download(uint32_t job, const Release& release)
{
    Command cmd{Operation::begin_https};
    cmd.job = job;
    cmd.size = release.size;
    copy(cmd.version, release.version);
    copy(cmd.sha256, release.sha256);
    return submit(cmd);
}
void checked(uint32_t job, const Release& release)
{
    Lock lock;
    if (!ready || job != info.job || !state("checking")) return;
    available = release;
    info.available_size = release.size;
    copy(info.available_version, release.version);
    set(newer(release.version) ? "available" : "up_to_date", false);
}
void failed(uint32_t job, const char* reason)
{
    {
        Lock lock;
        if (!ready || info.job != job || !info.busy) return;
        if (!stream && (state("checking") || state("downloading")))
        {
            fail(reason);
            return;
        }
    }
    Command cmd{Operation::fail};
    cmd.job = job;
    copy(cmd.error, reason);
    if (!submit(cmd)) ESP_LOGW("ota", "Transport failure could not be delivered to the writer");
}
bool writer_tick()
{
    Lock lock;
    const auto now = esp_timer_get_time();
    if (reboot_at && now >= reboot_at) esp_restart();
    if (state("receiving"))
    {
        if (!ready) fail("stopped");
        else if (now - last_write >= idle_us) fail("upload_timeout");
    }
    return reboot_at || state("receiving");
}
bool execute(Command& cmd)
{
    switch (cmd.operation)
    {
    case Operation::begin_local: return begin_local(cmd.size, cmd.sha256, cmd.version, cmd.job);
    case Operation::begin_https: {
        Lock lock;
        return ready && cmd.job == info.job && state("downloading") && setup(cmd.size, cmd.sha256, cmd.version);
    }
    case Operation::append: return append(cmd.job, cmd.offset, cmd.data, cmd.length);
    case Operation::finish: return activate(cmd.job);
    case Operation::cancel: return cancel_writer(cmd.job);
    case Operation::stop: stop_writer(); return true;
    case Operation::fail: {
        Lock lock;
        if (ready && cmd.job == info.job && (state("checking") || state("downloading") || state("receiving")))
            fail(cmd.error);
        return true;
    }
    }
    return false;
}
}
} // namespace c3::ota
