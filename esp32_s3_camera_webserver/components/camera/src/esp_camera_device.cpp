#include "esp_camera_device.hpp"

#include "bsp_board.hpp"
#include "esp_timer.h"
#include "jpeg_decoder.h"
#include "sdkconfig.h"

#include <algorithm>

namespace {

constexpr camera::JpegSettings kSmoothPreview{FRAMESIZE_QVGA, 50};
constexpr camera::JpegSettings kLowBandwidthPreview{FRAMESIZE_QQVGA, 40};
constexpr int kEconomyJpegQuality = 45;

framesize_t configured_frame_size()
{
#if CONFIG_CAMERA_WEB_FRAMESIZE_QVGA
    return FRAMESIZE_QVGA;
#elif CONFIG_CAMERA_WEB_FRAMESIZE_SVGA
    return FRAMESIZE_SVGA;
#elif CONFIG_CAMERA_WEB_FRAMESIZE_XGA
    return FRAMESIZE_XGA;
#elif CONFIG_CAMERA_WEB_FRAMESIZE_SXGA
    return FRAMESIZE_SXGA;
#elif CONFIG_CAMERA_WEB_FRAMESIZE_UXGA
    return FRAMESIZE_UXGA;
#elif CONFIG_CAMERA_WEB_FRAMESIZE_QXGA
    return FRAMESIZE_QXGA;
#elif CONFIG_CAMERA_WEB_FRAMESIZE_QSXGA
    return FRAMESIZE_QSXGA;
#else
    return FRAMESIZE_VGA;
#endif
}

} // namespace

namespace camera {

bool EspCameraDevice::initialize()
{
    if (initialized_) {
        return true;
    }

    const auto& pins = bsp::kCameraPins;

    camera_config_t config{};
    config.ledc_channel = LEDC_CHANNEL_0;
    config.ledc_timer = LEDC_TIMER_0;
    config.pin_d0 = pins.y2;
    config.pin_d1 = pins.y3;
    config.pin_d2 = pins.y4;
    config.pin_d3 = pins.y5;
    config.pin_d4 = pins.y6;
    config.pin_d5 = pins.y7;
    config.pin_d6 = pins.y8;
    config.pin_d7 = pins.y9;
    config.pin_xclk = pins.xclk;
    config.pin_pclk = pins.pclk;
    config.pin_vsync = pins.vsync;
    config.pin_href = pins.href;
    config.pin_sccb_sda = pins.siod;
    config.pin_sccb_scl = pins.sioc;
    config.pin_pwdn = pins.pwdn;
    config.pin_reset = pins.reset;
    config.xclk_freq_hz = 20000000;
    config.frame_size = configured_frame_size();
    config.pixel_format = PIXFORMAT_JPEG;
    config.grab_mode = CAMERA_GRAB_LATEST;
    config.fb_location = CAMERA_FB_IN_PSRAM;
    config.jpeg_quality = CONFIG_CAMERA_WEB_JPEG_QUALITY;
    config.fb_count = CONFIG_CAMERA_WEB_FB_COUNT;

    const esp_err_t ret = esp_camera_init(&config);
    if (ret != ESP_OK) {
        log_.error("esp_camera_init failed: 0x{:x}", static_cast<int>(ret));
        return false;
    }

    sensor_t* cam_sensor = esp_camera_sensor_get();
    detail_ = {cam_sensor ? cam_sensor->status.framesize : config.frame_size, config.jpeg_quality};
    settings_changed_us_ = 0;
    if (cam_sensor != nullptr) {
        int vflip = 0;
        int hmirror = 0;
#if CONFIG_CAMERA_WEB_VFLIP
        vflip = 1;
#endif
#if CONFIG_CAMERA_WEB_HMIRROR
        hmirror = 1;
#endif
        cam_sensor->set_vflip(cam_sensor, vflip);
        cam_sensor->set_hmirror(cam_sensor, hmirror);
    }

    initialized_ = true;
    log_.info("initialized, frame_size={}, jpeg_quality={}, fb_count={}",
              static_cast<int>(config.frame_size),
              config.jpeg_quality,
              config.fb_count);
    return true;
}

bool EspCameraDevice::deinitialize()
{
    if (!initialized_) {
        return true;
    }

    const esp_err_t ret = esp_camera_deinit();
    if (ret != ESP_OK) {
        log_.error("esp_camera_deinit failed: 0x{:x}", static_cast<int>(ret));
        return false;
    }

    initialized_ = false;
    return true;
}

JpegSettings EspCameraDevice::settings(Profile profile) const
{
    if (profile == Profile::Detail) {
        return detail_;
    }
    if (profile == Profile::Economy) {
        return {detail_.size, std::max(detail_.quality, kEconomyJpegQuality)};
    }
    const auto preview = profile == Profile::Smooth ? kSmoothPreview : kLowBandwidthPreview;
    return {std::min(detail_.size, preview.size), std::max(detail_.quality, preview.quality)};
}

camera_fb_t* EspCameraDevice::capture(Profile profile)
{
    // Keep sensor writes and acquisition together. The caller can transmit its
    // acquired JPEG while another request uses the other framebuffer.
    std::lock_guard lock(capture_mutex_);
    auto* cam_sensor = sensor();
    if (!cam_sensor) {
        return nullptr;
    }

    const auto desired = settings(profile);
    if (cam_sensor->status.framesize != desired.size || cam_sensor->status.quality != desired.quality) {
        const bool size_ok = cam_sensor->status.framesize == desired.size ||
                             cam_sensor->set_framesize(cam_sensor, desired.size) == 0;
        const bool quality_ok = cam_sensor->status.quality == desired.quality ||
                                cam_sensor->set_quality(cam_sensor, desired.quality) == 0;
        settings_changed_us_ = esp_timer_get_time();
        discard_first_fresh_ = true;
        if (!size_ok || !quality_ok) {
            return nullptr;
        }
    }

    // Queued JPEGs retain their original pixels. The driver assigns width and
    // height at dequeue time, so check the JPEG itself across a mode change.
    for (int i = 0; i < CONFIG_CAMERA_WEB_FB_COUNT + 5; ++i) {
        auto* frame = esp_camera_fb_get();
        if (!frame || !settings_changed_us_) {
            return frame;
        }
        const int64_t started = frame->timestamp.tv_sec * 1000000LL + frame->timestamp.tv_usec;
        if (started >= settings_changed_us_) {
            if (discard_first_fresh_) {
                discard_first_fresh_ = false; // Allow one VSYNC for sensor settings to latch.
            } else {
                esp_jpeg_image_cfg_t jpeg{};
                jpeg.indata = frame->buf;
                jpeg.indata_size = frame->len;
                esp_jpeg_image_output_t image{};
                const auto& expected = resolution[desired.size];
                if (esp_jpeg_get_image_info(&jpeg, &image) == ESP_OK &&
                    image.width == expected.width && image.height == expected.height) {
                    settings_changed_us_ = 0;
                    return frame;
                }
            }
        }
        esp_camera_fb_return(frame);
    }
    return nullptr;
}

void EspCameraDevice::release(camera_fb_t* frame)
{
    if (frame != nullptr) {
        esp_camera_fb_return(frame);
    }
}

} // namespace camera
