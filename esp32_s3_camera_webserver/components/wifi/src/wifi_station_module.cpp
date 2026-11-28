#include "wifi_station_module.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "esp_check.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

namespace wifi {
namespace {

constexpr int64_t kConnectTimeoutUs = CONFIG_CAMERA_WEB_WIFI_CONNECT_TIMEOUT_MS * 1000LL;
constexpr char kPlaceholderSsid[] = "YOUR_WIFI_SSID";

// Keep the on-flash format independent of the ESP-IDF station configuration layout.
struct Credentials {
    char ssid[33];
    char password[65];
    uint8_t from_serial;
};

bool makeConfig(std::string_view ssid, std::string_view password, wifi_config_t& config)
{
    const bool hex_psk = password.size() == 64 &&
        std::all_of(password.begin(), password.end(), [](unsigned char c) { return std::isxdigit(c); });
    if (ssid.empty() || ssid.size() > sizeof(config.sta.ssid) ||
        (!password.empty() && !hex_psk && (password.size() < 8 || password.size() > 63))) {
        return false;
    }
    config = {};
    std::memcpy(config.sta.ssid, ssid.data(), ssid.size());
    if (!password.empty()) {
        std::memcpy(config.sta.password, password.data(), password.size());
    }
    return true;
}

esp_err_t loadCredentials(Credentials& record)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("camera_wifi", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }
    size_t size = sizeof(record);
    err = nvs_get_blob(handle, "station", &record, &size);
    nvs_close(handle);
    if (err == ESP_OK &&
        (size != sizeof(record) || record.ssid[32] || record.password[64] || record.from_serial > 1)) {
        return ESP_ERR_INVALID_ARG;
    }
    return err;
}

esp_err_t saveCredentials(const wifi_config_t& config, bool from_serial)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("camera_wifi", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    Credentials record{};
    record.from_serial = from_serial;
    std::memcpy(record.ssid, config.sta.ssid, sizeof(config.sta.ssid));
    std::memcpy(record.password, config.sta.password, sizeof(config.sta.password));
    err = nvs_set_blob(handle, "station", &record, sizeof(record));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

} // namespace

void WiFiStationModule::selectBootNetwork()
{
    Credentials record{};
    esp_err_t saved = loadCredentials(record);
    if (saved == ESP_OK && !makeConfig(record.ssid, record.password, preferred_)) {
        saved = ESP_ERR_INVALID_ARG;
    }
    if (saved == ESP_OK && record.from_serial) {
        log_.info("using saved Wi-Fi credentials");
        return;
    }
    if (saved != ESP_OK && saved != ESP_ERR_NVS_NOT_FOUND) {
        log_.warn("could not read saved Wi-Fi credentials ({})", esp_err_to_name(saved));
    }
    constexpr std::string_view ssid = CONFIG_CAMERA_WEB_WIFI_SSID;
    constexpr std::string_view password = CONFIG_CAMERA_WEB_WIFI_PASSWORD;
    if (!ssid.empty() && ssid != kPlaceholderSsid) {
        if (makeConfig(ssid, password, preferred_)) {
            remember_preferred_ = saved != ESP_OK || ssid != record.ssid || password != record.password;
            return;
        }
        log_.warn("invalid Wi-Fi credentials in menuconfig");
    }
    if (saved == ESP_OK) {
        log_.info("using saved Wi-Fi credentials");
        return;
    }

    // Older firmware stored the complete station profile in the Wi-Fi driver's NVS.
    wifi_config_t legacy{};
    if (esp_wifi_get_config(WIFI_IF_STA, &legacy) == ESP_OK && legacy.sta.ssid[0] &&
        std::strncmp(reinterpret_cast<const char*>(legacy.sta.ssid), kPlaceholderSsid,
                     sizeof(legacy.sta.ssid)) != 0) {
        preferred_ = legacy;
        log_.info("using the network already saved on this board");
    } else {
        log_.info("waiting for serial Wi-Fi setup");
    }
}

const wifi_config_t& WiFiStationModule::activeConfig() const
{
    return trial_deadline_us_ ? trial_ : preferred_;
}

esp_err_t WiFiStationModule::startWithConfig()
{
    wifi_config_t config;
    {
        std::lock_guard lock(mutex_);
        config = activeConfig();
        state_ = State::Starting;
        deadline_us_ = 0;
        retry_count_ = 0;
        retried_invalid_pmkid_ = false;
    }
    if (config.sta.ssid[0]) {
        // A fixed camera can afford a longer association scan to find a
        // stronger AP when the same SSID is advertised on several channels.
        if (!config.sta.bssid_set) {
            config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        }
        ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &config), "wifi", "configure station");
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), "wifi", "start station");
    // Keep TCP acknowledgements and control requests flowing between AP beacons.
    return esp_wifi_set_ps(WIFI_PS_NONE);
}

