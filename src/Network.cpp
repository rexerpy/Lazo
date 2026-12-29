#include "Network.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ws2tcpip.h>
#include <windows.h>

namespace lazo {
namespace {

std::wstring errorText(unsigned long error) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring text = length && buffer ? std::wstring(buffer, length) : L"Error " + std::to_wstring(error);
    if (buffer) {
        LocalFree(buffer);
    }
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    return text;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}

void closeSocket(std::atomic<SOCKET>& target) {
    const SOCKET socket = target.exchange(INVALID_SOCKET);
    if (socket != INVALID_SOCKET) {
        shutdown(socket, SD_BOTH);
        closesocket(socket);
    }
}

struct WinsockRuntime {
    WSADATA data{};
    int result = WSAStartup(MAKEWORD(2, 2), &data);
    ~WinsockRuntime() {
        if (result == 0) {
            WSACleanup();
        }
    }
};

}

Network::Network(bool primary, std::wstring address, std::uint16_t port, EventHandler handler)
    : primary_(primary), address_(std::move(address)), port_(port), handler_(std::move(handler)) {}

Network::~Network() {
    stop();
}

bool Network::start(std::wstring& error) {
    static WinsockRuntime winsock;
    if (winsock.result != 0) {
        error = L"No se pudo iniciar Winsock: " + errorText(winsock.result);
        return false;
    }
    if (thread_.joinable()) {
        return true;
    }
    stopping_ = false;
    try {
        sendThread_ = std::thread(&Network::sendLoop, this);
        thread_ = std::thread(&Network::run, this);
        return true;
    } catch (const std::exception& exception) {
        error = L"No se pudo crear el hilo de red: " + std::wstring(exception.what(), exception.what() + std::strlen(exception.what()));
        return false;
    }
}

void Network::stop() {
    stopping_ = true;
    closeListener();
    closeConnection();
    queueCondition_.notify_all();
    fileSpaceCondition_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
    if (sendThread_.joinable()) {
        sendThread_.join();
    }
}

bool Network::connected() const {
    return connected_;
}

protocol::Screen Network::remoteScreen() const {
    std::lock_guard lock(screenMutex_);
    return remoteScreen_;
}

void Network::sendMouseMove(std::int32_t x, std::int32_t y) {
    if (!connected_) {
        return;
    }
    Outgoing packet{protocol::MessageType::MouseMove, makePacket(protocol::MessageType::MouseMove, protocol::makeMouseMove(x, y))};
    {
        std::lock_guard lock(queueMutex_);
        if (!connected_) {
            return;
        }
        mousePacket_ = std::move(packet);
        mouseQueued_ = true;
    }
    queueCondition_.notify_one();
}

void Network::sendMouseButton(std::uint8_t button, bool down) {
    if (connected_) {
        queueFrame(protocol::MessageType::MouseButton, protocol::makeMouseButton(button, down));
    }
}

void Network::sendMouseWheel(std::int32_t delta, bool horizontal) {
    if (connected_) {
        queueFrame(protocol::MessageType::MouseWheel, protocol::makeMouseWheel(delta, horizontal));
    }
}

void Network::sendKey(std::uint32_t key, bool down, bool extended) {
    if (connected_) {
        queueFrame(protocol::MessageType::Key, protocol::makeKey(key, down, extended));
    }
}

void Network::sendClipboard(const std::wstring& text) {
    if (!connected_ || text.size() * sizeof(wchar_t) > protocol::MaxClipboardBytes) {
        return;
    }
    std::vector<std::uint8_t> payload;
    payload.reserve(text.size() * sizeof(wchar_t));
    const auto* first = reinterpret_cast<const std::uint8_t*>(text.data());
    payload.insert(payload.end(), first, first + text.size() * sizeof(wchar_t));
    queueFrame(protocol::MessageType::Clipboard, payload);
}

void Network::sendReturnControl() {
    if (connected_) {
        queueFrame(protocol::MessageType::ReturnControl);
    }
}

void Network::sendFileManifest(const std::vector<std::uint8_t>& manifest) {
    if (connected_ && manifest.size() <= protocol::MaxManifestBytes) {
        queueFrame(protocol::MessageType::FileManifest, manifest);
    }
}

