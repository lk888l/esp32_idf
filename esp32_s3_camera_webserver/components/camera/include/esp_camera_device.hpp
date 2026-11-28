#pragma once

#include "esp_camera.h"
#include "logger.hpp"

#include <cstdint>
#include <mutex>

namespace camera {

enum class Profile { Detail, Smooth, LowBandwidth, Economy };

struct JpegSettings {
    framesize_t size;
    int quality;
};

class EspCameraDevice {
public:
    bool initialize();
    bool deinitialize();

    camera_fb_t* capture(Profile profile = Profile::Detail);
    void release(camera_fb_t* frame);

    bool is_initialized() const { return initialized_; }
    sensor_t* sensor() const { return initialized_ ? esp_camera_sensor_get() : nullptr; }
    JpegSettings settings(Profile profile) const;

private:
    ium::Logger log_{"camera"};
    std::mutex capture_mutex_;
    JpegSettings detail_{};
    int64_t settings_changed_us_ = 0;
    bool discard_first_fresh_ = false;
    bool initialized_ = false;
};

} // namespace camera
