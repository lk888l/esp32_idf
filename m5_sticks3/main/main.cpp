#include "app_manager.hpp"
#include "app_modules.hpp"
#include "button_event_bus.hpp"
#include "c3/ota.hpp"
#include "connectivity_runtime.hpp"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "sleep_service.hpp"

#include <memory>
#include <utility>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr char tag[] = "main";

// A trial still pending verification rolls back in the bootloader on reset.
// The ESP timer task can reset the chip even if module initialization blocks.
esp_timer_handle_t arm_trial_guard()
{
    esp_timer_handle_t timer = nullptr;
    esp_timer_create_args_t args{};
    args.callback = [](void*) { esp_restart(); };
    args.name = "ota_first_boot";
    if (esp_timer_create(&args, &timer) != ESP_OK ||
        esp_timer_start_once(timer, 30'000'000) != ESP_OK) {
        ESP_LOGE(tag, "could not arm OTA trial timer");
        c3::ota::confirm_boot(false);
        esp_restart();
    }
    return timer;
}

#if CONFIG_M5_CONNECTIVITY_BLE_ENABLED
bool wait_for_ble(app::AppManager& manager)
{
    const int64_t deadline = esp_timer_get_time() + 5'000'000;
    do {
        manager.process_all();
        const auto ble = connectivity::snapshot().ble;
        if (ble.advertising || ble.connected) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    } while (esp_timer_get_time() < deadline);
    ESP_LOGE(tag, "BLE did not start advertising during OTA trial");
    return false;
}
#endif
} // namespace

extern "C" void app_main(void)
{
    const auto trial_guard = c3::ota::pending_boot() ? arm_trial_guard() : nullptr;
    sleep_service::restore_after_wake();
    app::ButtonEventBus button_events;
    app::AppManager manager;

    const auto register_module = [&](std::unique_ptr<AppModule> module) {
        const app::RegistrationResult result = manager.register_module(std::move(module));
        if (!result) {
            const std::string_view module_name =
                result.module_name.empty() ? std::string_view{"<unnamed>"} : result.module_name;
            ESP_LOGE(tag, "failed to register module '%.*s' (status=%u)",
                     static_cast<int>(module_name.size()), module_name.data(),
                     static_cast<unsigned>(result.status));
        }
        return static_cast<bool>(result);
    };

    if (!register_module(app_modules::create_board_module()) ||
        !register_module(app_modules::create_motion_module()) ||
        !register_module(app_modules::create_wave_module()) ||
        !register_module(app_modules::create_connectivity_module()) ||
        !register_module(app_modules::create_peripheral_module()) ||
        !register_module(app_modules::create_ui_module(button_events)) ||
        !register_module(app_modules::create_button_module(button_events))) {
        c3::ota::confirm_boot(false);
        return;
    }

    const app::LifecycleResult initialized = manager.initialize_all();
    if (!initialized) {
        const std::string_view module_name =
            initialized.module_name.empty() ? std::string_view{"<unknown>"}
                                            : initialized.module_name;
        ESP_LOGE(tag, "application initialization failed at '%.*s' (status=%u)",
                 static_cast<int>(module_name.size()), module_name.data(),
                 static_cast<unsigned>(initialized.status));
        c3::ota::confirm_boot(false);
        if (manager.has_cleanup_failure()) {
            ESP_LOGE(tag, "cleanup is incomplete; retaining module storage for task safety");
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
        return;
    }
    // Wi-Fi starts its HTTP server synchronously. A trial can verify the BLE
    // host locally after sync without depending on a router or remote client.
    bool healthy = c3::ota::initialize();
    if (!healthy) ESP_LOGE(tag, "OTA initialization failed");
    if (trial_guard) {
#if CONFIG_M5_CONNECTIVITY_BLE_ENABLED
        healthy = healthy && wait_for_ble(manager);
#endif
        if (!healthy || !c3::ota::confirm_boot(true)) {
            ESP_LOGE(tag, "OTA trial failed; requesting rollback");
            c3::ota::confirm_boot(false);
            esp_restart();
        }
        esp_timer_stop(trial_guard);
        esp_timer_delete(trial_guard);
    }
    const auto firmware = c3::ota::status();
    ESP_LOGI(tag, "M5-StickS3 Motion UI started (firmware %s, %s, %s)",
             firmware.running, firmware.slot, firmware.state);

    while (true) {
        button_events.dispatch_pending();
        manager.process_all();
        uint32_t sleep_seconds = 0;
        if (sleep_service::take_request(sleep_seconds)) {
            sleep_service::enter_deep_sleep(manager, sleep_seconds);
            if (!manager.is_running()) {
                // A failed teardown or power transaction cannot leave a half
                // stopped application running. Boot restores rails and pads.
                ESP_LOGW(tag, "restarting after unsuccessful sleep preparation");
                esp_restart();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