esp_err_t WiFiStationModule::startStation()
{
    constexpr char tag[] = "wifi";
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), tag, "recover NVS partition");
        nvs = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(nvs, tag, "initialize NVS");
    ESP_RETURN_ON_ERROR(esp_netif_init(), tag, "initialize network stack");
    const esp_err_t loop = esp_event_loop_create_default();
    owns_event_loop_ = loop == ESP_OK;
    if (!owns_event_loop_ && loop != ESP_ERR_INVALID_STATE) {
        return loop;
    }

    netif_ = esp_netif_create_default_wifi_sta();
    if (netif_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_config), tag, "initialize Wi-Fi");
    driver_initialized_ = true;
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, eventHandler, this, &wifi_handler_),
        tag, "register station handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, eventHandler, this, &ip_handler_),
        tag, "register IP handler");

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), tag, "set station mode");
    selectBootNetwork();
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), tag, "select RAM station storage");
    return startWithConfig();
}

bool WiFiStationModule::initialize()
{
    if (initialized_) {
        return true;
    }
    const esp_err_t ret = startStation();
    if (ret != ESP_OK) {
        log_.error("station startup failed: {}", esp_err_to_name(ret));
        deinitialize();
        return false;
    }
    startConsole();
    initialized_ = true;
    return true;
}

void WiFiStationModule::tryNetwork(std::string_view ssid, std::string_view password)
{
    std::lock_guard lock(mutex_);
    if (trial_deadline_us_ || state_ == State::Starting) {
        log_.warn("Wi-Fi setup in progress, try again shortly");
        return;
    }
    if (!makeConfig(ssid, password, trial_)) {
        log_.warn("SSID must be 1-32 bytes, password empty, 8-63 bytes or 64 hex digits");
        return;
    }
    trial_deadline_us_ = esp_timer_get_time() + kConnectTimeoutUs;
    deadline_us_ = 0;
    state_ = State::Reconfigure;
    log_.info("trying Wi-Fi, credentials will be saved after obtaining an IP");
}

void WiFiStationModule::restoreNetwork()
{
    trial_deadline_us_ = 0;
    trial_ = {};
    deadline_us_ = 0;
    state_ = State::Reconfigure;
    log_.info(preferred_.sta.ssid[0] ? "returning to previous Wi-Fi network"
                                     : "waiting for serial Wi-Fi setup");
}

void WiFiStationModule::finishConnection()
{
    if (trial_deadline_us_ || remember_preferred_) {
        const esp_err_t err = saveCredentials(activeConfig(), trial_deadline_us_ != 0);
        if (err == ESP_OK) {
            preferred_ = activeConfig();
            trial_deadline_us_ = 0;
            trial_ = {};
            remember_preferred_ = false;
            log_.info("Wi-Fi credentials saved");
        } else {
            log_.error("could not save Wi-Fi credentials ({})", esp_err_to_name(err));
            if (trial_deadline_us_) {
                restoreNetwork();
                return;
            }
        }
    }
    state_ = State::Online;
    log_.info("connected, ip={}", ip_);
}

void WiFiStationModule::scheduleRetry()
{
    // Called with mutex_ held. Keep retrying even when the AP is absent at boot.
    constexpr unsigned fast_retries = CONFIG_CAMERA_WEB_WIFI_MAXIMUM_RETRY;
    retry_count_ = std::min(retry_count_ + 1, fast_retries + 5);
    const unsigned exponent = retry_count_ > fast_retries ? retry_count_ - fast_retries : 0;
    const unsigned delay_s = std::min(1U << exponent, 30U);
    deadline_us_ = esp_timer_get_time() + delay_s * 1000000LL;
    state_ = State::WaitingToRetry;
    log_.warn("next Wi-Fi attempt in {} s", delay_s);
}

