#include "UdpMouse.h"

#include <algorithm>
#include <windows.h>
#include <bcrypt.h>

namespace lazo {
namespace {

constexpr std::size_t PayloadSize = 25; // kind + two uint64 + two int32
constexpr std::size_t MacSize = 32;
constexpr std::uint64_t ProbeIntervalUs = 200000;
constexpr std::uint64_t ReplyTimeoutUs = 650000;
using Packet = std::array<std::uint8_t, PayloadSize + MacSize>;

bool sign(std::array<std::uint8_t, 32>& key, Packet& packet) {
    return BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, key.data(), static_cast<ULONG>(key.size()),
                      packet.data(), PayloadSize, packet.data() + PayloadSize, MacSize) == 0;
}

}

std::vector<std::uint8_t> MousePosition::encode() const {
    protocol::Writer writer;
    writer.u64(sequence);
    writer.u64(epoch);
    writer.i32(x);
    writer.i32(y);
    return writer.data();
}

bool MousePosition::decode(const std::vector<std::uint8_t>& bytes) {
    protocol::Reader reader(bytes);
    return reader.u64(sequence) && reader.u64(epoch) && reader.i32(x) && reader.i32(y) && reader.done();
}

bool MouseOrder::accept(const MousePosition& position) {
    if (position.sequence <= applied_ || position.epoch < epoch_) {
        return false;
    }
    if (position.epoch > epoch_) {
        if (!deferred_ || position.sequence > deferred_->sequence) {
            deferred_ = position;
        }
        return false;
    }
    applied_ = position.sequence;
    return true;
}

std::optional<MousePosition> MouseOrder::afterInput() {
    ++epoch_;
    if (deferred_ && deferred_->epoch == epoch_) {
        const auto position = *deferred_;
        deferred_.reset();
        if (accept(position)) {
            return position;
        }
    }
    return {};
}

UdpMouse::~UdpMouse() {
    close();
}

bool UdpMouse::open(SOCKET tcp, bool primary) {
    close();
    sockaddr_in local{}, peer{};
    int length = sizeof(local);
    if (getsockname(tcp, reinterpret_cast<sockaddr*>(&local), &length) != 0 || local.sin_family != AF_INET ||
        getpeername(tcp, reinterpret_cast<sockaddr*>(&peer), &length) != 0 || peer.sin_family != AF_INET) {
        return false;
    }
    primary_ = primary;
    if (primary && BCryptGenRandom(nullptr, key_.data(), static_cast<ULONG>(key_.size()),
                                   BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return false;
    }
    // Only the established TCP peer, with the same pair of IPv4 addresses and ports.
    socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    u_long nonBlocking = 1;
    if (socket_ == INVALID_SOCKET ||
        bind(socket_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
        connect(socket_, reinterpret_cast<sockaddr*>(&peer), sizeof(peer)) != 0 ||
        ioctlsocket(socket_, FIONBIO, &nonBlocking) != 0) {
        close();
        return false;
    }
    initialized_ = primary;
    return true;
}

void UdpMouse::close() {
    if (socket_ != INVALID_SOCKET) {
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
    }
    SecureZeroMemory(key_.data(), key_.size());
    initialized_ = false;
    lastProbe_ = rttUs_ = peakUs = 0;
    lastReply_ = 0;
    missedProbes = 0;
}

std::vector<std::uint8_t> UdpMouse::sessionKey() const {
    return {key_.begin(), key_.end()};
}

bool UdpMouse::setSessionKey(const std::vector<std::uint8_t>& key) {
    if (initialized_ || primary_ || socket_ == INVALID_SOCKET || key.size() != key_.size()) {
        return false;
    }
    std::copy(key.begin(), key.end(), key_.begin());
    initialized_ = true;
    return true;
}

void UdpMouse::probe(std::uint64_t now) {
    if (!initialized_ || now - lastProbe_ < ProbeIntervalUs) {
        return;
    }
    if (lastProbe_ && lastReply_ < lastProbe_) {
        ++missedProbes;
    }
    lastProbe_ = now;
    sendPacket(Kind::Ping, MousePosition{now});
}

bool UdpMouse::active(std::uint64_t now) const {
    const auto reply = lastReply_.load();
    return reply && now >= reply && now - reply < ReplyTimeoutUs;
}

bool UdpMouse::sendMove(const MousePosition& position) {
    return primary_ && sendPacket(Kind::Move, position);
}

bool UdpMouse::sendPacket(Kind kind, const MousePosition& data) {
    if (!initialized_) {
        return false;
    }
    Packet packet{};
    packet[0] = static_cast<std::uint8_t>(kind);
    const auto body = data.encode();
    std::copy(body.begin(), body.end(), packet.begin() + 1);
    return sign(key_, packet) &&
           send(socket_, reinterpret_cast<const char*>(packet.data()), sizeof(packet), 0) == sizeof(packet);
}

std::optional<MousePosition> UdpMouse::receive(std::uint64_t now) {
    Packet packet{};
    if (!initialized_ || recv(socket_, reinterpret_cast<char*>(packet.data()), sizeof(packet), 0) != sizeof(packet)) {
        return {};
    }
    Packet expected = packet;
    if (!sign(key_, expected)) {
        return {};
    }
    unsigned difference = 0;
    for (std::size_t i = PayloadSize; i < packet.size(); ++i) {
        difference |= expected[i] ^ packet[i];
    }
    MousePosition data;
    if (difference || !data.decode({packet.begin() + 1, packet.begin() + PayloadSize})) {
        return {};
    }
    switch (static_cast<Kind>(packet[0])) {
    case Kind::Ping:
        sendPacket(Kind::Pong, data);
        break;
    case Kind::Pong:
        if (data.sequence == lastProbe_ && data.sequence > lastReply_ && now >= data.sequence) {
            rttUs_ = now - data.sequence;
            peakUs = std::max(peakUs, rttUs_);
            lastReply_ = now;
        }
        break;
    case Kind::Move:
        if (!primary_) {
            return data;
        }
        break;
    }
    return {};
}

}
