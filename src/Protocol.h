#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lazo::protocol {

inline constexpr std::uint32_t Magic = 0x4f5a414c;
inline constexpr std::uint16_t Version = 1;
inline constexpr std::uint32_t HeaderSize = 12;
inline constexpr std::uint32_t MaxClipboardBytes = 2 * 1024 * 1024;
inline constexpr std::uint32_t MaxManifestBytes = 8 * 1024 * 1024;
inline constexpr std::uint32_t MaxFileChunkBytes = 64 * 1024;
inline constexpr std::uint32_t MaxFrameBytes = MaxManifestBytes + MaxFileChunkBytes;
// Ping payloads are echoed unchanged, including by v1 peers before flow control.
inline constexpr std::uint64_t MotionProbe = std::uint64_t{1} << 63;
inline constexpr std::uint8_t UdpMouseFeature = 1;

enum class MessageType : std::uint16_t {
    Hello = 1,
    MouseMove = 2,
    MouseButton = 3,
    MouseWheel = 4,
    Key = 5,
    Clipboard = 6,
    Ping = 7,
    Pong = 8,
    ReturnControl = 9,
    FileManifest = 10,
    FileData = 11,
    FileRequest = 12,
    FileCancel = 13,
    MouseSession = 14,
    MousePosition = 15,
};

struct Screen {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
};

struct Frame {
    MessageType type = MessageType::Hello;
    std::vector<std::uint8_t> payload;
};

class Writer {
public:
    void u8(std::uint8_t value);
    void u16(std::uint16_t value);
    void u32(std::uint32_t value);
    void u64(std::uint64_t value);
    void i32(std::int32_t value);
    void bytes(const void* data, std::size_t size);
    const std::vector<std::uint8_t>& data() const;

private:
    std::vector<std::uint8_t> data_;
};

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t>& data);

    bool u8(std::uint8_t& value);
    bool u16(std::uint16_t& value);
    bool u32(std::uint32_t& value);
    bool u64(std::uint64_t& value);
    bool i32(std::int32_t& value);
    bool take(std::size_t size, const std::uint8_t*& data);
    bool done() const;

private:
    const std::vector<std::uint8_t>& data_;
    std::size_t offset_ = 0;
};

std::vector<std::uint8_t> makeHello(bool primary, const Screen& screen, std::uint8_t features = 0);
bool parseHello(const Frame& frame, bool& primary, Screen& screen, std::uint8_t* features = nullptr);
std::vector<std::uint8_t> makeMouseMove(std::int32_t x, std::int32_t y);
bool parseMouseMove(const Frame& frame, std::int32_t& x, std::int32_t& y);
std::vector<std::uint8_t> makeMouseButton(std::uint8_t button, bool down);
bool parseMouseButton(const Frame& frame, std::uint8_t& button, bool& down);
std::vector<std::uint8_t> makeMouseWheel(std::int32_t delta, bool horizontal);
bool parseMouseWheel(const Frame& frame, std::int32_t& delta, bool& horizontal);
std::vector<std::uint8_t> makeKey(std::uint32_t key, bool down, bool extended);
bool parseKey(const Frame& frame, std::uint32_t& key, bool& down, bool& extended);
std::vector<std::uint8_t> makeTimestamp(std::uint64_t value);
bool parseTimestamp(const Frame& frame, std::uint64_t& value);
bool validClipboard(const Frame& frame);

}