void Network::sendFileData(const std::vector<std::uint8_t>& data) {
    if (connected_ && data.size() <= protocol::MaxFileChunkBytes + 20) {
        queueFrame(protocol::MessageType::FileData, data, true);
    }
}

void Network::sendFileRequest(std::uint64_t transferId, std::uint32_t index, std::uint64_t offset, std::uint32_t length) {
    if (connected_) {
        protocol::Writer writer;
        writer.u64(transferId);
        writer.u32(index);
        writer.u64(offset);
        writer.u32(length);
        queueFrame(protocol::MessageType::FileRequest, writer.data());
    }
}

void Network::sendFileCancel(std::uint64_t transferId) {
    if (connected_) {
        queueFrame(protocol::MessageType::FileCancel, protocol::makeTimestamp(transferId));
    }
}

void Network::run() {
    emitStatus(false, primary_ ? L"Esperando al secundario" : L"Buscando al principal");
    while (!stopping()) {
        SOCKET connection = INVALID_SOCKET;
        if (primary_) {
            if (listener_ == INVALID_SOCKET && !openListener()) {
                for (int index = 0; index < 20 && !stopping(); ++index) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                continue;
            }
            connection = acceptClient();
        } else {
            connection = connectToPrimary();
        }
        if (connection == INVALID_SOCKET) {
            if (!stopping()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            continue;
        }

        socket_.store(connection);
        receiveBuffer_.clear();
        if (!configureSocket(connection) || !handshake()) {
            closeConnection();
            if (!stopping()) {
                emitStatus(false, primary_ ? L"Esperando al secundario" : L"Reconectando");
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            continue;
        }

        receiveLoop();
        closeConnection();
        if (!stopping()) {
            emitStatus(false, primary_ ? L"Secundario desconectado. Esperando una nueva conexión" : L"Principal desconectado. Reconectando");
            for (int index = 0; index < 20 && !stopping(); ++index) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }
    closeConnection();
    closeListener();
}

bool Network::openListener() {
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        emitLog(L"No se pudo crear el socket: " + errorText(WSAGetLastError()));
        return false;
    }
    BOOL reuse = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port_);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
        listen(listener, 1) == SOCKET_ERROR) {
        emitLog(L"El puerto no está disponible: " + errorText(WSAGetLastError()));
        closesocket(listener);
        return false;
    }
    listener_.store(listener);
    emitLog(L"Escuchando en el puerto " + std::to_wstring(port_));
    return true;
}

SOCKET Network::acceptClient() {
    const SOCKET listener = listener_.load();
    if (listener == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }
    fd_set readers;
    FD_ZERO(&readers);
    FD_SET(listener, &readers);
    timeval timeout{1, 0};
    const int selected = select(0, &readers, nullptr, nullptr, &timeout);
    if (selected <= 0 || stopping()) {
        return INVALID_SOCKET;
    }
    SOCKET accepted = accept(listener, nullptr, nullptr);
    if (accepted == INVALID_SOCKET) {
        closeListener();
    }
    return accepted;
}

SOCKET Network::connectToPrimary() {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* addresses = nullptr;
    const std::string host = narrow(address_);
    const std::string port = std::to_string(port_);
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &addresses) != 0) {
        return INVALID_SOCKET;
    }

    SOCKET result = INVALID_SOCKET;
    for (addrinfo* current = addresses; current && !stopping(); current = current->ai_next) {
        SOCKET candidate = ::socket(current->ai_family, current->ai_socktype, current->ai_protocol);
        if (candidate == INVALID_SOCKET) {
            continue;
        }
        u_long nonBlocking = 1;
        ioctlsocket(candidate, FIONBIO, &nonBlocking);
        const int connectedNow = connect(candidate, current->ai_addr, static_cast<int>(current->ai_addrlen));
        bool success = connectedNow == 0;
        if (!success && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writers;
            FD_ZERO(&writers);
            FD_SET(candidate, &writers);
            timeval timeout{2, 0};
            if (select(0, nullptr, &writers, nullptr, &timeout) > 0) {
                int error = 0;
                int size = sizeof(error);
                success = getsockopt(candidate, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0 && error == 0;
            }
        }
        nonBlocking = 0;
        ioctlsocket(candidate, FIONBIO, &nonBlocking);
        if (success) {
            result = candidate;
            break;
        }
        closesocket(candidate);
    }
    freeaddrinfo(addresses);
    return result;
}

