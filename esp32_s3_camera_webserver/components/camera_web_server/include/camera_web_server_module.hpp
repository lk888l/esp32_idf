#pragma once

#include "app_module.hpp"
#include "esp_camera_device.hpp"
#include "logger.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string_view>

#include "esp_event.h"
#include "esp_http_server.h"

namespace camera_web {

class CameraWebServerModule final : public AppModule {
public:
    bool initialize() override;
    bool deinitialize() override;
    bool is_initialized() const override { return initialized_; }
    std::string_view name() const override { return "camera_web_server"; }

private:
    static esp_err_t indexHandler(httpd_req_t* req);
    static esp_err_t captureHandler(httpd_req_t* req);
    static esp_err_t streamHandler(httpd_req_t* req);
    static esp_err_t statusHandler(httpd_req_t* req);
    static void streamTask(void* arg);
    static void onDisconnect(void* arg, esp_event_base_t base, int32_t id, void* data);

    bool startServer();
    bool stopServer();
    void sendStream(httpd_req_t* req);
    camera_fb_t* captureFrame(camera::Profile profile);
    void recordFrame(size_t bytes, int64_t start, int64_t acquired, int64_t sent);

    struct FrameTotals {
        uint32_t frames = 0;
        uint64_t bytes = 0;
        int64_t capture_us = 0;
        int64_t send_us = 0;
    };
    struct Bucket {
        int64_t second = -1;
        FrameTotals totals;
    };

    ium::Logger log_{"camera_web"};
    camera::EspCameraDevice camera_;
    httpd_handle_t server_ = nullptr;
    esp_event_handler_instance_t disconnect_handler_ = nullptr;
    std::mutex mutex_;
    std::condition_variable stream_finished_;
    int stream_fd_ = -1;
    camera::Profile stream_profile_ = camera::Profile::Detail;
    std::atomic_bool snapshot_sending_{false};
    bool stopping_ = false;
    // One slot for this second and one for each of the last five complete seconds.
    std::array<Bucket, 6> buckets_{};
    uint32_t frames_sent_ = 0;
    uint32_t capture_failures_ = 0;
    bool initialized_ = false;
};

} // namespace camera_web