void WiFiStationModule::process()
{
    pollConsole();
    std::unique_lock lock(mutex_);
    const int64_t now = esp_timer_get_time();
    if (state_ == State::GotIp) {
        finishConnection();
        return;
    }
    if (trial_deadline_us_ && now >= trial_deadline_us_) {
        log_.warn("Wi-Fi setup timed out");
        restoreNetwork();
    }
    if (now < deadline_us_) {
        return;
    }
    if (state_ == State::Reconfigure) {
        // The next STA_START separates old disconnect/DHCP events from this attempt,
        // including when trying a different password for the same SSID.
        lock.unlock();
        esp_err_t err = esp_wifi_stop();
        if (err == ESP_OK || err == ESP_ERR_WIFI_NOT_STARTED) {
            err = startWithConfig();
        }
        if (err != ESP_OK) {
            lock.lock();
            log_.error("could not switch Wi-Fi network ({})", esp_err_to_name(err));
            if (trial_deadline_us_) {
                restoreNetwork();
            } else {
                state_ = State::Reconfigure;
                deadline_us_ = now + 1000000;
            }
        }
        return;
    }
    if (state_ == State::Connecting || state_ == State::AwaitingIp) {
        // A station may associate successfully and still never receive a DHCP lease.
        scheduleRetry();
        lock.unlock();
        esp_wifi_disconnect();
        return;
    }

    if (state_ != State::WaitingToRetry) {
        return;
    }
    state_ = State::Connecting;
    deadline_us_ = now + kConnectTimeoutUs;
    lock.unlock();
    if (esp_wifi_connect() != ESP_OK) {
        lock.lock();
        if (state_ == State::Connecting) {
            scheduleRetry();
        }
    }
}

bool WiFiStationModule::deinitialize()
{
    stopConsole();
    {
        std::lock_guard lock(mutex_);
        state_ = State::Stopped;
        trial_deadline_us_ = 0;
        trial_ = {};
        preferred_ = {};
        remember_preferred_ = false;
    }
    if (wifi_handler_) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler_);
        wifi_handler_ = nullptr;
    }
    if (ip_handler_) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_handler_);
        ip_handler_ = nullptr;
    }
    if (driver_initialized_) {
        esp_wifi_stop();
        if (esp_wifi_deinit() != ESP_OK) {
            return false;
        }
        driver_initialized_ = false;
    }
    if (netif_) {
        esp_netif_destroy_default_wifi(netif_);
        netif_ = nullptr;
    }
    if (owns_event_loop_) {
        esp_event_loop_delete_default();
        owns_event_loop_ = false;
    }
    initialized_ = false;
    return true;
}

void WiFiStationModule::eventHandler(void* arg, esp_event_base_t base, int32_t id, void* data)
{
    static_cast<WiFiStationModule*>(arg)->handleEvent(base, id, data);
}

void WiFiStationModule::handleEvent(esp_event_base_t base, int32_t id, void* data)
{
    std::lock_guard lock(mutex_);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START && state_ == State::Starting) {
        state_ = activeConfig().sta.ssid[0] ? State::WaitingToRetry : State::Idle;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED && state_ == State::Connecting) {
        const auto* event = static_cast<const wifi_event_sta_connected_t*>(data);
        const auto& ssid = activeConfig().sta.ssid;
        if (event->ssid_len == strnlen(reinterpret_cast<const char*>(ssid), sizeof(ssid)) &&
            std::memcmp(ssid, event->ssid, event->ssid_len) == 0) {
            state_ = State::AwaitingIp;
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (state_ == State::Connecting || state_ == State::AwaitingIp ||
            state_ == State::GotIp || state_ == State::Online) {
            const auto* event = static_cast<const wifi_event_sta_disconnected_t*>(data);
            log_.warn("station disconnected, reason={}", static_cast<unsigned>(event->reason));
            // A restarted AP may reject its old cached key. The supplicant
            // drops that key, so give the fresh handshake a fast retry.
            if (event->reason == WIFI_REASON_INVALID_PMKID && !retried_invalid_pmkid_) {
                retried_invalid_pmkid_ = true;
                retry_count_ = 0;
            }
            scheduleRetry();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP &&
               (state_ == State::AwaitingIp || state_ == State::Online)) {
        const auto* event = static_cast<const ip_event_got_ip_t*>(data);
        if (event->esp_netif != netif_ || event->ip_info.ip.addr == 0) {
            return;
        }
        std::snprintf(ip_, sizeof(ip_), IPSTR, IP2STR(&event->ip_info.ip));
        state_ = State::GotIp;
        retry_count_ = 0;
        retried_invalid_pmkid_ = false;
    }
}

} // namespace wifi
