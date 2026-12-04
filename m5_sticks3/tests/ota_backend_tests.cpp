#include <array>
#include <cassert>
#include <cstring>
#include <string_view>
#include "c3/ota.hpp"
#include "c3/ota_release_source.hpp"
#include "ota_platform.hpp"
#include "writer.hpp"

namespace c3::ota::detail
{
// Execute on the calling thread. Public APIs still split payloads into writer commands,
// dispatch execute(), publish status, enforce exclusive ownership and persist job records.
bool submit(Command& command)
{
    assert(command.length <= writer_block);
    return execute(command);
}
}

namespace ota = c3::ota;
namespace
{
constexpr char sha[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr char wrong_sha[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
std::array<uint8_t, fake::image_size> image{};

void expect(std::string_view state, std::string_view error = "")
{
    const auto status = ota::status();
    assert(status.state == state && status.error == error);
}

uint32_t begin(const char* digest = sha)
{
    uint32_t job{};
    assert(ota::begin(ota::Source::local, image.size(), digest, "1.0.1", job) && job);
    return job;
}

void contention()
{
    ota::detail::ReleaseSource source{[] { return false; },
        [](uint32_t, const ota::detail::Release*) { return true; }};
    assert(ota::detail::initialize_with_source(source));
    const auto ble_job = begin();
    assert(!ota::suspend_if_idle());
    uint32_t other{};
    assert(!ota::begin(ota::Source::local, image.size(), sha, "1.0.1", other)); // HTTP upload
    assert(!ota::check_https(other) && !ota::start_https(other));
    assert(!ota::cancel(ble_job + 1) && ota::status().job == ble_job);
    assert(ota::cancel(ble_job) && fake::aborts == 1);

    uint32_t check{}, install{};
    assert(ota::check_https(check));
    assert(!ota::begin(ota::Source::local, image.size(), sha, "1.0.1", other));
    ota::detail::Release release{};
    std::strcpy(release.version, "1.0.1");
    std::strcpy(release.sha256, sha);
    release.size = image.size();
    assert(ota::detail::validate_release(release));
    ota::detail::checked(check, release);
    assert(ota::start_https(install) && install != ble_job);
    assert(!ota::cancel(ble_job) && !ota::detail::begin_download(check, release));
    assert(ota::detail::begin_download(install, release));
    assert(!ota::begin(ota::Source::local, image.size(), sha, "1.0.1", other));
    assert(!ota::write(ble_job, 0, image.data(), 16));
    assert(ota::write(install, 0, image.data(), 16) && ota::cancel(install));

    const auto http_job = begin();
    assert(!ota::begin(ota::Source::local, image.size(), sha, "1.0.1", other)); // BLE upload
    fake::now += 120000001;
    assert(!ota::detail::writer_tick());
    expect("failed", "upload_timeout");
    assert(!ota::cancel(http_job));
    assert(ota::suspend_if_idle());
    assert(!ota::begin(ota::Source::local, image.size(), sha, "1.0.1", other));
}

void transfer(std::string_view mode)
{
    const auto job = begin(mode == "digest" ? wrong_sha : sha);
    assert(job == 101);
    assert(!ota::write(job, 1, image.data(), 16)); // rejected before Flash
    assert(ota::write(job, 0, image.data(), 16));
    assert(!ota::finish(job) && fake::activations == 0);
    if (mode == "interrupted") return;
    assert(ota::write(job, 16, image.data() + 16, image.size() - 16));
    if (mode == "signature") fake::signature_valid = false;
    if (mode == "product") std::strcpy(fake::images[1].project_name, "another_product");
    const bool ok = ota::finish(job);
    if (mode == "commit")
    {
        assert(ok && fake::ends == 1 && fake::activations == 1 && fake::selected == 1);
        expect("reboot_pending");
        assert(!ota::cancel(job));
        return;
    }
    assert(!ok && fake::selected == 0 && fake::activations == 0);
    if (mode == "digest")
    {
        expect("failed", "sha256_mismatch");
        assert(fake::ends == 0 && fake::aborts == 1);
    }
    else
    {
        expect("failed", mode == "signature" ? "image_verification" : "image_metadata");
        assert(fake::ends == 1 && fake::aborts == 0);
    }
}
}

int main(int argc, char** argv)
{
    assert(argc == 3);
    const std::string_view mode = argv[1];
    fake::record_path = argv[2];
    if (mode == "contention") { contention(); return 0; }
    fake::trial = mode == "confirm" || mode == "reject";
    fake::running = fake::trial || mode == "confirmed" ? 1 : 0;
    if (mode == "rollback") fake::invalid = 1;
    assert(ota::initialize());
    if (mode == "confirm" || mode == "reject")
    {
        expect("validating");
        assert(ota::status().job == 101 && ota::pending_boot());
        uint32_t other{};
        assert(!ota::begin(ota::Source::local, image.size(), sha, "1.0.2", other));
        if (mode == "reject") assert(ota::confirm_boot(false) && fake::rollback);
        else
        {
            assert(ota::confirm_boot(true) && fake::marked_valid);
            expect("confirmed");
        }
    }
    else if (mode == "confirmed")
    {
        expect("confirmed");
        const auto s = ota::status();
        assert(s.job == 101 && s.received == image.size() && std::string_view(s.running) == "1.0.1");
    }
    else if (mode == "rollback" || mode == "recover_interrupted" || mode == "activation_interrupted")
    {
        if (mode == "rollback") expect("rolled_back", "boot_validation");
        else expect("failed", mode == "recover_interrupted" ? "interrupted" : "activation_interrupted");
        const auto s = ota::status();
        assert(s.job == 101 && !s.busy && std::string_view(s.slot) == "ota_0");
    }
    else transfer(mode);
}
