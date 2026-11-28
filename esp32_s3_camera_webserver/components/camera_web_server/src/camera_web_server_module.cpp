#include "camera_web_server_module.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

namespace {

extern const char kIndexHtml[] asm("_binary_index_html_start");
constexpr char kSmoothPath[] = "/stream/smooth";
constexpr char kLowBandwidthPath[] = "/stream/low";
constexpr char kEconomyPath[] = "/stream/economy";
constexpr int64_t kFrameIntervalDuringSnapshotUs = 1000000 / 15;
constexpr size_t kPrefixCapacity = 1024;
constexpr size_t kMinUsefulPrefix = 40; // Covers the extra part header and longer media type.

camera_web::CameraWebServerModule* moduleFromRequest(httpd_req_t* req)
{
    return static_cast<camera_web::CameraWebServerModule*>(req->user_ctx);
}

camera::Profile previewProfile(const char* uri)
{
    const std::string_view url(uri);
    const auto path = url.substr(0, url.find('?'));
    if (path == kSmoothPath) {
        return camera::Profile::Smooth;
    }
    if (path == kLowBandwidthPath) {
        return camera::Profile::LowBandwidth;
    }
    if (path == kEconomyPath) {
        return camera::Profile::Economy;
    }
    return camera::Profile::Detail;
}

const char* profileJson(camera::Profile profile)
{
    switch (profile) {
    case camera::Profile::Smooth: return "\"smooth\"";
    case camera::Profile::LowBandwidth: return "\"low\"";
    case camera::Profile::Economy: return "\"economy\"";
    default: return "\"detail\"";
    }
}

esp_err_t unavailable(httpd_req_t* req)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Retry-After", "2");
    return httpd_resp_sendstr(req, "Preview is busy. Retry shortly.");
}

bool queryFlag(const char* query, const char* name)
{
    char value[2];
    return query && httpd_query_key_value(query, name, value, sizeof(value)) == ESP_OK &&
           std::strcmp(value, "1") == 0;
}

esp_err_t sendFrame(int fd, const camera_fb_t& frame, bool first, bool compact, size_t prefix, bool crc)
{
    char header[320];
    char prefix_header[32] = "";
    char crc_header[32] = "";
    if (prefix) {
        std::snprintf(prefix_header, sizeof(prefix_header), "X-Jpeg-Prefix: %zu\r\n", prefix);
    }
    if (crc) {
        std::snprintf(crc_header, sizeof(crc_header), "X-Jpeg-Crc32: %08lx\r\n",
                      static_cast<unsigned long>(esp_rom_crc32_le(0, frame.buf, frame.len)));
    }
    const char* response = "";
    if (first) {
        response = compact ?
            "HTTP/1.1 200 OK\r\nContent-Type: multipart/mixed; boundary=frame\r\n" :
            "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n";
    }
    const int64_t timestamp_us = frame.timestamp.tv_sec * 1000000LL + frame.timestamp.tv_usec;
    const int length = std::snprintf(
        header, sizeof(header),
        "%s%s\r\n--frame\r\nContent-Type: %s\r\nContent-Length: %zu\r\nX-Timestamp: %lld\r\n%s%s\r\n",
        response, first ? "Cache-Control: no-store\r\nConnection: close\r\n\r\n" : "",
        compact ? "application/octet-stream" : "image/jpeg", frame.len - prefix,
        static_cast<long long>(timestamp_us), prefix_header, crc_header);
    if (length < 0 || static_cast<size_t>(length) >= sizeof(header)) {
        return ESP_FAIL;
    }
    // The response ends on socket close. Submit a whole MIME part to TCP
    // together without copying the JPEG into a second framebuffer.
    iovec parts[] = {{header, static_cast<size_t>(length)}, {frame.buf + prefix, frame.len - prefix}};
    msghdr message{};
    message.msg_iov = parts;
    message.msg_iovlen = 2;
    while (message.msg_iovlen) {
        const auto written = sendmsg(fd, &message, 0);
        if (written <= 0) {
            return ESP_FAIL;
        }
        auto sent = static_cast<size_t>(written);
        while (message.msg_iovlen && sent >= message.msg_iov->iov_len) {
            sent -= message.msg_iov->iov_len;
            ++message.msg_iov;
            --message.msg_iovlen;
        }
        if (sent) {
            auto& part = *message.msg_iov;
            part.iov_base = static_cast<char*>(part.iov_base) + sent;
            part.iov_len -= sent;
        }
    }
    return ESP_OK;
}

} // namespace

