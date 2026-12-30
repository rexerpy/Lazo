#include "Protocol.h"

#include <cstring>

namespace lazo::protocol {

void Writer::u8(std::uint8_t value) {
    data_.push_back(value);
}

void Writer::u16(std::uint16_t value) {
    data_.push_back(static_cast<std::uint8_t>(value));
    data_.push_back(static_cast<std::uint8_t>(value >> 8));
}

void Writer::u32(std::uint32_t value) {
    for (int shift = 0; shift != 32; shift += 8) {
        data_.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

void Writer::u64(std::uint64_t value) {
    for (int shift = 0; shift != 64; shift += 8) {
        data_.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

void Writer::i32(std::int32_t value) {
    u32(static_cast<std::uint32_t>(value));
}

void Writer::bytes(const void* data, std::size_t size) {
    const auto* first = static_cast<const std::uint8_t*>(data);
    data_.insert(data_.end(), first, first + size);
}

const std::vector<std::uint8_t>& Writer::data() const {
    return data_;
}

Reader::Reader(const std::vector<std::uint8_t>& data) : data_(data) {}

bool Reader::u8(std::uint8_t& value) {
    if (offset_ + 1 > data_.size()) {
        return false;
    }
    value = data_[offset_++];
    return true;
}

bool Reader::u16(std::uint16_t& value) {
    if (offset_ + 2 > data_.size()) {
        return false;
    }
    value = static_cast<std::uint16_t>(data_[offset_]) |
            static_cast<std::uint16_t>(data_[offset_ + 1] << 8);
    offset_ += 2;
    return true;
}

bool Reader::u32(std::uint32_t& value) {
    if (offset_ + 4 > data_.size()) {
        return false;
    }
    value = 0;
    for (int shift = 0; shift != 32; shift += 8) {
        value |= static_cast<std::uint32_t>(data_[offset_++]) << shift;
    }
    return true;
}

bool Reader::u64(std::uint64_t& value) {
    if (offset_ + 8 > data_.size()) {
        return false;
    }
    value = 0;
    for (int shift = 0; shift != 64; shift += 8) {
        value |= static_cast<std::uint64_t>(data_[offset_++]) << shift;
    }
    return true;
}

bool Reader::i32(std::int32_t& value) {
    std::uint32_t raw = 0;
    if (!u32(raw)) {
        return false;
    }
    std::memcpy(&value, &raw, sizeof(value));
    return true;
}

bool Reader::take(std::size_t size, const std::uint8_t*& data) {
    if (offset_ + size > data_.size()) {
        return false;
    }
    data = data_.data() + offset_;
    offset_ += size;
    return true;
}

bool Reader::done() const {
    return offset_ == data_.size();
}

std::vector<std::uint8_t> makeHello(bool primary, const Screen& screen, std::uint8_t features) {
    Writer writer;
    writer.u16(Version);
    writer.u8(primary ? 1 : 2);
    writer.u8(features);
    writer.i32(screen.left);
    writer.i32(screen.top);
    writer.i32(screen.width);
    writer.i32(screen.height);
    return writer.data();
}

bool parseHello(const Frame& frame, bool& primary, Screen& screen, std::uint8_t* features) {
    Reader reader(frame.payload);
    std::uint16_t version = 0;
    std::uint8_t role = 0;
    std::uint8_t reserved = 0;
    if (!reader.u16(version) || !reader.u8(role) || !reader.u8(reserved) ||
        !reader.i32(screen.left) || !reader.i32(screen.top) ||
        !reader.i32(screen.width) || !reader.i32(screen.height) || !reader.done()) {
        return false;
    }
    if (version != Version || (role != 1 && role != 2) || screen.width <= 0 || screen.height <= 0) {
        return false;
    }
    primary = role == 1;
    if (features) {
        *features = reserved;
    }
    return true;
}

std::vector<std::uint8_t> makeMouseMove(std::int32_t x, std::int32_t y) {
    Writer writer;
    writer.i32(x);
    writer.i32(y);
    return writer.data();
}

bool parseMouseMove(const Frame& frame, std::int32_t& x, std::int32_t& y) {
    Reader reader(frame.payload);
    return reader.i32(x) && reader.i32(y) && reader.done();
}

std::vector<std::uint8_t> makeMouseButton(std::uint8_t button, bool down) {
    Writer writer;
    writer.u8(button);
    writer.u8(down ? 1 : 0);
    return writer.data();
}

bool parseMouseButton(const Frame& frame, std::uint8_t& button, bool& down) {
    Reader reader(frame.payload);
    std::uint8_t state = 0;
    if (!reader.u8(button) || !reader.u8(state) || !reader.done() || button < 1 || button > 5 || state > 1) {
        return false;
    }
    down = state != 0;
    return true;
}

std::vector<std::uint8_t> makeMouseWheel(std::int32_t delta, bool horizontal) {
    Writer writer;
    writer.i32(delta);
    writer.u8(horizontal ? 1 : 0);
    return writer.data();
}

bool parseMouseWheel(const Frame& frame, std::int32_t& delta, bool& horizontal) {
    Reader reader(frame.payload);
    std::uint8_t direction = 0;
    if (!reader.i32(delta) || !reader.u8(direction) || !reader.done() || direction > 1) {
        return false;
    }
    horizontal = direction != 0;
    return true;
}

std::vector<std::uint8_t> makeKey(std::uint32_t key, bool down, bool extended) {
    Writer writer;
    writer.u32(key);
    writer.u8(down ? 1 : 0);
    writer.u8(extended ? 1 : 0);
    return writer.data();
}

bool parseKey(const Frame& frame, std::uint32_t& key, bool& down, bool& extended) {
    Reader reader(frame.payload);
    std::uint8_t state = 0;
    std::uint8_t flags = 0;
    if (!reader.u32(key) || !reader.u8(state) || !reader.u8(flags) || !reader.done() ||
        key == 0 || key > 0xff || state > 1 || flags > 1) {
        return false;
    }
    down = state != 0;
    extended = flags != 0;
    return true;
}

std::vector<std::uint8_t> makeTimestamp(std::uint64_t value) {
    Writer writer;
    writer.u64(value);
    return writer.data();
}

bool parseTimestamp(const Frame& frame, std::uint64_t& value) {
    Reader reader(frame.payload);
    return reader.u64(value) && reader.done();
}

bool validClipboard(const Frame& frame) {
    if (frame.payload.size() > MaxClipboardBytes || frame.payload.size() % 2 != 0) {
        return false;
    }
    const auto* text = reinterpret_cast<const wchar_t*>(frame.payload.data());
    const std::size_t length = frame.payload.size() / sizeof(wchar_t);
    for (std::size_t index = 0; index < length; ++index) {
        if (text[index] == L'\0') {
            return index == length - 1;
        }
    }
    return true;
}

}
