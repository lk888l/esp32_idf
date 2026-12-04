#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

namespace c3::ble_ota
{
enum class Op : uint8_t
{
    begin = 1,
    flush,
    finish,
    cancel
};
enum class Input
{
    accepted,
    ready,
    busy,
    invalid
};
constexpr size_t block_size = 1024;

inline uint32_t le32(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

struct Command
{
    Op op{};
    uint8_t req{};
    uint32_t size{}, job{}, offset{};
    char digest[65]{}, version[32]{};
};

class ControlDecoder
{
    std::array<uint8_t, 36 + 31> payload_{};
    size_t used_{};
    uint8_t req_{}, op_{}, next_{};

    bool decode(Command& cmd) const
    {
        cmd = {};
        cmd.op = Op(op_);
        cmd.req = req_;
        if (cmd.op == Op::begin)
        {
            if (used_ <= 36) return false;
            cmd.size = le32(payload_.data());
            constexpr char hex[] = "0123456789abcdef";
            for (size_t i = 0; i < 32; ++i)
            {
                const uint8_t byte = payload_[4 + i];
                cmd.digest[2 * i] = hex[byte >> 4];
                cmd.digest[2 * i + 1] = hex[byte & 15];
            }
            for (size_t i = 36; i < used_; ++i)
            {
                const uint8_t ch = payload_[i];
                if ((ch < '0' || ch > '9') && ch != '.') return false;
                cmd.version[i - 36] = char(ch);
            }
            return true;
        }
        if (used_ != (cmd.op == Op::flush ? 8u : 4u)) return false;
        cmd.job = le32(payload_.data());
        if (cmd.op == Op::flush) cmd.offset = le32(payload_.data() + 4);
        return cmd.job != 0;
    }

   public:
    void reset()
    {
        req_ = next_ = 0;
        used_ = 0;
    }

    Input append(std::span<const uint8_t> frame, Command& cmd)
    {
        auto reject = [&]
        {
            reset();
            return Input::invalid;
        };
        if (frame.size() <= 5 || frame[0] != 1 || frame[1] < 1 || frame[1] > 4 || !frame[2] ||
            (frame[3] & ~3u))
            return reject();
        if (frame[3] & 1)
        {
            reset();
            op_ = frame[1];
            req_ = frame[2];
        }
        if (frame[1] != op_ || frame[2] != req_ || frame[4] != next_ ||
            frame.size() - 5 > payload_.size() - used_)
            return reject();
        std::memcpy(payload_.data() + used_, frame.data() + 5, frame.size() - 5);
        used_ += frame.size() - 5;
        ++next_;
        if (!(frame[3] & 2)) return Input::accepted;
        const bool ok = decode(cmd);
        reset();
        return ok ? Input::ready : Input::invalid;
    }
};

struct Work
{
    Command command;
    uint32_t generation{};
    // Stable until complete() because the host rejects input while work is pending.
    std::span<const uint8_t> block{};
    bool cleanup{};
};

// All calls are serialized by the adapter. Only backend operations run outside its lock.
class Receiver
{
    ControlDecoder decoder_;
    Command command_;
    uint32_t generation_{1}, command_generation_{}, owner_generation_{};
    uint32_t job_{}, committed_{}, size_{};
    size_t staged_{};
    bool pending_{};
    std::array<uint8_t, block_size> block_{};

   public:
    uint8_t last_req{};
    char result[40]{};

    void disconnect()
    {
        if (++generation_ == 0) ++generation_;
        decoder_.reset();
        staged_ = last_req = 0;
        result[0] = 0;
    }

    // Backend timeouts and application-local cancellation can release the underlying writer.
    uint32_t owned_job() const { return pending_ ? 0 : job_; }
    void observe(uint32_t observed_job, uint32_t backend_job, bool receiving)
    {
        if (!pending_ && job_ && job_ == observed_job && (job_ != backend_job || !receiving))
        {
            job_ = 0;
            staged_ = 0;
        }
    }

    Input control(std::span<const uint8_t> frame)
    {
        if (pending_ || (job_ && generation_ != owner_generation_)) return Input::busy;
        const auto rc = decoder_.append(frame, command_);
        if (rc == Input::ready)
        {
            if (command_.req == last_req) return Input::invalid;
            command_generation_ = generation_;
            pending_ = true;
        }
        return rc;
    }

    Input data(std::span<const uint8_t> frame)
    {
        if (pending_) return Input::busy;
        if (!job_ || generation_ != owner_generation_ || frame.size() <= 8 ||
            le32(frame.data()) != job_ || le32(frame.data() + 4) != committed_ + staged_ ||
            frame.size() - 8 > block_size - staged_ ||
            frame.size() - 8 > size_ - committed_ - staged_)
            return Input::invalid;
        std::memcpy(block_.data() + staged_, frame.data() + 8, frame.size() - 8);
        staged_ += frame.size() - 8;
        return Input::accepted;
    }

    // Single worker. A generation can change at any point, including during a flash operation.
    bool next(Work& work)
    {
        if (pending_ && command_generation_ != generation_) pending_ = false;
        if (job_ && owner_generation_ != generation_)
        {
            work = {};
            work.command.op = Op::cancel;
            work.command.job = job_;
            work.cleanup = true;
            pending_ = true;
            return true;
        }
        if (!pending_) return false;
        work = {command_, command_generation_, {block_.data(), staged_}, false};
        return true;
    }

    const char* validate(const Work& w) const
    {
        const auto& c = w.command;
        if (w.cleanup) return nullptr;
        if (c.op == Op::begin) return job_ ? "busy" : nullptr;
        if (!job_ || c.job != job_ || w.generation != owner_generation_) return "invalid_job";
        if (c.op == Op::flush)
        {
            if (c.offset != committed_) return "invalid_offset";
            if (!w.block.size() ||
                w.block.size() != std::min<size_t>(block_size, size_ - committed_))
                return "invalid_block_size";
        }
        if (c.op == Op::finish && committed_ != size_) return "incomplete";
        return nullptr;
    }

    void complete(const Work& w, uint32_t assigned_job, const char* error)
    {
        const auto& c = w.command;
        if (w.cleanup)
            job_ = 0;
        else if (!error)
        {
            switch (c.op)
            {
                case Op::begin:
                    job_ = assigned_job;
                    owner_generation_ = w.generation;
                    committed_ = 0;
                    size_ = c.size;
                    staged_ = 0;
                    break;
                case Op::flush:
                    committed_ += w.block.size();
                    staged_ = 0;
                    break;
                case Op::cancel:
                case Op::finish:
                    job_ = 0;
                    staged_ = 0;
                    break;
            }
        }
        if (!w.cleanup && generation_ == w.generation)
        {
            last_req = c.req;
            const char* value = error ? error : "ok";
            const auto count = std::min(std::strlen(value), sizeof(result) - 1);
            std::memcpy(result, value, count);
            result[count] = 0;
        }
        pending_ = false;
    }
};
}  // namespace c3::ble_ota