namespace camera_web {

bool CameraWebServerModule::initialize()
{
    if (initialized_) {
        return true;
    }
    if (!camera_.initialize()) {
        return false;
    }
    if (!startServer()) {
        deinitialize();
        return false;
    }
    initialized_ = true;
    return true;
}

bool CameraWebServerModule::deinitialize()
{
    if (!stopServer() || !camera_.deinitialize()) {
        return false;
    }
    initialized_ = false;
    return true;
}

bool CameraWebServerModule::startServer()
{
    stopping_ = false;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.stack_size = CONFIG_CAMERA_WEB_HTTPD_STACK_SIZE;
    config.send_wait_timeout = 2;
    config.lru_purge_enable = true;

    esp_err_t ret = esp_event_handler_instance_register(
        WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, onDisconnect, this, &disconnect_handler_);
    if (ret == ESP_OK) {
        ret = httpd_start(&server_, &config);
    }
    if (ret != ESP_OK) {
        log_.error("HTTP server startup failed: {}", esp_err_to_name(ret));
        return false;
    }

    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = indexHandler, .user_ctx = this},
        {.uri = "/capture", .method = HTTP_GET, .handler = captureHandler, .user_ctx = this},
        {.uri = "/status", .method = HTTP_GET, .handler = statusHandler, .user_ctx = this},
        {.uri = "/stream", .method = HTTP_GET, .handler = streamHandler, .user_ctx = this},
        {.uri = kSmoothPath, .method = HTTP_GET, .handler = streamHandler, .user_ctx = this},
        {.uri = kLowBandwidthPath, .method = HTTP_GET, .handler = streamHandler, .user_ctx = this},
        {.uri = kEconomyPath, .method = HTTP_GET, .handler = streamHandler, .user_ctx = this},
    };
    for (const auto& route : routes) {
        ret = httpd_register_uri_handler(server_, &route);
        if (ret != ESP_OK) {
            log_.error("register {} failed: {}", route.uri, esp_err_to_name(ret));
            return false;
        }
    }
    log_.info("HTTP server started on port {}", config.server_port);
    return true;
}

void CameraWebServerModule::onDisconnect(void* arg, esp_event_base_t, int32_t, void*)
{
    auto& self = *static_cast<CameraWebServerModule*>(arg);
    std::lock_guard lock(self.mutex_);
    if (self.stream_fd_ >= 0) {
        shutdown(self.stream_fd_, SHUT_RDWR);
    }
}

bool CameraWebServerModule::stopServer()
{
    if (disconnect_handler_) {
        esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                              disconnect_handler_);
        disconnect_handler_ = nullptr;
    }
    {
        std::unique_lock lock(mutex_);
        stopping_ = true;
        if (stream_fd_ >= 0) {
            shutdown(stream_fd_, SHUT_RDWR);
            stream_finished_.wait(lock, [this] { return stream_fd_ < 0; });
        }
    }
    if (server_) {
        if (httpd_stop(server_) != ESP_OK) {
            return false;
        }
        server_ = nullptr;
    }
    return true;
}

esp_err_t CameraWebServerModule::indexHandler(httpd_req_t* req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_sendstr(req, kIndexHtml);
}

camera_fb_t* CameraWebServerModule::captureFrame(camera::Profile profile)
{
    auto* frame = camera_.capture(profile);
    if (!frame) {
        std::lock_guard lock(mutex_);
        ++capture_failures_;
    }
    return frame;
}

