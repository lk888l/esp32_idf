#pragma once
#include <cstdint>

#include "c3/ota.hpp"
#include "esp_err.h"

struct ble_gap_event;

namespace c3::ble_ota
{
inline constexpr uint8_t service_uuid_le[16] = {0x00, 0xc3, 0x40, 0xc3, 0xd1, 0x7b, 0x37, 0x9e,
                                                0x63, 0x4c, 0x15, 0x1b, 0x10, 0x00, 0x51, 0x7f};

// status must return a bounded thread-safe snapshot promptly (called from the BLE host).
// Writer operations run on the OTA service worker and return their final outcomes.
// begin grants one exclusive job. finish verifies and activates the image. cancel releases it.
// The function table is copied on registration. Keep context alive until shutdown returns.
struct Backend
{
    void* context{};
    ota::Status (*status)(void*){};
    bool (*begin)(void*, uint32_t size, const char* sha256, const char* version, uint32_t& job){};
    bool (*write)(void*, uint32_t job, uint32_t offset, const uint8_t* bytes, size_t length){};
    bool (*finish)(void*, uint32_t job){};
    bool (*cancel)(void*, uint32_t job){};
};

// Initialize the OTA backend and NimBLE port first. Register before the host starts.
esp_err_t register_service(const Backend& backend);
esp_err_t register_service();
// Forward GAP events on the host thread. This service accepts one bonded, authenticated peer.
void on_gap_event(const ble_gap_event& event);
// Forward host resets and local authentication revocation on the host thread.
void reset_link();
// Stop the host before shutdown. Keep the OTA backend alive until shutdown returns.
void shutdown();
}  // namespace c3::ble_ota
