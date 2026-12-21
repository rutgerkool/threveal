/**
 *  @file       migration_tracker.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of the MigrationTracker class.
 */

#include "threveal/collection/migration_tracker.hpp"

#include "threveal/collection/ebpf_loader.hpp"
#include "threveal/core/events.hpp"

#include <bpf/libbpf.h>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// Shared BPF structures
#include "bpf_common.h"

namespace threveal::collection
{

void RingBufferDeleter::operator()(ring_buffer* rb) const noexcept
{
    ring_buffer__free(rb);
}

MigrationTracker::MigrationTracker(EbpfLoader loader, std::unique_ptr<Delivery> delivery,
                                   RingBufferPtr ring_buf) noexcept
    : loader_(std::move(loader)), delivery_(std::move(delivery)), ring_buf_(std::move(ring_buf))
{
}

MigrationTracker::~MigrationTracker()
{
    if (running_)
    {
        stop();
    }
}

MigrationTracker::MigrationTracker(MigrationTracker&& other) noexcept
    : loader_(std::move(other.loader_)),
      delivery_(std::move(other.delivery_)),
      ring_buf_(std::move(other.ring_buf_)),
      running_(std::exchange(other.running_, false))
{
}

auto MigrationTracker::operator=(MigrationTracker&& other) noexcept -> MigrationTracker&
{
    if (this == &other)
    {
        return *this;
    }

    if (running_)
    {
        stop();
    }

    // Release the ring buffer before the delivery state it points to
    ring_buf_ = std::move(other.ring_buf_);
    delivery_ = std::move(other.delivery_);
    loader_ = std::move(other.loader_);
    running_ = std::exchange(other.running_, false);

    return *this;
}

auto MigrationTracker::create(MigrationCallback callback)
    -> std::expected<MigrationTracker, EbpfError>
{
    if (!callback)
    {
        return std::unexpected(EbpfError::kInvalidState);
    }

    // Create and load the eBPF program
    auto loader = EbpfLoader::create();
    if (!loader)
    {
        return std::unexpected(loader.error());
    }

    // Get the ring buffer file descriptor
    int ring_fd = loader->ringBufferFd();
    if (ring_fd < 0)
    {
        return std::unexpected(EbpfError::kMapAccessFailed);
    }

    auto delivery = std::make_unique<Delivery>();
    delivery->callback = std::move(callback);

    RingBufferPtr ring_buf{ring_buffer__new(ring_fd, ringBufferCallback, delivery.get(), nullptr)};
    if (!ring_buf)
    {
        return std::unexpected(EbpfError::kMapAccessFailed);
    }

    return MigrationTracker{std::move(*loader), std::move(delivery), std::move(ring_buf)};
}

auto MigrationTracker::start() -> std::expected<void, EbpfError>
{
    if (running_)
    {
        return {};
    }

    auto result = loader_.attach();
    if (!result)
    {
        return std::unexpected(result.error());
    }

    running_ = true;
    return {};
}

void MigrationTracker::stop() noexcept
{
    if (!running_)
    {
        return;
    }

    loader_.detach();
    running_ = false;
}

auto MigrationTracker::poll(std::chrono::milliseconds timeout) -> int
{
    if (!ring_buf_)
    {
        return -1;
    }

    int timeout_ms = static_cast<int>(timeout.count());
    return ring_buffer__poll(ring_buf_.get(), timeout_ms);
}

auto MigrationTracker::setTargetPid(std::optional<std::uint32_t> pid)
    -> std::expected<void, EbpfError>
{
    std::uint32_t target = pid.value_or(0);
    return loader_.setTargetPid(target);
}

auto MigrationTracker::readCpuBusyTimes(std::uint64_t now_ns) const
    -> std::expected<std::vector<std::uint64_t>, EbpfError>
{
    return loader_.readCpuBusyTimes(now_ns);
}

auto MigrationTracker::isRunning() const noexcept -> bool
{
    return running_;
}

auto MigrationTracker::eventCount() const noexcept -> std::uint64_t
{
    return delivery_ ? delivery_->event_count.load(std::memory_order_relaxed) : 0;
}

auto MigrationTracker::ringBufferCallback(void* ctx, void* data, std::size_t size) -> int
{
    if (size < sizeof(migration_event))
    {
        return 0;
    }

    auto* delivery = static_cast<Delivery*>(ctx);
    if (delivery == nullptr || !delivery->callback)
    {
        return 0;
    }

    // Convert raw BPF event to C++ MigrationEvent
    const auto* raw_event = static_cast<const migration_event*>(data);

    core::MigrationEvent event{};
    event.timestamp_ns = raw_event->timestamp_ns;
    event.pid = raw_event->pid;
    event.tid = raw_event->tid;
    event.src_cpu = raw_event->src_cpu;
    event.dst_cpu = raw_event->dst_cpu;

    std::memcpy(event.comm.data(), raw_event->comm,
                std::min(sizeof(event.comm), sizeof(raw_event->comm)));

    delivery->callback(event);
    delivery->event_count.fetch_add(1, std::memory_order_relaxed);

    return 0;
}

}  // namespace threveal::collection