esp_err_t CameraWebServerModule::captureHandler(httpd_req_t* req)
{
    auto& self = *moduleFromRequest(req);
    auto* frame = self.captureFrame(camera::Profile::Detail);
    if (!frame) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
    bool streaming;
    {
        std::lock_guard lock(self.mutex_);
        streaming = self.stream_fd_ >= 0;
    }
    const size_t length = frame->len;
    auto* data = frame->buf;
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> snapshot(nullptr, heap_caps_free);
    if (streaming) {
        snapshot.reset(static_cast<uint8_t*>(heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        if (snapshot) {
            std::memcpy(snapshot.get(), data, length);
            data = snapshot.get();
            // A slow snapshot download can otherwise hold a sensor buffer for seconds.
            self.camera_.release(frame);
            frame = nullptr;
        }
    }
    self.snapshot_sending_.store(true, std::memory_order_relaxed);
    const esp_err_t ret = httpd_resp_send(req, reinterpret_cast<const char*>(data), length);
    self.snapshot_sending_.store(false, std::memory_order_relaxed);
    self.camera_.release(frame);
    return ret;
}

esp_err_t CameraWebServerModule::streamHandler(httpd_req_t* req)
{
    auto& self = *moduleFromRequest(req);
    std::unique_lock lock(self.mutex_);
    if (self.stream_fd_ >= 0 || self.stopping_) {
        lock.unlock();
        return unavailable(req);
    }

    httpd_req_t* async = nullptr;
    if (httpd_req_async_handler_begin(req, &async) != ESP_OK) {
        lock.unlock();
        return unavailable(req);
    }
    self.stream_fd_ = httpd_req_to_sockfd(req);
    self.stream_profile_ = previewProfile(req->uri);
    if (xTaskCreate(streamTask, "mjpeg", CONFIG_CAMERA_WEB_HTTPD_STACK_SIZE, async,
                    tskIDLE_PRIORITY + 4, nullptr) != pdPASS) {
        httpd_req_async_handler_complete(async);
        self.stream_fd_ = -1;
        lock.unlock();
        return unavailable(req);
    }
    return ESP_OK;
}

void CameraWebServerModule::streamTask(void* arg)
{
    auto* req = static_cast<httpd_req_t*>(arg);
    moduleFromRequest(req)->sendStream(req);
    vTaskDelete(nullptr);
}

void CameraWebServerModule::sendStream(httpd_req_t* req)
{
    const int fd = httpd_req_to_sockfd(req);
    camera::Profile profile;
    {
        std::lock_guard lock(mutex_);
        profile = stream_profile_;
    }
    // sendmsg submits the header and JPEG together. Flush each frame's short
    // final segment even when the preceding data is awaiting acknowledgement.
    const int no_delay = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay));
    // A large JPEG may briefly fill the TCP window on a congested WLAN.
    const timeval send_timeout{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));
    esp_err_t ret = ESP_OK;
    bool sent_first_frame = false;
    const char* query = std::strchr(req->uri, '?');
    if (query) {
        ++query;
    }
    const bool compact = queryFlag(query, "compact");
    const bool crc = compact && queryFlag(query, "crc");
    // Only the requesting viewer owns this history. Whole frames remain valid
    // compact parts if memory is tight or there is little common prefix.
    std::unique_ptr<uint8_t[]> previous(compact ? new (std::nothrow) uint8_t[kPrefixCapacity] : nullptr);
    size_t previous_size = 0;
    while (ret == ESP_OK) {
        const auto start = esp_timer_get_time();
        auto* frame = captureFrame(profile);
        const auto acquired = esp_timer_get_time();
        if (!frame) {
            if (!sent_first_frame) {
                httpd_resp_send_500(req);
            }
            break;
        }

        const auto bytes = frame->len;
        size_t prefix = 0;
        if (previous && bytes) {
            const size_t limit = std::min(previous_size, bytes - 1);
            while (prefix < limit && previous[prefix] == frame->buf[prefix]) {
                ++prefix;
            }
            previous_size = std::min(bytes, kPrefixCapacity);
            std::memcpy(previous.get() + prefix, frame->buf + prefix, previous_size - prefix);
            if (prefix < kMinUsefulPrefix) {
                prefix = 0;
            }
        }
        ret = sendFrame(fd, *frame, !sent_first_frame, compact, prefix, crc);
        const auto sent = esp_timer_get_time();
        camera_.release(frame);
        if (ret == ESP_OK) {
            sent_first_frame = true;
            recordFrame(bytes, start, acquired, sent);
            if (profile != camera::Profile::Detail && snapshot_sending_.load(std::memory_order_relaxed)) {
                // Leave airtime for the full-resolution JPEG while keeping the preview moving.
                const int64_t remaining = kFrameIntervalDuringSnapshotUs - (sent - start);
                if (remaining > 0) {
                    vTaskDelay(pdMS_TO_TICKS((remaining + 999) / 1000));
                }
            }
        }
    }

    // The async request owns this socket until complete(). Wake HTTPD with an
    // EOF and let it close its own descriptor before it can be reused.
    std::lock_guard lock(mutex_);
    shutdown(fd, SHUT_RDWR);
    httpd_req_async_handler_complete(req);
    stream_fd_ = -1;
    stream_finished_.notify_all();
}

