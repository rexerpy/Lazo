#include "Network.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ws2tcpip.h>
#include <windows.h>
#include <mstcpip.h>
#include <iphlpapi.h>

namespace lazo {
namespace {

constexpr std::uint64_t MoveIntervalUs = 5000;
constexpr std::uint64_t FinalPositionDelayUs = 45000;
constexpr std::uint64_t MovesPerProbe = 2;
constexpr std::uint64_t MaxUnconfirmedMoves = 6;

// Each PC must use its own interface index for a link-local IPv6 address.
bool localLinkAddress(sockaddr_in6& result) {
    ULONG bytes = 15 * 1024;
    std::vector<std::uint8_t> buffer(bytes);
    constexpr ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER |
                            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST;
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG status = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, adapters, &bytes);
    if (status == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(bytes);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        status = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, adapters, &bytes);
    }
    if (status != NO_ERROR) {
        return false;
    }
    const IP_ADAPTER_ADDRESSES* best = nullptr;
    for (auto* nic = adapters; nic; nic = nic->Next) {
        if (nic->OperStatus != IfOperStatusUp || !nic->Ipv6IfIndex ||
            (nic->IfType != IF_TYPE_ETHERNET_CSMACD && nic->IfType != IF_TYPE_IEEE80211)) {
            continue;
        }
        if (best && (best->FirstGatewayAddress != nullptr) != (nic->FirstGatewayAddress != nullptr)) {
            if (best->FirstGatewayAddress) {
                continue;
            }
        } else if (best && best->Ipv6Metric <= nic->Ipv6Metric) {
            continue;
        }
        for (auto* item = nic->FirstUnicastAddress; item; item = item->Next) {
            if (item->DadState != IpDadStatePreferred || item->Address.lpSockaddr->sa_family != AF_INET6) {
                continue;
            }
            const auto* address = reinterpret_cast<const sockaddr_in6*>(item->Address.lpSockaddr);
            if (IN6_IS_ADDR_LINKLOCAL(&address->sin6_addr)) {
                result = *address;
                result.sin6_scope_id = nic->Ipv6IfIndex;
                best = nic;
                break;
            }
        }
    }
    return best != nullptr;
}

std::uint64_t nowMicros() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

// A key or button interrupts the timer immediately. Avoid changing the system timer resolution.
void waitForWork(HANDLE signal, HANDLE timer, std::uint64_t delayUs) {
    if (delayUs == 0) {
        WaitForSingleObject(signal, INFINITE);
        return;
    }
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(delayUs * 10);
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        const HANDLE handles[]{signal, timer};
        WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    } else {
        WaitForSingleObject(signal, static_cast<DWORD>((delayUs + 999) / 1000));
    }
}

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

Network::Network(bool primary, std::wstring address, std::uint16_t port, EventHandler handler, bool listenIPv6)
    : primary_(primary), listenIPv6_(listenIPv6), address_(std::move(address)), port_(port), handler_(std::move(handler)) {}

Network::~Network() {
    stop();
    if (queueEvent_) {
        CloseHandle(queueEvent_);
    }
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
    if (!queueEvent_) {
        queueEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!queueEvent_) {
            error = L"No se pudo iniciar la cola de envío";
            return false;
        }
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
    if (queueEvent_) {
        SetEvent(queueEvent_);
    }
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
    std::lock_guard lock(queueMutex_);
    if (!connected_ || stopping_) {
        return;
    }
    ++position_.sequence;
    position_.x = x;
    position_.y = y;
    syncDueUs_ = 0;
    if (!movePending_) {
        movePending_ = true;
        SetEvent(motionEvent_ ? motionEvent_ : queueEvent_);
    }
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
        queueFrame(protocol::MessageType::FileData, data);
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
        const auto id = protocol::makeTimestamp(transferId);
        discardFileFrames(id);
        queueFrame(protocol::MessageType::FileCancel, id);
    }
}

