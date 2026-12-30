#pragma once

#include "Protocol.h"

#include <array>
#include <atomic>
#include <optional>
#include <winsock2.h>

namespace lazo {

// Positions can travel on either transport. An epoch ends at each reliable
// button, wheel or key event, so a later datagram cannot overtake that event.
struct MousePosition {
    std::uint64_t sequence = 0;
    std::uint64_t epoch = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;

    std::vector<std::uint8_t> encode() const;
    bool decode(const std::vector<std::uint8_t>& bytes);
};

class MouseOrder {
public:
    bool accept(const MousePosition& position);
    std::optional<MousePosition> afterInput();

private:
    std::uint64_t applied_ = 0;
    std::uint64_t epoch_ = 0;
    std::optional<MousePosition> deferred_;
};

class UdpMouse {
public:
    UdpMouse() = default;
    ~UdpMouse();
    UdpMouse(const UdpMouse&) = delete;
    UdpMouse& operator=(const UdpMouse&) = delete;

    bool open(SOCKET tcp, bool primary);
    void close();
    SOCKET socket() const { return socket_; }
    std::vector<std::uint8_t> sessionKey() const;
    bool setSessionKey(const std::vector<std::uint8_t>& key);
    void probe(std::uint64_t now);
    std::optional<MousePosition> receive(std::uint64_t now);
    bool active(std::uint64_t now) const;
    bool sendMove(const MousePosition& position);
    std::uint64_t rttUs() const { return rttUs_; }
    std::uint64_t peakUs = 0;
    unsigned missedProbes = 0;

private:
    enum class Kind : std::uint8_t { Move = 1, Ping, Pong };
    bool sendPacket(Kind kind, const MousePosition& data);
    SOCKET socket_ = INVALID_SOCKET;
    bool primary_ = false;
    bool initialized_ = false;
    std::array<std::uint8_t, 32> key_{};
    std::uint64_t lastProbe_ = 0;
    std::uint64_t rttUs_ = 0;
    std::atomic<std::uint64_t> lastReply_{0};
};

}