void CameraWebServerModule::recordFrame(size_t bytes, int64_t start, int64_t acquired, int64_t sent)
{
    const int64_t second = sent / 1000000;
    std::lock_guard lock(mutex_);
    auto& bucket = buckets_[second % buckets_.size()];
    if (bucket.second != second) {
        bucket = {second, {}};
    }
    ++bucket.totals.frames;
    bucket.totals.bytes += bytes;
    bucket.totals.capture_us += acquired - start;
    bucket.totals.send_us += sent - acquired;
    ++frames_sent_;
}

esp_err_t CameraWebServerModule::statusHandler(httpd_req_t* req)
{
    auto& self = *moduleFromRequest(req);
    FrameTotals totals{};
    bool active;
    camera::Profile profile;
    unsigned frames_sent;
    unsigned failures;
    {
        std::lock_guard lock(self.mutex_);
        const int64_t second = esp_timer_get_time() / 1000000;
        for (const auto& bucket : self.buckets_) {
            if (bucket.second >= 0 && bucket.second < second && bucket.second >= second - 5) {
                totals.frames += bucket.totals.frames;
                totals.bytes += bucket.totals.bytes;
                totals.capture_us += bucket.totals.capture_us;
                totals.send_us += bucket.totals.send_us;
            }
        }
        active = self.stream_fd_ >= 0;
        profile = self.stream_profile_;
        frames_sent = self.frames_sent_;
        failures = self.capture_failures_;
    }

    const auto detail = self.camera_.settings(camera::Profile::Detail);
    const auto smooth = self.camera_.settings(camera::Profile::Smooth);
    const auto low = self.camera_.settings(camera::Profile::LowBandwidth);
    const auto economy = self.camera_.settings(camera::Profile::Economy);
    const auto& size = resolution[detail.size];
    const auto& preview = resolution[smooth.size];
    const auto& thumbnail = resolution[low.size];
    int rssi = 0;
    char signal[16] = "null";
    if (esp_wifi_sta_get_rssi(&rssi) == ESP_OK) {
        std::snprintf(signal, sizeof(signal), "%d", rssi);
    }
    const double samples = totals.frames ? totals.frames : 1;
    char body[704];
    const int len = std::snprintf(
        body, sizeof(body),
        "{\"camera_initialized\":%s,\"stream\":\"/stream\",\"capture\":\"/capture\","
        "\"width\":%u,\"height\":%u,\"jpeg_quality\":%d,\"stream_active\":%s,"
        "\"smooth\":{\"width\":%u,\"height\":%u,\"jpeg_quality\":%d},"
        "\"economy\":{\"width\":%u,\"height\":%u,\"jpeg_quality\":%d},"
        "\"low\":{\"width\":%u,\"height\":%u,\"jpeg_quality\":%d},\"stream_profile\":%s,"
        "\"frames_sent\":%u,\"fps_5s\":%.1f,\"avg_jpeg_bytes\":%u,"
        "\"avg_capture_ms\":%.2f,\"avg_send_ms\":%.2f,\"capture_failures\":%u,"
        "\"wifi_rssi_dbm\":%s,\"free_internal_heap_bytes\":%zu,\"uptime_us\":%lld}",
        self.camera_.is_initialized() ? "true" : "false",
        static_cast<unsigned>(size.width), static_cast<unsigned>(size.height),
        detail.quality, active ? "true" : "false",
        static_cast<unsigned>(preview.width), static_cast<unsigned>(preview.height), smooth.quality,
        static_cast<unsigned>(size.width), static_cast<unsigned>(size.height), economy.quality,
        static_cast<unsigned>(thumbnail.width), static_cast<unsigned>(thumbnail.height), low.quality,
        active ? profileJson(profile) : "null", frames_sent,
        totals.frames / 5.0, static_cast<unsigned>(totals.bytes / samples),
        totals.capture_us / (samples * 1000), totals.send_us / (samples * 1000), failures, signal,
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        static_cast<long long>(esp_timer_get_time()));
    if (len < 0 || static_cast<size_t>(len) >= sizeof(body)) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, body, len);
}

} // namespace camera_web