bool Network::configureSocket(SOCKET socket) {
    BOOL noDelay = TRUE;
    DWORD sendTimeout = 5000;
    return setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay)) == 0 &&
           setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeout), sizeof(sendTimeout)) == 0;
}

bool Network::handshake() {
    if (!sendFrame(protocol::MessageType::Hello, protocol::makeHello(primary_, localScreen()))) {
        return false;
    }
    const ULONGLONG deadline = GetTickCount64() + 10000;
    while (!stopping() && GetTickCount64() < deadline) {
        protocol::Frame frame;
        const ReceiveResult result = receiveFrame(frame);
        if (result == ReceiveResult::Closed) {
            return false;
        }
        if (result == ReceiveResult::Timeout) {
            continue;
        }
        bool remotePrimary = false;
        protocol::Screen screen;
        if (frame.type != protocol::MessageType::Hello || !protocol::parseHello(frame, remotePrimary, screen) ||
            remotePrimary == primary_) {
            emitLog(L"El otro equipo usa una versión o un rol incompatible");
            return false;
        }
        {
            std::lock_guard lock(screenMutex_);
            remoteScreen_ = screen;
        }
        connected_ = true;
        NetworkEvent screenEvent;
        screenEvent.kind = NetworkEventKind::Screen;
        screenEvent.screen = screen;
        emit(std::move(screenEvent));
        emitStatus(true, primary_ ? L"Secundario conectado. Cruza el borde para controlarlo" : L"Conectado con el principal. Esperando el control");
        emitLog(primary_ ? L"Secundario conectado" : L"Conectado con el principal");
        return true;
    }
    return false;
}

void Network::receiveLoop() {
    ULONGLONG lastReceived = GetTickCount64();
    ULONGLONG lastPing = 0;
    while (!stopping() && connected_) {
        protocol::Frame frame;
        const ReceiveResult result = receiveFrame(frame);
        if (result == ReceiveResult::Closed) {
            return;
        }
        const ULONGLONG now = GetTickCount64();
        if (result == ReceiveResult::Frame) {
            lastReceived = now;
            dispatch(frame);
        }
        if (now - lastReceived > 15000) {
            emitLog(L"Tiempo de espera agotado");
            return;
        }
        if (now - lastPing >= 3000) {
            if (!sendFrame(protocol::MessageType::Ping, protocol::makeTimestamp(now))) {
                return;
            }
            lastPing = now;
        }
    }
}

Network::ReceiveResult Network::receiveFrame(protocol::Frame& frame) {
    while (!stopping()) {
        if (receiveBuffer_.size() >= protocol::HeaderSize) {
            const std::uint32_t magic = static_cast<std::uint32_t>(receiveBuffer_[0]) |
                                        (static_cast<std::uint32_t>(receiveBuffer_[1]) << 8) |
                                        (static_cast<std::uint32_t>(receiveBuffer_[2]) << 16) |
                                        (static_cast<std::uint32_t>(receiveBuffer_[3]) << 24);
            const auto type = static_cast<std::uint16_t>(receiveBuffer_[4] | (receiveBuffer_[5] << 8));
            const std::uint32_t length = static_cast<std::uint32_t>(receiveBuffer_[8]) |
                                         (static_cast<std::uint32_t>(receiveBuffer_[9]) << 8) |
                                         (static_cast<std::uint32_t>(receiveBuffer_[10]) << 16) |
                                         (static_cast<std::uint32_t>(receiveBuffer_[11]) << 24);
            if (magic != protocol::Magic || length > protocol::MaxFrameBytes) {
                return ReceiveResult::Closed;
            }
            if (receiveBuffer_.size() >= protocol::HeaderSize + length) {
                frame.type = static_cast<protocol::MessageType>(type);
                frame.payload.assign(receiveBuffer_.begin() + protocol::HeaderSize,
                                     receiveBuffer_.begin() + protocol::HeaderSize + length);
                receiveBuffer_.erase(receiveBuffer_.begin(), receiveBuffer_.begin() + protocol::HeaderSize + length);
                return ReceiveResult::Frame;
            }
        }

        const SOCKET socket = socket_.load();
        if (socket == INVALID_SOCKET) {
            return ReceiveResult::Closed;
        }
        fd_set readers;
        FD_ZERO(&readers);
        FD_SET(socket, &readers);
        timeval timeout{0, 500000};
        const int selected = select(0, &readers, nullptr, nullptr, &timeout);
        if (selected == 0) {
            return ReceiveResult::Timeout;
        }
        if (selected == SOCKET_ERROR) {
            return ReceiveResult::Closed;
        }
        std::uint8_t buffer[16384];
        const int received = recv(socket, reinterpret_cast<char*>(buffer), sizeof(buffer), 0);
        if (received <= 0) {
            return ReceiveResult::Closed;
        }
        receiveBuffer_.insert(receiveBuffer_.end(), buffer, buffer + received);
        if (receiveBuffer_.size() > protocol::MaxFrameBytes + protocol::HeaderSize) {
            return ReceiveResult::Closed;
        }
    }
    return ReceiveResult::Closed;
}

