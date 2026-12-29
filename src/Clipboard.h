#pragma once

#include "Network.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>
#include <objidl.h>
#include <ole2.h>

namespace lazo {

class Clipboard {
public:
    using FilesHandler = std::function<void(std::vector<std::wstring>)>;
    using LogHandler = std::function<void(const std::wstring&)>;

    Clipboard(Network& network, bool captureLocal, FilesHandler filesHandler, LogHandler logHandler);
    ~Clipboard();

    void attach(HWND window);
    void detach();
    void localChange();
    void remoteText(const std::vector<std::uint8_t>& bytes);
    void remoteFiles(std::shared_ptr<IDataObject> object);

private:
    bool open() const;
    std::wstring readText();
    std::vector<std::wstring> readFiles();
    void applyText(const std::wstring& text);
    void applyFiles(std::shared_ptr<IDataObject> object);
    void clearObject();

    Network& network_;
    bool captureLocal_;
    FilesHandler filesHandler_;
    LogHandler logHandler_;
    HWND window_ = nullptr;
    DWORD ignoredSequence_ = 0;
    std::wstring lastText_;
    std::shared_ptr<IDataObject> appliedObject_;
};

}
