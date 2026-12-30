#include "Clipboard.h"
#include "FileTransfer.h"

#include <algorithm>
#include <cstring>
#include <cwchar>

#include <shellapi.h>
#include <shlobj.h>

namespace lazo {

Clipboard::Clipboard(Network& network, FileTransfer& files, bool captureLocal, LogHandler logHandler)
    : network_(network), files_(files), captureLocal_(captureLocal), logHandler_(std::move(logHandler)) {}

Clipboard::~Clipboard() {
    detach();
}

void Clipboard::attach(HWND window) {
    window_ = window;
    AddClipboardFormatListener(window_);
}

void Clipboard::detach() {
    cancelRetry();
    clearObject();
    if (window_) {
        RemoveClipboardFormatListener(window_);
        window_ = nullptr;
    }
}

void Clipboard::localChange() {
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence == ignoredSequence_ || !network_.connected() || (attempts_ && sequence == retrySequence_)) {
        return;
    }
    // Rendering an OLE format can bump the sequence while our virtual files
    // are still current. Don't re-offer them or cancel their active stream.
    if (appliedObject_) {
        const HRESULT current = OleIsCurrentClipboard(appliedObject_.get());
        if (current != S_FALSE) {
            return;
        }
        clearObject();
    }
    cancelRetry();
    if (captureLocal_ && GetClipboardOwner() != window_) {
        processChange();
    }
}

void Clipboard::processChange() {
    const bool files = !pendingText_ && IsClipboardFormatAvailable(CF_HDROP);
    if (!pendingText_ && !files && !IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        files_.discardLocal();
        lastTextHash_.reset();
        ignoredSequence_ = GetClipboardSequenceNumber();
        cancelRetry();
        return;
    }
    // Let the window continue processing messages while the clipboard is busy.
    if (!OpenClipboard(window_)) {
        retrySequence_ = GetClipboardSequenceNumber();
        if (++attempts_ < 10 && SetTimer(window_, RetryTimer, 20, nullptr)) {
            return;
        }
        cancelRetry();
        logHandler_(L"Portapapeles ocupado. Vuelve a copiar");
        return;
    }
    attempts_ = 0;
    if (pendingText_) {
        applyText(*pendingText_);
        pendingText_.reset();
        ignoredSequence_ = GetClipboardSequenceNumber();
        CloseClipboard();
        return;
    }
    if (files) {
        auto paths = readFiles();
        ignoredSequence_ = GetClipboardSequenceNumber();
        CloseClipboard();
        lastTextHash_.reset();
        if (!paths.empty()) {
            files_.share(std::move(paths));
        } else {
            files_.discardLocal();
        }
        return;
    }
    const auto text = readText();
    ignoredSequence_ = GetClipboardSequenceNumber();
    CloseClipboard();
    files_.discardLocal();
    if (!text) {
        lastTextHash_.reset();
        logHandler_(L"No se pudo leer el texto o supera el límite de 2 MB");
        return;
    }
    const auto hash = std::hash<std::wstring>{}(*text);
    if (hash != lastTextHash_) {
        lastTextHash_ = hash;
        network_.sendClipboard(*text);
    }
}

void Clipboard::remoteText(const std::vector<std::uint8_t>& bytes) {
    cancelRetry();
    std::wstring text = bytes.empty() ? std::wstring{} : std::wstring(
        reinterpret_cast<const wchar_t*>(bytes.data()), bytes.size() / sizeof(wchar_t));
    if (std::hash<std::wstring>{}(text) == lastTextHash_ && ignoredSequence_ == GetClipboardSequenceNumber()) {
        return;
    }
    files_.discardLocal();
    clearObject();
    pendingText_ = std::move(text);
    processChange();
}

void Clipboard::expire(std::uint64_t id) {
    if (id && id == appliedId_) {
        clearObject();
    }
}

void Clipboard::disconnected() {
    cancelRetry();
    clearObject();
    lastTextHash_.reset();
}

void Clipboard::retry() {
    if (!attempts_) {
        return;
    }
    if (!network_.connected() || GetClipboardSequenceNumber() != retrySequence_) {
        cancelRetry();
        return;
    }
    KillTimer(window_, RetryTimer);
    processChange();
}

void Clipboard::cancelRetry() {
    if (attempts_) {
        KillTimer(window_, RetryTimer);
        attempts_ = 0;
    }
    pendingText_.reset();
}

std::optional<std::wstring> Clipboard::readText() {
    std::optional<std::wstring> result;
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (handle) {
        const auto limit = std::min<std::size_t>(GlobalSize(handle) / sizeof(wchar_t),
                                                protocol::MaxClipboardBytes / sizeof(wchar_t) + 1);
        const auto* text = static_cast<const wchar_t*>(GlobalLock(handle));
        if (text) {
            if (const wchar_t* end = std::wmemchr(text, L'\0', limit)) {
                result.emplace(text, end);
            }
            GlobalUnlock(handle);
        }
    }
    return result;
}

std::vector<std::wstring> Clipboard::readFiles() {
    std::vector<std::wstring> paths;
    HANDLE handle = GetClipboardData(CF_HDROP);
    if (handle) {
        const auto* drop = static_cast<DROPFILES*>(GlobalLock(handle));
        if (drop && drop->fWide) {
            const UINT count = DragQueryFileW(reinterpret_cast<HDROP>(handle), 0xffffffff, nullptr, 0);
            for (UINT index = 0; index < count; ++index) {
                const UINT length = DragQueryFileW(reinterpret_cast<HDROP>(handle), index, nullptr, 0);
                std::wstring path(length + 1, L'\0');
                DragQueryFileW(reinterpret_cast<HDROP>(handle), index, path.data(), length + 1);
                path.resize(length);
                paths.push_back(std::move(path));
            }
        }
        GlobalUnlock(handle);
    }
    return paths;
}

void Clipboard::applyText(const std::wstring& text) {
    EmptyClipboard();
    const std::size_t size = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (memory) {
        void* destination = GlobalLock(memory);
        if (destination) {
            std::memcpy(destination, text.c_str(), size);
            GlobalUnlock(memory);
            if (SetClipboardData(CF_UNICODETEXT, memory)) {
                memory = nullptr;
                lastTextHash_ = std::hash<std::wstring>{}(text);
            }
        }
    }
    if (memory) {
        GlobalFree(memory);
    }
}

bool Clipboard::remoteFiles(std::uint64_t id, std::shared_ptr<IDataObject> object) {
    if (!object || !files_.available(id)) {
        return false;
    }
    cancelRetry();
    files_.discardLocal();
    clearObject();
    const HRESULT result = OleSetClipboard(object.get());
    if (FAILED(result)) {
        files_.discardRemote(id);
        logHandler_(L"Windows rechazó los archivos del portapapeles");
        return false;
    }
    appliedId_ = id;
    appliedObject_ = std::move(object);
    lastTextHash_.reset();
    ignoredSequence_ = GetClipboardSequenceNumber();
    return true;
}

void Clipboard::clearObject() {
    if (!appliedObject_) {
        return;
    }
    auto object = std::move(appliedObject_);
    const auto id = appliedId_;
    appliedId_ = 0;
    if (OleIsCurrentClipboard(object.get()) == S_OK) {
        OleSetClipboard(nullptr);
        ignoredSequence_ = GetClipboardSequenceNumber();
    }
    files_.discardRemote(id);
}

}
