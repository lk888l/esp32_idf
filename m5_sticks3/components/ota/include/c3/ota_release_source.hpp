#pragma once
#include "c3/ota.hpp"

namespace c3::ota::detail
{
struct Release
{
    uint32_t size{};
    char version[32]{}, sha256[65]{}, url[320]{};
};
// Optional release discovery/downloading provider. Callbacks run while the OTA
// state lock is held. Launch must enqueue work and return without calling OTA
// APIs synchronously. A provider is installed before the first transfer.
struct ReleaseSource
{
    bool (*active)();
    bool (*launch)(uint32_t job, const Release* release);
};
bool initialize_with_source(ReleaseSource source);
bool validate_release(const Release& release);
bool begin_download(uint32_t job, const Release& release);
void checked(uint32_t job, const Release& release);
void failed(uint32_t job, const char* reason);
}  // namespace c3::ota::detail