void Network::dispatch(const protocol::Frame& frame) {
    NetworkEvent event;
    switch (frame.type) {
    case protocol::MessageType::Ping: {
        std::uint64_t timestamp = 0;
        if (protocol::parseTimestamp(frame, timestamp)) {
            sendFrame(protocol::MessageType::Pong, protocol::makeTimestamp(timestamp));
        }
        return;
    }
    case protocol::MessageType::Pong:
        event.kind = NetworkEventKind::Latency;
        if (protocol::parseTimestamp(frame, event.value)) {
            const ULONGLONG now = GetTickCount64();
            event.value = event.value <= now ? now - event.value : 0;
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::Clipboard:
        if (protocol::validClipboard(frame)) {
            event.kind = NetworkEventKind::Clipboard;
            event.bytes = frame.payload;
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::ReturnControl:
        if (primary_ && frame.payload.empty()) {
            event.kind = NetworkEventKind::ReturnControl;
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::FileManifest:
        if (frame.payload.size() <= protocol::MaxManifestBytes) {
            event.kind = NetworkEventKind::FileManifest;
            event.bytes = frame.payload;
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::FileData:
        if (frame.payload.size() >= 20 && frame.payload.size() <= protocol::MaxFileChunkBytes + 20) {
            event.kind = NetworkEventKind::FileData;
            event.bytes = frame.payload;
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::FileRequest:
        if (frame.payload.size() == 24) {
            event.kind = NetworkEventKind::FileRequest;
            event.bytes = frame.payload;
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::FileCancel:
        if (frame.payload.size() == 8) {
            event.kind = NetworkEventKind::FileCancel;
            event.bytes = frame.payload;
            emit(std::move(event));
        }
        return;
    default:
        break;
    }

    if (!primary_) {
        switch (frame.type) {
        case protocol::MessageType::MouseMove:
            if (protocol::parseMouseMove(frame, event.x, event.y)) {
                event.kind = NetworkEventKind::MouseMove;
                event.screen = remoteScreen();
                emit(std::move(event));
            }
            break;
        case protocol::MessageType::MouseButton:
            if (protocol::parseMouseButton(frame, event.button, event.down)) {
                event.kind = NetworkEventKind::MouseButton;
                emit(std::move(event));
            }
            break;
        case protocol::MessageType::MouseWheel:
            if (protocol::parseMouseWheel(frame, event.delta, event.extended)) {
                event.kind = NetworkEventKind::MouseWheel;
                emit(std::move(event));
            }
            break;
        case protocol::MessageType::Key:
            if (protocol::parseKey(frame, event.key, event.down, event.extended)) {
                event.kind = NetworkEventKind::Key;
                emit(std::move(event));
            }
            break;
        default:
            break;
        }
    }
}

std::vector<std::uint8_t> Network::makePacket(protocol::MessageType type, const std::vector<std::uint8_t>& payload) {
    protocol::Writer writer;
    writer.u32(protocol::Magic);
    writer.u16(static_cast<std::uint16_t>(type));
    writer.u16(0);
    writer.u32(static_cast<std::uint32_t>(payload.size()));
    auto packet = writer.data();
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

void Network::queueFrame(protocol::MessageType type, const std::vector<std::uint8_t>& payload, bool fileData) {
    Outgoing packet{type, makePacket(type, payload)};
    {
        std::unique_lock lock(queueMutex_);
        if (fileData) {
            fileSpaceCondition_.wait(lock, [&] {
                return stopping_ || !connected_ || fileQueue_.size() < 32;
            });
            if (stopping_ || !connected_) {
                return;
            }
            fileQueue_.push_back(std::move(packet));
        } else {
            if (!connected_ || stopping_) {
                return;
            }
            if (type == protocol::MessageType::Clipboard || type == protocol::MessageType::FileManifest) {
                controlQueue_.erase(std::remove_if(controlQueue_.begin(), controlQueue_.end(), [&](const Outgoing& queued) {
                    return queued.type == type;
                }), controlQueue_.end());
            }
            if (controlQueue_.size() >= 512) {
                lock.unlock();
                connected_ = false;
                closeSocket(socket_);
                return;
            }
            controlQueue_.push_back(std::move(packet));
        }
    }
    queueCondition_.notify_one();
}

void Network::sendLoop() {
    while (!stopping_) {
        Outgoing packet;
        bool mouse = false;
        bool file = false;
        {
            std::unique_lock lock(queueMutex_);
            queueCondition_.wait(lock, [&] {
                return stopping_ || !controlQueue_.empty() || mouseQueued_ || !fileQueue_.empty();
            });
            if (stopping_) {
                return;
            }
            if (!connected_) {
                controlQueue_.clear();
                fileQueue_.clear();
                mouseQueued_ = false;
                mousePacket_.bytes.clear();
                continue;
            }
            if (!controlQueue_.empty()) {
                packet = std::move(controlQueue_.front());
                controlQueue_.pop_front();
            } else if (mouseQueued_) {
                packet = std::move(mousePacket_);
                mouseQueued_ = false;
                mouse = true;
            } else {
                packet = std::move(fileQueue_.front());
                fileQueue_.pop_front();
                file = true;
            }
        }
        if (file) {
            fileSpaceCondition_.notify_all();
        }
        if (!sendBytes(packet.bytes.data(), packet.bytes.size())) {
            clearOutgoing();
            continue;
        }
        if (mouse) {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    }
}

void Network::clearOutgoing() {
    {
        std::lock_guard lock(queueMutex_);
        controlQueue_.clear();
        fileQueue_.clear();
        mousePacket_.bytes.clear();
        mouseQueued_ = false;
    }
    fileSpaceCondition_.notify_all();
}

bool Network::sendFrame(protocol::MessageType type, const std::vector<std::uint8_t>& payload) {
    const auto packet = makePacket(type, payload);
    return sendBytes(packet.data(), packet.size());
}

bool Network::sendBytes(const void* data, std::size_t size) {
    std::lock_guard lock(sendMutex_);
    const SOCKET socket = socket_.load();
    if (socket == INVALID_SOCKET) {
        return false;
    }
    const auto* cursor = static_cast<const char*>(data);
    while (size != 0 && !stopping()) {
        const int chunk = static_cast<int>(std::min<std::size_t>(size, 65536));
        const int sent = send(socket, cursor, chunk, 0);
        if (sent <= 0) {
            return false;
        }
        cursor += sent;
        size -= static_cast<std::size_t>(sent);
    }
    return size == 0;
}

void Network::closeConnection() {
    connected_ = false;
    {
        std::lock_guard lock(sendMutex_);
        closeSocket(socket_);
    }
    clearOutgoing();
}

void Network::closeListener() {
    closeSocket(listener_);
}

void Network::emit(NetworkEvent event) {
    if (handler_) {
        handler_(std::move(event));
    }
}

void Network::emitStatus(bool isConnected, const std::wstring& text) {
    NetworkEvent event;
    event.kind = NetworkEventKind::Status;
    event.connected = isConnected;
    event.text = text;
    emit(std::move(event));
}

void Network::emitLog(const std::wstring& text) {
    NetworkEvent event;
    event.kind = NetworkEventKind::Log;
    event.text = text;
    emit(std::move(event));
}

protocol::Screen Network::localScreen() const {
    protocol::Screen screen;
    screen.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    screen.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    screen.width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    screen.height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return screen;
}

bool Network::stopping() const {
    return stopping_;
}

}
