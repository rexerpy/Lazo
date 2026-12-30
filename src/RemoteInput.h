#pragma once

#include "Network.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace lazo {

// Secondary only. SendInput can wait for Windows or another application's
// hooks, so neither the socket reader nor the UI should have to wait for it.
class RemoteInput {
public:
    struct Metrics {
        std::int64_t mouseMaxUs = 0;
        std::int64_t queueMaxUs = 0;
        std::int64_t injectMaxUs = 0;
        unsigned rejected = 0;
    };

    using Injector = std::function<bool(const NetworkEvent&)>;
    explicit RemoteInput(Injector inject = injectWindows);
    ~RemoteInput();

    // False requests an emergency return to the primary on queue overflow.
    bool enqueue(NetworkEvent event);
    void reset();
    void stop();
    Metrics takeMetrics();

private:
    using Clock = std::chrono::steady_clock;
    struct Pending {
        NetworkEvent event;
        Clock::time_point since;
    };

    static bool injectWindows(const NetworkEvent& event);
    void run();
    void apply(const Pending& pending);
    void releaseHeld();

    Injector inject_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Pending> queue_;
    bool reset_ = false;
    bool stopping_ = false;
    Metrics metrics_;

    // Only accessed on the injection thread, including disconnect cleanup.
    std::map<std::uint32_t, bool> keys_;
    std::set<std::uint8_t> buttons_;
    std::thread worker_;
};

}
