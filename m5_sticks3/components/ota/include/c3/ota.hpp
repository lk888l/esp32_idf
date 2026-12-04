#pragma once
#include <cstddef>
#include <cstdint>

namespace c3::ota
{
enum class Source { local, https };
struct Status
{
    uint32_t job{}, received{}, size{}, available_size{};
    char state[24] = "idle", error[40]{}, version[32]{}, running[32]{}, slot[8]{}, available_version[32]{};
    bool busy{}, https_configured{};
};

// Initialize NVS first. The running application's embedded project name identifies
// compatible images. Versions use numeric major.minor.patch; only upgrades are accepted.
bool initialize();
void deinitialize();
// Atomically stop accepting updates during deep-sleep teardown.
// An active transfer or pending activation takes precedence over sleep.
bool suspend_if_idle();
bool pending_boot();
bool confirm_boot(bool healthy);
Status status();

// A successful local begin reserves the one device-wide writer and returns its job ID.
// Supply the size and 64 hexadecimal SHA-256 digits of the complete signed application.
// Writer calls block and belong on a worker task. The offset follows acknowledged bytes.
bool begin(Source source, uint32_t size, const char* sha256, const char* version, uint32_t& job);
bool write(uint32_t job, uint32_t offset, const uint8_t* bytes, size_t length);
// On success the boot slot is committed and the device restarts after the response can be sent.
bool finish(uint32_t job);
bool cancel(uint32_t job);
bool check_https(uint32_t& job);
bool start_https(uint32_t& job);
}  // namespace c3::ota
