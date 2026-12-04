#include <cassert>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "receiver.hpp"

using namespace c3::ble_ota;
using Frame = std::vector<uint8_t>;
using Vectors = std::map<std::string, Frame>;
constexpr uint32_t job = 0x12345678;

Vectors read_vectors(const char* file)
{
    std::ifstream stream(file);
    assert(stream);
    Vectors result;
    for (std::string line; std::getline(stream, line);)
    {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream row(line);
        std::string name, hex;
        assert(row >> name >> hex);
        assert(hex.size() % 2 == 0);
        for (size_t i = 0; i < hex.size(); i += 2)
            result[name].push_back(uint8_t(std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    return result;
}

void framing(const Vectors& v)
{
    ControlDecoder decoder;
    Command cmd;
    assert(decoder.append(v.at("begin23_0"), cmd) == Input::accepted);
    assert(decoder.append(v.at("begin23_1"), cmd) == Input::accepted);
    assert(decoder.append(v.at("begin23_2"), cmd) == Input::ready);
    const auto check = [&]
    {
        assert(cmd.op == Op::begin && cmd.req == 7 && cmd.size == 4096);
        assert(std::string(cmd.version) == "1.4.1");
        assert(std::string(cmd.digest) ==
               "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    };
    check();
    assert(decoder.append(v.at("begin64_0"), cmd) == Input::ready);
    check();
    assert(decoder.append(v.at("flush"), cmd) == Input::ready && cmd.op == Op::flush &&
           cmd.offset == 1024);
    assert(cmd.job == job && cmd.req == 8);
    assert(decoder.append(v.at("finish"), cmd) == Input::ready && cmd.op == Op::finish &&
           cmd.job == job);
    assert(decoder.append(v.at("cancel"), cmd) == Input::ready && cmd.op == Op::cancel &&
           cmd.job == job);
    assert(decoder.append(v.at("begin23_1"), cmd) == Input::invalid);
    assert(decoder.append(v.at("begin23_0"), cmd) == Input::accepted);
    assert(decoder.append(v.at("begin23_2"), cmd) == Input::invalid);
    for (const auto i : {0, 1, 2, 3, 4})
    {
        auto bad = v.at("begin64_0");
        bad[i] = i == 2 ? 0 : 0xff;
        assert(decoder.append(bad, cmd) == Input::invalid);
    }
    auto bad = v.at("begin64_0");
    bad.resize(80);
    assert(decoder.append(bad, cmd) == Input::invalid);
    bad = v.at("begin64_0");
    bad.back() = 0;
    assert(decoder.append(bad, cmd) == Input::invalid);
}

void put32(Frame& frame, size_t i, uint32_t value)
{
    for (unsigned byte = 0; byte < 4; ++byte) frame[i + byte] = uint8_t(value >> (8 * byte));
}

Work take(Receiver& rx, const Frame& f)
{
    assert(rx.control(f) == Input::ready);
    Work w;
    assert(rx.next(w) && !w.cleanup);
    return w;
}

void transfer(const Vectors& v)
{
    Receiver rx;
    auto begin = v.at("begin64_0");
    put32(begin, 5, 1027);
    auto w = take(rx, begin);
    assert(rx.data(v.at("data")) == Input::busy);
    assert(!rx.validate(w));
    rx.complete(w, job, nullptr);
    assert(rx.last_req == 7 && std::string(rx.result) == "ok");
    assert(rx.control(begin) == Input::invalid);
    assert(rx.data(v.at("data")) == Input::invalid);  // offset 1024 before zero

    auto finish = v.at("finish");
    w = take(rx, finish);
    assert(std::string(rx.validate(w)) == "incomplete");
    rx.complete(w, 0, "incomplete");
    Frame packet(8 + 51, 0x5a);
    put32(packet, 0, job);
    for (uint32_t start = 0; start < block_size; start += 51)
    {
        put32(packet, 4, start);
        packet.resize(8 + std::min<size_t>(51, block_size - start));
        assert(rx.data(packet) == Input::accepted);
        assert(rx.data(packet) == Input::invalid);  // duplicate
    }
    assert(rx.data(v.at("data")) == Input::invalid);  // full window
    auto flush = v.at("flush");
    w = take(rx, flush);
    assert(std::string(rx.validate(w)) == "invalid_offset");
    rx.complete(w, 0, "invalid_offset");
    ++flush[2];
    put32(flush, 9, 0);
    w = take(rx, flush);
    assert(!rx.validate(w) && w.block.size() == block_size);
    assert(w.block.front() == 0x5a && w.block.back() == 0x5a);
    assert(rx.last_req != w.command.req);  // queueing is not flash acknowledgement
    rx.complete(w, 0, nullptr);
    assert(rx.data(v.at("data")) == Input::accepted);
    assert(rx.data(v.at("data")) == Input::invalid);
    w = take(rx, v.at("flush"));
    assert(!rx.validate(w) && w.block.size() == 3 && w.block[2] == 0xcc);
    rx.complete(w, 0, nullptr);
    w = take(rx, finish);
    assert(!rx.validate(w));
    rx.complete(w, 0, nullptr);
    rx.disconnect();
    assert(!rx.next(w) && rx.last_req == 0);
}

void ownership(const Vectors& v)
{
    Receiver rx;
    Work w;
    // A lost connection with a queued BEGIN must never start an upload.
    assert(rx.control(v.at("begin64_0")) == Input::ready);
    rx.disconnect();
    assert(!rx.next(w));
    // If BEGIN was executing, its job must be canceled even after a new peer arrives.
    w = take(rx, v.at("begin64_0"));
    rx.disconnect();
    rx.complete(w, job, nullptr);
    assert(rx.last_req == 0 && !rx.result[0]);
    assert(rx.control(v.at("cancel")) == Input::busy);
    assert(rx.next(w) && w.cleanup && w.command.job == job);
    rx.complete(w, 0, nullptr);
    w = take(rx, v.at("finish"));
    assert(std::string(rx.validate(w)) == "invalid_job");
    rx.complete(w, 0, "invalid_job");
    w = take(rx, v.at("begin64_0"));
    rx.complete(w, job, nullptr);
    rx.observe(0, 0, false);  // stale idle snapshot from before begin
    assert(rx.owned_job() == job);
    rx.observe(job, job, false);  // writer timed out
    assert(rx.owned_job() == 0);
    w = take(rx, v.at("cancel"));
    assert(std::string(rx.validate(w)) == "invalid_job");
    rx.complete(w, 0, "invalid_job");

    // Losing the link while flushing keeps the writer's bytes alive and drops the old ACK.
    auto begin = v.at("begin64_0");
    put32(begin, 5, 3);
    w = take(rx, begin);
    rx.complete(w, job, nullptr);
    auto packet = v.at("data");
    put32(packet, 4, 0);
    assert(rx.data(packet) == Input::accepted);
    auto flush = v.at("flush");
    put32(flush, 9, 0);
    w = take(rx, flush);
    assert(!rx.validate(w));
    rx.disconnect();
    assert(rx.data(packet) == Input::busy && w.block[0] == 0xaa);
    rx.complete(w, 0, nullptr);
    assert(!rx.last_req && rx.next(w) && w.cleanup);
    rx.complete(w, 0, nullptr);
    assert(!rx.next(w));
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    const auto vectors = read_vectors(argv[1]);
    framing(vectors);
    transfer(vectors);
    ownership(vectors);
}
