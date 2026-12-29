#pragma once

#include "Protocol.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <winsock2.h>

namespace lazo {

enum class NetworkEventKind {
    Status,
    Log,
    Screen,
    MouseMove,
    MouseButton,
    MouseWheel,
    Key,
    Clipboard,
    Latency,
    ReturnControl,
    FileManifest,
    FileData,
    FileRequest,
    FileCancel,
};

struct NetworkEvent {
    NetworkEventKind kind = NetworkEventKind::Log;
    bool connected = false;
    std::wstring text;
    protocol::Screen screen;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t delta = 0;
    std::uint32_t key = 0;
    std::uint64_t value = 0;
    std::uint8_t button = 0;
    bool down = false;
    bool extended = false;
    std::vector<std::uint8_t> bytes;
};

class Network {
public:
    using EventHandler = std::function<void(NetworkEvent)>;

    Network(bool primary, std::wstring address, std::uint16_t port, EventHandler handler);
    ~Network();

    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;

    bool start(std::wstring& error);
    void stop();
    bool connected() const;
    protocol::Screen remoteScreen() const;

    void sendMouseMove(std::int32_t x, std::int32_t y);
    void sendMouseButton(std::uint8_t button, bool down);
    void sendMouseWheel(std::int32_t delta, bool horizontal);
    void sendKey(std::uint32_t key, bool down, bool extended);
    void sendClipboard(const std::wstring& text);
    void sendReturnControl();
    void sendFileManifest(const std::vector<std::uint8_t>& manifest);
    void sendFileData(const std::vector<std::uint8_t>& data);
    void sendFileRequest(std::uint64_t transferId, std::uint32_t index, std::uint64_t offset, std::uint32_t length);
    void sendFileCancel(std::uint64_t transferId);

private:
    enum class ReceiveResult {
        Frame,
        Timeout,
        Closed,
    };

    void run();
    bool openListener();
    SOCKET acceptClient();
    SOCKET connectToPrimary();
    bool configureSocket(SOCKET socket);
    bool handshake();
    void receiveLoop();
    ReceiveResult receiveFrame(protocol::Frame& frame);
    void dispatch(const protocol::Frame& frame);
    struct Outgoing {
        protocol::MessageType type = protocol::MessageType::Hello;
        std::vector<std::uint8_t> bytes;
    };

    static std::vector<std::uint8_t> makePacket(protocol::MessageType type, const std::vector<std::uint8_t>& payload);
    void queueFrame(protocol::MessageType type, const std::vector<std::uint8_t>& payload = {}, bool fileData = false);
    void sendLoop();
    void clearOutgoing();
    bool sendFrame(protocol::MessageType type, const std::vector<std::uint8_t>& payload = {});
    bool sendBytes(const void* data, std::size_t size);
    void closeConnection();
    void closeListener();
    void emit(NetworkEvent event);
    void emitStatus(bool connected, const std::wstring& text);
    void emitLog(const std::wstring& text);
    protocol::Screen localScreen() const;
    bool stopping() const;

    bool primary_;
    std::wstring address_;
    std::uint16_t port_;
    EventHandler handler_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> connected_{false};
    std::atomic<SOCKET> listener_{INVALID_SOCKET};
    std::atomic<SOCKET> socket_{INVALID_SOCKET};
    std::thread thread_;
    std::thread sendThread_;
    mutable std::mutex sendMutex_;
    std::mutex queueMutex_;
    std::condition_variable queueCondition_;
    std::condition_variable fileSpaceCondition_;
    std::deque<Outgoing> controlQueue_;
    std::deque<Outgoing> fileQueue_;
    Outgoing mousePacket_;
    bool mouseQueued_ = false;
    std::vector<std::uint8_t> receiveBuffer_;
    mutable std::mutex screenMutex_;
    protocol::Screen remoteScreen_;
};

}
