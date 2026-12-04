#include "c3/ble_ota.hpp"

namespace c3::ble_ota
{
esp_err_t register_service()
{
    const Backend backend{
        .status = [](void*) { return ota::status(); },
        .begin = [](void*, uint32_t size, const char* sha256, const char* version, uint32_t& job)
        { return ota::begin(ota::Source::local, size, sha256, version, job); },
        .write = [](void*, uint32_t job, uint32_t offset, const uint8_t* data, size_t length)
        { return ota::write(job, offset, data, length); },
        .finish = [](void*, uint32_t job) { return ota::finish(job); },
        .cancel = [](void*, uint32_t job) { return ota::cancel(job); },
    };
    return register_service(backend);
}
}  // namespace c3::ble_ota