void Network::discardFileFrames(const std::vector<std::uint8_t>& id) {
    // The first eight payload bytes identify the offer on all three file frames.
    const auto belongs = [&](const Outgoing& queued) {
        return (queued.type == protocol::MessageType::FileData ||
                queued.type == protocol::MessageType::FileRequest ||
                queued.type == protocol::MessageType::FileManifest) &&
               queued.bytes.size() >= protocol::HeaderSize + id.size() &&
               std::equal(id.begin(), id.end(), queued.bytes.begin() + protocol::HeaderSize);
    };
    {
        std::lock_guard lock(queueMutex_);
        fileQueue_.erase(std::remove_if(fileQueue_.begin(), fileQueue_.end(), belongs), fileQueue_.end());
        controlQueue_.erase(std::remove_if(controlQueue_.begin(), controlQueue_.end(), belongs), controlQueue_.end());
    }
    fileSpaceCondition_.notify_all();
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
        previousRetransmitted_ = 0;
        clipboardReceived_ = fileBlocks_ = 0;
        if (!configureSocket(connection) || !handshake()) {
            closeConnection();
            udp_.close();
            if (!stopping()) {
                emitStatus(false, primary_ ? L"Esperando al secundario" : L"Reconectando");
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            continue;
        }

        // A large TCP write may block in Winsock even with an empty application
        // queue. Only a primary with a negotiated UDP channel needs this worker.
        std::thread motion;
        if (primary_ && udp_.socket() != INVALID_SOCKET) {
            std::lock_guard lock(queueMutex_);
            motionEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (motionEvent_) {
                try {
                    motion = std::thread(&Network::motionLoop, this);
                } catch (const std::system_error&) {
                    // The regular sender can still handle both transports.
                    CloseHandle(motionEvent_);
                    motionEvent_ = nullptr;
                }
            }
        }
        receiveLoop();
        closeConnection();
        if (motion.joinable()) {
            SetEvent(motionEvent_);
            motion.join();
            std::lock_guard lock(queueMutex_);
            CloseHandle(motionEvent_);
            motionEvent_ = nullptr;
        }
        udp_.close();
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
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    v4.sin_addr.s_addr = htonl(INADDR_ANY);
    if (!listenIPv6_ && !address_.empty() && InetPtonW(AF_INET, address_.c_str(), &v4.sin_addr) != 1) {
        emitLog(L"Dirección local no válida");
        return false;
    }
    v4.sin_port = htons(port_);
    sockaddr_in6 v6{};
    if (listenIPv6_) {
        if (!localLinkAddress(v6)) {
            emitStatus(false, L"No hay IPv6 local disponible. Prueba con IPv4.");
            return false;
        }
        v6.sin6_port = htons(port_);
    }
    const sockaddr* address = listenIPv6_ ? reinterpret_cast<const sockaddr*>(&v6) : reinterpret_cast<const sockaddr*>(&v4);
    const int length = listenIPv6_ ? sizeof(v6) : sizeof(v4);
    SOCKET listener = ::socket(address->sa_family, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        emitLog(L"No se pudo crear el socket: " + errorText(WSAGetLastError()));
        return false;
    }
    BOOL reuse = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    if (bind(listener, address, length) == SOCKET_ERROR || listen(listener, 1) == SOCKET_ERROR) {
        emitLog(L"El puerto no está disponible: " + errorText(WSAGetLastError()));
        closesocket(listener);
        return false;
    }
    listener_.store(listener);
    if (listenIPv6_) {
        wchar_t text[INET6_ADDRSTRLEN]{};
        if (InetNtopW(AF_INET6, &v6.sin6_addr, text, INET6_ADDRSTRLEN)) {
            emitStatus(false, std::wstring(L"IPv6 para la Secundaria:\r\n") + text);
        }
    }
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
    sockaddr_storage peer{};
    int size = sizeof(peer);
    SOCKET accepted = accept(listener, reinterpret_cast<sockaddr*>(&peer), &size);
    if (accepted == INVALID_SOCKET) {
        closeListener();
    } else if (listenIPv6_ && (peer.ss_family != AF_INET6 ||
               !IN6_IS_ADDR_LINKLOCAL(&reinterpret_cast<const sockaddr_in6*>(&peer)->sin6_addr))) {
        closesocket(accepted);
        return INVALID_SOCKET;
    }
    return accepted;
}

SOCKET Network::connectToPrimary() {
    addrinfo hints{};
    hints.ai_family = address_.find(L':') == std::wstring::npos ? AF_INET : AF_INET6;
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
        if (current->ai_family == AF_INET6) {
            auto* remote = reinterpret_cast<sockaddr_in6*>(current->ai_addr);
            if (!IN6_IS_ADDR_LINKLOCAL(&remote->sin6_addr) && !IN6_IS_ADDR_LOOPBACK(&remote->sin6_addr)) {
                continue;
            }
            if (IN6_IS_ADDR_LINKLOCAL(&remote->sin6_addr) && !remote->sin6_scope_id) {
                sockaddr_in6 local{};
                if (!localLinkAddress(local)) {
                    continue;
                }
                remote->sin6_scope_id = local.sin6_scope_id;
            }
        }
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
    localScreen_ = localScreen();
    mouseOrder_ = {};
    const bool offerUdp = udp_.open(socket_.load(), primary_);
    if (!sendFrame(protocol::MessageType::Hello, protocol::makeHello(
            primary_, localScreen_, offerUdp ? protocol::UdpMouseFeature : 0))) {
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
        std::uint8_t features = 0;
        protocol::Screen screen;
        if (frame.type != protocol::MessageType::Hello || !protocol::parseHello(frame, remotePrimary, screen, &features) ||
            remotePrimary == primary_) {
            emitLog(L"El otro equipo usa una versión o un rol incompatible");
            return false;
        }
        if (!offerUdp || !(features & protocol::UdpMouseFeature)) {
            udp_.close();
        } else if (primary_) {
            if (!sendFrame(protocol::MessageType::MouseSession, udp_.sessionKey())) {
                return false;
            }
        } else {
            ReceiveResult setup = ReceiveResult::Timeout;
            while (setup == ReceiveResult::Timeout && !stopping() && GetTickCount64() < deadline) {
                setup = receiveFrame(frame);
            }
            if (setup != ReceiveResult::Frame || frame.type != protocol::MessageType::MouseSession ||
                !udp_.setSessionKey(frame.payload)) {
                return false;
            }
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
        udp_.probe(nowMicros());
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
        if (now - lastPing >= 1000) {
            queueFrame(protocol::MessageType::Ping, protocol::makeTimestamp(nowMicros()));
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
                // A large clipboard or directory listing is exceptional. Retain
                // the normal TCP buffer, not several MiB until the next session.
                if (receiveBuffer_.capacity() > 4 * protocol::MaxFileChunkBytes &&
                    receiveBuffer_.size() < protocol::MaxFileChunkBytes) {
                    std::vector<std::uint8_t>(receiveBuffer_).swap(receiveBuffer_);
                }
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
        const SOCKET datagram = connected_ ? udp_.socket() : INVALID_SOCKET;
        if (datagram != INVALID_SOCKET) {
            FD_SET(datagram, &readers);
        }
        timeval timeout{0, datagram == INVALID_SOCKET ? 500000L : 100000L};
        const int selected = select(0, &readers, nullptr, nullptr, &timeout);
        if (selected == 0) {
            return ReceiveResult::Timeout;
        }
        if (selected == SOCKET_ERROR) {
            return ReceiveResult::Closed;
        }
        if (datagram != INVALID_SOCKET && FD_ISSET(datagram, &readers)) {
            receiveDatagram();
            // Give TCP a turn even during continuous mouse movement.
            if (!FD_ISSET(socket, &readers)) {
                return ReceiveResult::Timeout;
            }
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

void Network::receiveDatagram() {
    const auto now = nowMicros();
    const bool wasActive = udp_.active(now);
    // After a burst, apply the newest eligible position once. Bound the drain
    // so TCP clicks still get a turn even with a continuously readable socket.
    std::optional<MousePosition> latest;
    for (int i = 0; i < 64; ++i) {
        const auto move = udp_.receive(now);
        if (!move) {
            break;
        }
        if (mouseOrder_.accept(*move)) {
            latest = move;
        }
    }
    if (latest) {
        emitPosition(*latest);
    }
    if (!wasActive && udp_.active(now)) {
        SetEvent(motionEvent_ ? motionEvent_ : queueEvent_);
    }
}

void Network::emitPosition(const MousePosition& position) {
    NetworkEvent event;
    event.kind = NetworkEventKind::MouseMove;
    event.screen = localScreen_;
    event.x = position.x;
    event.y = position.y;
    emit(std::move(event));
}

void Network::afterInput() {
    if (auto position = mouseOrder_.afterInput()) {
        emitPosition(*position);
    }
}

void Network::dispatch(protocol::Frame& frame) {
    NetworkEvent event;
    switch (frame.type) {
    case protocol::MessageType::Ping: {
        std::uint64_t timestamp = 0;
        if (protocol::parseTimestamp(frame, timestamp)) {
            // Echo the opaque timestamp. Only the sender needs to know its clock and units.
            queueFrame(protocol::MessageType::Pong, protocol::makeTimestamp(timestamp));
        }
        return;
    }
    case protocol::MessageType::Pong: {
        std::uint64_t timestamp = 0;
        if (!protocol::parseTimestamp(frame, timestamp)) {
            return;
        }
        if (timestamp & protocol::MotionProbe) {
            const auto sequence = timestamp & ~protocol::MotionProbe;
            std::lock_guard lock(queueMutex_);
            if (sequence > acknowledgedMoves_ && sequence <= sentMoves_ && sequence % MovesPerProbe == 0) {
                acknowledgedMoves_ = sequence;
                if (movePending_ || syncDueUs_) {
                    SetEvent(motionEvent_ ? motionEvent_ : queueEvent_);
                }
            }
            return;
        }
        const auto now = nowMicros();
        if (timestamp > now) {
            return;
        }
        event.kind = NetworkEventKind::Latency;
        event.latencyUs = now - timestamp;
        event.udpActive = udp_.active(now);
        event.udpRttUs = event.udpActive ? udp_.rttUs() : 0;
        event.udpPeakUs = udp_.peakUs;
        event.udpMissed = udp_.missedProbes;
        event.clipboardReceived = clipboardReceived_;
        event.fileBlocks = fileBlocks_;
        clipboardReceived_ = fileBlocks_ = 0;
        udp_.peakUs = 0;
        udp_.missedProbes = 0;
        {
            std::lock_guard lock(queueMutex_);
            event.queueDelayUs = maxQueueDelayUs_;
            maxQueueDelayUs_ = 0;
        }
        TCP_INFO_v0 info{};
        DWORD version = 0, size = 0;
        if (WSAIoctl(socket_.load(), SIO_TCP_INFO, &version, sizeof(version), &info, sizeof(info),
                     &size, nullptr, nullptr) == 0 && size >= sizeof(info)) {
            event.hasTcpInfo = true;
            event.tcpRttUs = info.RttUs;
            event.retransmittedBytes = info.BytesRetrans - previousRetransmitted_;
            previousRetransmitted_ = info.BytesRetrans;
        }
        emit(std::move(event));
        return;
    }
    case protocol::MessageType::Clipboard:
        if (protocol::validClipboard(frame)) {
            ++clipboardReceived_;
            event.kind = NetworkEventKind::Clipboard;
            event.bytes = std::move(frame.payload);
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
            ++clipboardReceived_;
            event.kind = NetworkEventKind::FileManifest;
            event.bytes = std::move(frame.payload);
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::FileData:
        if (frame.payload.size() >= 20 && frame.payload.size() <= protocol::MaxFileChunkBytes + 20) {
            ++fileBlocks_;
            event.kind = NetworkEventKind::FileData;
            event.bytes = std::move(frame.payload);
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::FileRequest:
        if (frame.payload.size() == 24) {
            ++fileBlocks_;
            event.kind = NetworkEventKind::FileRequest;
            event.bytes = std::move(frame.payload);
            emit(std::move(event));
        }
        return;
    case protocol::MessageType::FileCancel:
        if (frame.payload.size() == 8) {
            discardFileFrames(frame.payload);
            event.kind = NetworkEventKind::FileCancel;
            event.bytes = std::move(frame.payload);
            emit(std::move(event));
        }
        return;
    default:
        break;
    }

    if (!primary_) {
        switch (frame.type) {
        case protocol::MessageType::MousePosition: {
            MousePosition position;
            if (udp_.socket() != INVALID_SOCKET && position.decode(frame.payload) && mouseOrder_.accept(position)) {
                emitPosition(position);
            }
            break;
        }
        case protocol::MessageType::MouseMove:
            if (udp_.socket() == INVALID_SOCKET && protocol::parseMouseMove(frame, event.x, event.y)) {
                emitPosition(MousePosition{0, 0, event.x, event.y});
            }
            break;
        case protocol::MessageType::MouseButton:
            if (protocol::parseMouseButton(frame, event.button, event.down)) {
                event.kind = NetworkEventKind::MouseButton;
                emit(std::move(event));
                afterInput();
            }
            break;
        case protocol::MessageType::MouseWheel:
            if (protocol::parseMouseWheel(frame, event.delta, event.extended)) {
                event.kind = NetworkEventKind::MouseWheel;
                emit(std::move(event));
                afterInput();
            }
            break;
        case protocol::MessageType::Key:
            if (protocol::parseKey(frame, event.key, event.down, event.extended)) {
                event.kind = NetworkEventKind::Key;
                emit(std::move(event));
                afterInput();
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

std::vector<std::uint8_t> Network::takeMoveLocked() {
    movePending_ = false;
    syncDueUs_ = 0;
    if (udp_.socket() != INVALID_SOCKET) {
        return makePacket(protocol::MessageType::MousePosition, position_.encode());
    }
    return makePacket(protocol::MessageType::MouseMove, protocol::makeMouseMove(position_.x, position_.y));
}

void Network::queueFrame(protocol::MessageType type, const std::vector<std::uint8_t>& payload) {
    Outgoing packet{type, makePacket(type, payload), nowMicros()};
    {
        std::unique_lock lock(queueMutex_);
        if (type == protocol::MessageType::FileData) {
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
            // A discrete input freezes the preceding position and bypasses motion pacing.
            if (type == protocol::MessageType::MouseButton || type == protocol::MessageType::MouseWheel ||
                type == protocol::MessageType::Key) {
                if (movePending_ || syncDueUs_) {
                    const auto move = takeMoveLocked();
                    packet.bytes.insert(packet.bytes.begin(), move.begin(), move.end());
                }
                ++position_.epoch;
            }
            controlQueue_.push_back(std::move(packet));
        }
    }
    SetEvent(queueEvent_);
}

void Network::scheduleMoveLocked(Outgoing& packet, std::uint64_t& delayUs) {
    const auto now = nowMicros();
    const auto due = movePending_ ? nextMoveUs_ : syncDueUs_;
    if (now < due) {
        delayUs = due - now;
        return;
    }
    if (movePending_ && udp_.active(now) && udp_.sendMove(position_)) {
        movePending_ = false;
        nextMoveUs_ = now + MoveIntervalUs;
        // If the last datagram was lost, repair the final position once the mouse stops.
        syncDueUs_ = now + FinalPositionDelayUs;
        delayUs = syncDueUs_ - now;
        return;
    }
    if (sentMoves_ - acknowledgedMoves_ >= MaxUnconfirmedMoves) {
        return;
    }
    packet.type = udp_.socket() != INVALID_SOCKET ? protocol::MessageType::MousePosition
                                                  : protocol::MessageType::MouseMove;
    packet.bytes = takeMoveLocked();
    packet.enqueuedUs = now;
    nextMoveUs_ = now + MoveIntervalUs;
    if (++sentMoves_ % MovesPerProbe == 0) {
        const auto probe = makePacket(protocol::MessageType::Ping,
                                      protocol::makeTimestamp(protocol::MotionProbe | sentMoves_));
        packet.bytes.insert(packet.bytes.end(), probe.begin(), probe.end());
    }
}

void Network::motionLoop() {
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    while (!stopping_) {
        std::uint64_t delayUs = 0;
        {
            std::lock_guard lock(queueMutex_);
            if (!connected_) {
                break;
            }
            if (movePending_ || syncDueUs_) {
                Outgoing packet;
                scheduleMoveLocked(packet, delayUs);
                if (!packet.bytes.empty()) {
                    // TCP fallback and final positions stay ordered with clicks.
                    controlQueue_.push_back(std::move(packet));
                    SetEvent(queueEvent_);
                }
            }
        }
        waitForWork(motionEvent_, timer, delayUs);
    }
    if (timer) {
        CloseHandle(timer);
    }
}

void Network::sendLoop() {
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    while (!stopping_) {
        Outgoing packet;
        bool file = false;
        std::uint64_t delayUs = 0;
        {
            std::lock_guard lock(queueMutex_);
            if (connected_ && !controlQueue_.empty()) {
                packet = std::move(controlQueue_.front());
                controlQueue_.pop_front();
                maxQueueDelayUs_ = std::max(maxQueueDelayUs_, nowMicros() - packet.enqueuedUs);
            } else if (connected_ && !motionEvent_ && (movePending_ || syncDueUs_)) {
                scheduleMoveLocked(packet, delayUs);
            }
            if (connected_ && packet.bytes.empty() && !fileQueue_.empty()) {
                packet = std::move(fileQueue_.front());
                fileQueue_.pop_front();
                file = true;
            }
        }
        if (packet.bytes.empty()) {
            waitForWork(queueEvent_, timer, delayUs);
            continue;
        }
        if (file) {
            fileSpaceCondition_.notify_all();
        }
        if (!sendBytes(packet.bytes.data(), packet.bytes.size())) {
            clearOutgoing();
        }
    }
    if (timer) {
        CloseHandle(timer);
    }
}

void Network::clearOutgoing() {
    {
        std::lock_guard lock(queueMutex_);
        controlQueue_.clear();
        fileQueue_.clear();
        movePending_ = false;
        position_ = {};
        nextMoveUs_ = syncDueUs_ = 0;
        sentMoves_ = acknowledgedMoves_ = 0;
        maxQueueDelayUs_ = 0;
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
            // A partial frame cannot be resumed. Wake the reader so it can reconnect.
            shutdown(socket, SD_BOTH);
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
