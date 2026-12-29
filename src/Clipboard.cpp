#include "Clipboard.h"

#include <cstring>

#include <shellapi.h>
#include <shlobj.h>

namespace lazo {

Clipboard::Clipboard(Network& network, bool captureLocal, FilesHandler filesHandler, LogHandler logHandler)
    : network_(network), captureLocal_(captureLocal), filesHandler_(std::move(filesHandler)), logHandler_(std::move(logHandler)) {}

Clipboard::~Clipboard() {
    detach();
}

void Clipboard::attach(HWND window) {
    window_ = window;
    AddClipboardFormatListener(window_);
}

void Clipboard::detach() {
    clearObject();
    if (window_) {
        RemoveClipboardFormatListener(window_);
        window_ = nullptr;
    }
}

void Clipboard::localChange() {
    if (!captureLocal_) {
        return;
    }
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence == ignoredSequence_ || !network_.connected()) {
        return;
    }
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        auto paths = readFiles();
        if (!paths.empty()) {
            lastText_.clear();
            filesHandler_(std::move(paths));
        }
        return;
    }
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        return;
    }
    std::wstring text = readText();
    if (text.size() * sizeof(wchar_t) > protocol::MaxClipboardBytes) {
        logHandler_(L"El texto supera el límite de 2 MB");
        return;
    }
    if (text != lastText_) {
        lastText_ = text;
        network_.sendClipboard(text);
    }
}

void Clipboard::remoteText(const std::vector<std::uint8_t>& bytes) {
    const std::wstring text = bytes.empty() ? std::wstring{} : std::wstring(
        reinterpret_cast<const wchar_t*>(bytes.data()), bytes.size() / sizeof(wchar_t));
    if (text == lastText_) {
        return;
    }
    applyText(text);
}

void Clipboard::remoteFiles(std::shared_ptr<IDataObject> object) {
    if (object) {
        applyFiles(std::move(object));
    }
}

bool Clipboard::open() const {
    for (int attempt = 0; attempt != 10; ++attempt) {
        if (OpenClipboard(window_)) {
            return true;
        }
        Sleep(20);
    }
    return false;
}

std::wstring Clipboard::readText() {
    std::wstring result;
    if (!open()) {
        logHandler_(L"Portapapeles ocupado. Vuelve a copiar");
        return result;
    }
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (handle) {
        const auto* text = static_cast<const wchar_t*>(GlobalLock(handle));
        if (text) {
            result = text;
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return result;
}

std::vector<std::wstring> Clipboard::readFiles() {
    std::vector<std::wstring> paths;
    if (!open()) {
        logHandler_(L"Portapapeles ocupado. Vuelve a copiar");
        return paths;
    }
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
    CloseClipboard();
    return paths;
}

void Clipboard::applyText(const std::wstring& text) {
    clearObject();
    if (!open()) {
        logHandler_(L"Windows rechazó el texto del portapapeles");
        return;
    }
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
                lastText_ = text;
            }
        }
    }
    if (memory) {
        GlobalFree(memory);
    }
    CloseClipboard();
    ignoredSequence_ = GetClipboardSequenceNumber();
}

void Clipboard::applyFiles(std::shared_ptr<IDataObject> object) {
    clearObject();
    const HRESULT result = OleSetClipboard(object.get());
    if (FAILED(result)) {
        logHandler_(L"Windows rechazó los archivos del portapapeles");
        return;
    }
    appliedObject_ = std::move(object);
    lastText_.clear();
    ignoredSequence_ = GetClipboardSequenceNumber();
}

void Clipboard::clearObject() {
    if (!appliedObject_) {
        return;
    }
    if (OleIsCurrentClipboard(appliedObject_.get()) == S_OK) {
        OleSetClipboard(nullptr);
    }
    appliedObject_.reset();
}

}
