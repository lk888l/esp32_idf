#pragma once

#include "app_module.hpp"
#include "logger.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "sdkconfig.h"

namespace wifi {

class WiFiStationModule final : public AppModule {
public:
    bool initialize() override;
    bool deinitialize() override;
    void process() override;
    bool is_initialized() const override { return initialized_; }
    std::string_view name() const override { return "wifi_station"; }

private:
    static void eventHandler(void* arg,
                             esp_event_base_t event_base,
                             int32_t event_id,
                             void* event_data);

    void handleEvent(esp_event_base_t event_base, int32_t event_id, void* event_data);
    esp_err_t startStation();
    esp_err_t startWithConfig();
    void selectBootNetwork();
    void tryNetwork(std::string_view ssid, std::string_view password);
    void restoreNetwork();
    void finishConnection();
    const wifi_config_t& activeConfig() const;
    void scheduleRetry();

    struct ConsoleInput {
        char line[256]{};
        size_t used = 0;
        bool active = false;
    };
    void startConsole();
    void stopConsole();
    void pollConsole();
    void consumeInput(ConsoleInput& input, const char* bytes, int count);
    void runCommand(char* line);
    void printStatus();

    enum class State { Stopped, Idle, Reconfigure, Starting, WaitingToRetry, Connecting,
                       AwaitingIp, GotIp, Online };

    ium::Logger log_{"wifi"};
    esp_netif_t* netif_ = nullptr;
    esp_event_handler_instance_t wifi_handler_ = nullptr;
    esp_event_handler_instance_t ip_handler_ = nullptr;
    std::mutex mutex_;
    ConsoleInput primary_input_;
    ConsoleInput usb_input_;
#if CONFIG_ESP_CONSOLE_USB_CDC
    int stdin_flags_ = 0;
#endif
    wifi_config_t preferred_{};
    wifi_config_t trial_{};
    State state_ = State::Stopped;
    int64_t deadline_us_ = 0;
    int64_t trial_deadline_us_ = 0;
    char ip_[16]{};
    unsigned retry_count_ = 0;
    bool remember_preferred_ = false;
    bool retried_invalid_pmkid_ = false;
    bool owns_event_loop_ = false;
    bool driver_initialized_ = false;
    bool initialized_ = false;
};

} // namespace wifi
