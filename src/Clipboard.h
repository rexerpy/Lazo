#pragma once

#include "Network.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <windows.h>
#include <objidl.h>
#include <ole2.h>

namespace lazo {

class FileTransfer;

class Clipboard {
public:
    static constexpr UINT_PTR RetryTimer = 1;

    using LogHandler = std::function<void(const std::wstring&)>;

    Clipboard(Network& network, FileTransfer& files, bool captureLocal, LogHandler logHandler);
    ~Clipboard();

    void attach(HWND window);
    void detach();
    void localChange();
    void retry();
    void remoteText(const std::vector<std::uint8_t>& bytes);
    bool remoteFiles(std::uint64_t id, std::shared_ptr<IDataObject> object);
    void expire(std::uint64_t id);
    void disconnected();

private:
    void processChange();
    void cancelRetry();
    std::optional<std::wstring> readText();
    std::vector<std::wstring> readFiles();
    void applyText(const std::wstring& text);
    void clearObject();

    Network& network_;
    FileTransfer& files_;
    bool captureLocal_;
    LogHandler logHandler_;
    HWND window_ = nullptr;
    DWORD ignoredSequence_ = 0;
    DWORD retrySequence_ = 0;
    int attempts_ = 0;
    std::optional<std::wstring> pendingText_;
    std::optional<std::size_t> lastTextHash_;
    std::uint64_t appliedId_ = 0;
    std::shared_ptr<IDataObject> appliedObject_;
};

}
