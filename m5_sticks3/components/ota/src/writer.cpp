#include "writer.hpp"
#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace c3::ota::detail
{
namespace
{
struct Request
{
    explicit Request(const Command& input) : cmd(input), done(xSemaphoreCreateBinaryStatic(&completion)) {}
    Command cmd;
    StaticSemaphore_t completion{};
    SemaphoreHandle_t done;
    std::unique_ptr<uint8_t[]> payload;
    std::atomic<unsigned> references{2};
    // Either the writer claims the operation or the caller withdraws it while queued.
    std::atomic<bool> claimed{};
    bool result{};
    void release() { if (references.fetch_sub(1) == 1) delete this; }
};
constexpr size_t depth = 3;
QueueHandle_t queue()
{
    static StaticQueue_t control;
    static uint8_t data[depth * sizeof(Request*)];
    static const auto result = xQueueCreateStatic(depth, sizeof(Request*), data, &control);
    return result;
}
SemaphoreHandle_t lifecycle()
{
    static StaticSemaphore_t control;
    static const auto result = xSemaphoreCreateMutexStatic(&control);
    return result;
}
bool active{};
void writer(void*)
{
    for (;;)
    {
        Request* req = nullptr;
        if (xQueueReceive(queue(), &req, pdMS_TO_TICKS(200)) == pdTRUE)
        {
            if (!req->claimed.exchange(true)) req->result = execute(req->cmd);
            xSemaphoreGive(req->done);
            req->release();
        }
        if (writer_tick()) continue;
        xSemaphoreTake(lifecycle(), portMAX_DELAY);
        if (uxQueueMessagesWaiting(queue()) == 0)
        {
            active = false;
            xSemaphoreGive(lifecycle());
            break;
        }
        xSemaphoreGive(lifecycle());
    }
    vTaskDelete(nullptr);
}
}
bool submit(Command& command)
{
    if (command.length > writer_block || (command.length && !command.data)) return false;
    std::unique_ptr<Request> owner(new(std::nothrow) Request(command));
    if (!owner) return false;
    if (command.length)
    {
        owner->payload.reset(new(std::nothrow) uint8_t[command.length]);
        if (!owner->payload) return false;
        std::memcpy(owner->payload.get(), command.data, command.length);
        owner->cmd.data = owner->payload.get();
    }
    if (xSemaphoreTake(lifecycle(), pdMS_TO_TICKS(1000)) != pdTRUE) return false;
    if (!active) active = xTaskCreate(writer, "ota_writer", 7168, nullptr, 3, nullptr) == pdPASS;
    auto* req = owner.get();
    const bool queued = active && xQueueSend(queue(), &req, 0) == pdTRUE;
    xSemaphoreGive(lifecycle());
    if (!queued) return false;
    owner.release();
    bool completed = xSemaphoreTake(req->done, pdMS_TO_TICKS(25000)) == pdTRUE;
    if (!completed && req->claimed.exchange(true))
    {
        // Once flash processing starts, its definitive outcome belongs to this caller.
        // Returning early could strand an active job or falsely report a failed commit.
        completed = xSemaphoreTake(req->done, portMAX_DELAY) == pdTRUE;
    }
    if (completed) command.job = req->cmd.job;
    const bool result = completed && req->result;
    req->release();
    return result;
}
}
