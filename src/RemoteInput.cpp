#include "RemoteInput.h"

#include "Input.h"

#include <algorithm>
#include <utility>

namespace lazo {
namespace {

constexpr std::size_t MaxPending = 512;

std::int64_t micros(std::chrono::steady_clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
}

}

RemoteInput::RemoteInput(Injector inject)
    : inject_(std::move(inject)), worker_(&RemoteInput::run, this) {}

RemoteInput::~RemoteInput() {
    stop();
}

bool RemoteInput::enqueue(NetworkEvent event) {
    const auto now = Clock::now();
    std::lock_guard lock(mutex_);
    if (stopping_) {
        return true;
    }
    if (event.kind == NetworkEventKind::MouseMove && !queue_.empty() &&
        queue_.back().event.kind == NetworkEventKind::MouseMove) {
        // Preserve the oldest wait time, but never replay superseded positions.
        queue_.back().event = std::move(event);
        return true;
    }
    if (queue_.size() >= MaxPending) {
        // A dropped key-up could leave a modifier pressed. Release everything
        // and let the primary return to local control instead.
        queue_.clear();
        reset_ = true;
        ready_.notify_one();
        return false;
    }
    queue_.push_back({std::move(event), now});
    ready_.notify_one();
    return true;
}

void RemoteInput::reset() {
    std::lock_guard lock(mutex_);
    queue_.clear();
    reset_ = true;
    ready_.notify_one();
}

void RemoteInput::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        queue_.clear();
    }
    ready_.notify_one();
    if (worker_.joinable()) {
        worker_.join();
    }
}

RemoteInput::Metrics RemoteInput::takeMetrics() {
    std::lock_guard lock(mutex_);
    return std::exchange(metrics_, Metrics{});
}

void RemoteInput::run() {
    for (;;) {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return stopping_ || reset_ || !queue_.empty(); });
        if (stopping_ || reset_) {
            const bool stop = stopping_;
            reset_ = false;
            lock.unlock();
            releaseHeld();
            if (stop) {
                return;
            }
            continue;
        }
        Pending pending = std::move(queue_.front());
        queue_.pop_front();
        lock.unlock();
        apply(pending);
    }
}

bool RemoteInput::injectWindows(const NetworkEvent& event) {
    switch (event.kind) {
    case NetworkEventKind::MouseMove:
        return Input::injectMouseMove(event.screen, event.x, event.y);
    case NetworkEventKind::MouseButton:
        return Input::injectMouseButton(event.button, event.down);
    case NetworkEventKind::MouseWheel:
        return Input::injectMouseWheel(event.delta, event.extended);
    case NetworkEventKind::Key:
        return Input::injectKey(event.key, event.down, event.extended);
    default:
        return false;
    }
}

void RemoteInput::apply(const Pending& pending) {
    const auto& event = pending.event;
    const auto start = Clock::now();
    const bool accepted = inject_(event);
    const auto end = Clock::now();
    if (accepted && event.kind == NetworkEventKind::Key) {
        if (event.down) {
            keys_[event.key] = event.extended;
        } else {
            keys_.erase(event.key);
        }
    } else if (accepted && event.kind == NetworkEventKind::MouseButton) {
        if (event.down) {
            buttons_.insert(event.button);
        } else {
            buttons_.erase(event.button);
        }
    }
    std::lock_guard lock(mutex_);
    if (event.kind == NetworkEventKind::MouseMove) {
        metrics_.mouseMaxUs = std::max(metrics_.mouseMaxUs, micros(end - pending.since));
    }
    metrics_.queueMaxUs = std::max(metrics_.queueMaxUs, micros(start - pending.since));
    metrics_.injectMaxUs = std::max(metrics_.injectMaxUs, micros(end - start));
    if (!accepted) {
        ++metrics_.rejected;
    }
}

void RemoteInput::releaseHeld() {
    NetworkEvent release;
    release.kind = NetworkEventKind::Key;
    for (const auto& [key, extended] : keys_) {
        release.key = key;
        release.extended = extended;
        inject_(release);
    }
    release.kind = NetworkEventKind::MouseButton;
    for (const auto button : buttons_) {
        release.button = button;
        inject_(release);
    }
    keys_.clear();
    buttons_.clear();
}

}
