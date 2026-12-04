#pragma once

// IDF driver boundary for deterministic tests of the real writer state machine.
// Signature verification and hashing themselves are exercised by the signed release and board tests.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#define CONFIG_SECURE_SIGNED_ON_UPDATE 1
#define CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME 1
#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
constexpr int ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1, NVS_READWRITE = 0, OTA_WITH_SEQUENTIAL_WRITES = 0;
using portMUX_TYPE = int;
constexpr int portMUX_INITIALIZER_UNLOCKED = 0, portMAX_DELAY = -1;
using StaticSemaphore_t = int;
using SemaphoreHandle_t = int*;
inline void portENTER_CRITICAL(int*) {}
inline void portEXIT_CRITICAL(int*) {}
inline auto xSemaphoreCreateMutexStatic(int* ptr) { return ptr; }
inline void xSemaphoreTake(int*, int) {}
inline void xSemaphoreGive(int*) {}

struct esp_app_desc_t { char version[32], project_name[32]; };
struct esp_partition_t { uint32_t address, size; const char* label; };
struct esp_partition_pos_t { uint32_t address, size; };
struct esp_image_metadata_t { uint32_t image_len; };
using esp_ota_handle_t = int;
enum esp_ota_img_states_t { ESP_OTA_IMG_VALID, ESP_OTA_IMG_PENDING_VERIFY };
using nvs_handle_t = int;

namespace fake
{
inline constexpr uint32_t image_size = 8192;
inline const esp_partition_t slots[] = {{0x10000, 0x1f0000, "ota_0"}, {0x200000, 0x1f0000, "ota_1"}};
inline esp_app_desc_t images[] = {{"1.0.0", "host_test_product"}, {"1.0.1", "host_test_product"}};
inline int running{}, selected{}, invalid = -1;
inline bool signature_valid = true, trial{}, marked_valid{}, rollback{};
inline uint32_t written{}, ends{}, activations{}, aborts{};
inline int64_t now = 1;
inline const char* record_path; // survives a simulated power cycle in a fresh subprocess
}
inline auto esp_app_get_description() { return &fake::images[fake::running]; }
inline auto esp_ota_get_running_partition() { return &fake::slots[fake::running]; }
inline auto esp_ota_get_next_update_partition(void*) { return &fake::slots[1 - fake::running]; }
inline auto esp_ota_get_last_invalid_partition() { return fake::invalid < 0 ? nullptr : &fake::slots[fake::invalid]; }
inline int esp_ota_get_state_partition(const esp_partition_t*, esp_ota_img_states_t* state)
{
    *state = fake::trial ? ESP_OTA_IMG_PENDING_VERIFY : ESP_OTA_IMG_VALID;
    return ESP_OK;
}
inline int esp_ota_begin(const esp_partition_t* slot, int, esp_ota_handle_t* handle)
{
    assert(slot != esp_ota_get_running_partition());
    fake::written = 0;
    *handle = 1;
    return ESP_OK;
}
inline int esp_ota_write(int handle, const uint8_t*, size_t size)
{
    assert(handle == 1);
    fake::written += static_cast<uint32_t>(size);
    return ESP_OK;
}
inline int esp_ota_end(int handle)
{
    assert(handle == 1 && fake::written == fake::image_size);
    ++fake::ends;
    return fake::signature_valid ? ESP_OK : -1;
}
inline void esp_ota_abort(int handle) { assert(handle == 1); ++fake::aborts; }
inline int esp_image_get_metadata(const esp_partition_pos_t*, esp_image_metadata_t* image)
{
    image->image_len = fake::image_size - 4096;
    return ESP_OK;
}
inline int esp_ota_get_partition_description(const esp_partition_t* slot, esp_app_desc_t* desc)
{
    *desc = fake::images[slot - fake::slots];
    return ESP_OK;
}
inline int esp_ota_set_boot_partition(const esp_partition_t* slot)
{
    ++fake::activations;
    fake::selected = static_cast<int>(slot - fake::slots);
    return ESP_OK;
}
inline int esp_ota_mark_app_valid_cancel_rollback() { fake::marked_valid = true; return ESP_OK; }
inline int esp_ota_mark_app_invalid_rollback_and_reboot() { fake::rollback = true; return ESP_OK; }
inline void esp_restart() { assert(false && "unexpected restart inside the deterministic writer"); }
inline auto esp_timer_get_time() { return fake::now; }
inline unsigned esp_random() { static uint32_t next = 100; return ++next; }

// The driver fixture emits a known digest after receiving the complete image.
struct mbedtls_sha256_context { size_t bytes; };
inline void mbedtls_sha256_init(mbedtls_sha256_context* ctx) { ctx->bytes = 0; }
inline int mbedtls_sha256_starts(mbedtls_sha256_context*, int) { return 0; }
inline int mbedtls_sha256_update(mbedtls_sha256_context* ctx, const uint8_t*, size_t size)
{ ctx->bytes += size; return 0; }
inline int mbedtls_sha256_finish(mbedtls_sha256_context* ctx, uint8_t* digest)
{
    assert(ctx->bytes == fake::image_size);
    std::memset(digest, 0xaa, 32);
    return 0;
}
inline void mbedtls_sha256_free(mbedtls_sha256_context*) {}

inline int nvs_open(const char*, int, int* handle) { *handle = 1; return ESP_OK; }
inline int nvs_commit(int) { return ESP_OK; }
inline void nvs_close(int) {}
inline int nvs_set_blob(int, const char*, const void* bytes, size_t size)
{
    auto* file = std::fopen(fake::record_path, "wb");
    if (!file) return -1;
    const auto written = std::fwrite(bytes, 1, size, file);
    std::fclose(file);
    return written == size ? ESP_OK : -1;
}
inline int nvs_get_blob(int, const char*, void* bytes, size_t* size)
{
    auto* file = std::fopen(fake::record_path, "rb");
    if (!file) return ESP_ERR_NVS_NOT_FOUND;
    const auto count = std::fread(bytes, 1, *size, file);
    std::fclose(file);
    *size = count;
    return ESP_OK;
}
