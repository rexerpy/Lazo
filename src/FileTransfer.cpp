#include "FileTransfer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>

#include <windows.h>
#include <shlobj.h>

namespace lazo {
namespace {

std::wstring wide(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::wstring lower(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(), [](wchar_t value) {
        return static_cast<wchar_t>(std::towlower(value));
    });
    return text;
}

bool safeComponent(const std::wstring& name) {
    if (name.empty() || name == L"." || name == L".." || name.back() == L' ' || name.back() == L'.') {
        return false;
    }
    for (wchar_t value : name) {
        if (value < 32 || std::wstring_view(L"<>:\\/|?*").find(value) != std::wstring_view::npos) {
            return false;
        }
    }
    const std::wstring base = lower(name.substr(0, name.find(L'.')));
    if (base == L"con" || base == L"prn" || base == L"aux" || base == L"nul" || base == L"conin$" || base == L"conout$") {
        return false;
    }
    return !(base.size() == 4 && (base.substr(0, 3) == L"com" || base.substr(0, 3) == L"lpt") && base[3] >= L'1' && base[3] <= L'9');
}

bool safeRelative(const std::wstring& relative) {
    const std::filesystem::path path(relative);
    if (relative.empty() || path.is_absolute() || path.has_root_path()) {
        return false;
    }
    for (const auto& component : path) {
        if (!safeComponent(component.wstring())) {
            return false;
        }
    }
    return true;
}

std::wstring sanitizedName(std::wstring name) {
    for (wchar_t& value : name) {
        if (value < 32 || std::wstring_view(L"<>:\\/|?*").find(value) != std::wstring_view::npos) {
            value = L'_';
        }
    }
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) {
        name.pop_back();
    }
    return safeComponent(name) ? name : L"Archivo";
}

std::wstring uniqueName(const std::filesystem::path& source, std::set<std::wstring>& used) {
    const std::filesystem::path original(sanitizedName(source.filename().wstring()));
    for (unsigned int index = 1;; ++index) {
        std::filesystem::path candidate = index == 1
            ? original
            : std::filesystem::path(original.stem().wstring() + L" (" + std::to_wstring(index) + L")" + original.extension().wstring());
        if (used.insert(lower(candidate.wstring())).second) {
            return candidate.wstring();
        }
    }
}

FORMATETC format(CLIPFORMAT value, DWORD tymed, LONG index = -1) {
    FORMATETC result{};
    result.cfFormat = value;
    result.dwAspect = DVASPECT_CONTENT;
    result.lindex = index;
    result.tymed = tymed;
    return result;
}

HRESULT globalMedium(const void* data, std::size_t size, STGMEDIUM* medium) {
    if (!medium) {
        return E_POINTER;
    }
    std::memset(medium, 0, sizeof(*medium));
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!memory) {
        return E_OUTOFMEMORY;
    }
    void* destination = GlobalLock(memory);
    if (!destination) {
        GlobalFree(memory);
        return E_OUTOFMEMORY;
    }
    std::memcpy(destination, data, size);
    GlobalUnlock(memory);
    medium->tymed = TYMED_HGLOBAL;
    medium->hGlobal = memory;
    return S_OK;
}

class EnumFormats final : public IEnumFORMATETC {
public:
    explicit EnumFormats(std::vector<FORMATETC> values, std::size_t position = 0)
        : values_(std::move(values)), position_(position) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) {
            return E_POINTER;
        }
        if (iid == IID_IUnknown || iid == IID_IEnumFORMATETC) {
            *object = static_cast<IEnumFORMATETC*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++references_;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = --references_;
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Next(ULONG count, FORMATETC* output, ULONG* fetched) override {
        if (!output || count == 0) {
            return E_INVALIDARG;
        }
        ULONG copied = 0;
        while (copied < count && position_ < values_.size()) {
            output[copied++] = values_[position_++];
        }
        if (fetched) {
            *fetched = copied;
        }
        return copied == count ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override {
        position_ = std::min(values_.size(), position_ + static_cast<std::size_t>(count));
        return position_ == values_.size() && count != 0 ? S_FALSE : S_OK;
    }

    HRESULT STDMETHODCALLTYPE Reset() override {
        position_ = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** output) override {
        if (!output) {
            return E_POINTER;
        }
        *output = new EnumFormats(values_, position_);
        return S_OK;
    }

private:
    std::atomic<ULONG> references_{1};
    std::vector<FORMATETC> values_;
    std::size_t position_;
};

class VirtualStream final : public IStream {
public:
    VirtualStream(std::weak_ptr<FileTransfer> manager, std::uint64_t id, std::uint32_t index,
                  std::uint64_t size, std::uint64_t position = 0)
        : manager_(std::move(manager)), id_(id), index_(index), size_(size), position_(position) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) {
            return E_POINTER;
        }
        if (iid == IID_IUnknown || iid == IID_ISequentialStream || iid == IID_IStream) {
            *object = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++references_;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = --references_;
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Read(void* output, ULONG bytes, ULONG* read) override {
        if (read) {
            *read = 0;
        }
        if (!output && bytes != 0) {
            return E_POINTER;
        }
        if (!bytes) {
            return S_OK;
        }
        if (position_ == size_) {
            return S_FALSE;
        }
        auto manager = manager_.lock();
        if (!manager || !manager->available(id_)) {
            return STG_E_READFAULT;
        }
        ULONG total = 0;
        auto* destination = static_cast<std::uint8_t*>(output);
        while (total < bytes && position_ < size_) {
            // A small shell Read should not imply a disk open and a network round trip.
            if (cursor_ == chunk_.size()) {
                const auto wanted = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(size_ - position_, protocol::MaxFileChunkBytes));
                if (!manager->requestChunk(id_, index_, position_, wanted, chunk_) || chunk_.size() != wanted) {
                    if (read) {
                        *read = total;
                    }
                    clearChunk();
                    return STG_E_READFAULT;
                }
                cursor_ = 0;
            }
            const auto count = std::min<ULONG>(bytes - total, static_cast<ULONG>(chunk_.size() - cursor_));
            std::memcpy(destination + total, chunk_.data() + cursor_, count);
            cursor_ += count;
            total += count;
            position_ += count;
        }
        if (position_ == size_) {
            clearChunk();
        }
        if (read) {
            *read = total;
        }
        return total == bytes ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override {
        return STG_E_CANTSAVE;
    }

    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* position) override {
        std::int64_t next = 0;
        switch (origin) {
        case STREAM_SEEK_SET:
            next = move.QuadPart;
            break;
        case STREAM_SEEK_CUR:
            next = static_cast<std::int64_t>(position_) + move.QuadPart;
            break;
        case STREAM_SEEK_END:
            next = static_cast<std::int64_t>(size_) + move.QuadPart;
            break;
        default:
            return STG_E_INVALIDPARAMETER;
        }
        if (next < 0 || static_cast<std::uint64_t>(next) > size_) {
            return STG_E_INVALIDFUNCTION;
        }
        if (static_cast<std::uint64_t>(next) != position_) {
            clearChunk();
            position_ = static_cast<std::uint64_t>(next);
        }
        if (position) {
            position->QuadPart = position_;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override {
        return STG_E_CANTSAVE;
    }

    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Commit(DWORD) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Revert() override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD) override {
        if (!stat) {
            return E_POINTER;
        }
        std::memset(stat, 0, sizeof(*stat));
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = size_;
        stat->grfMode = STGM_READ;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IStream** stream) override {
        if (!stream) {
            return E_POINTER;
        }
        *stream = new VirtualStream(manager_, id_, index_, size_, position_);
        return S_OK;
    }

private:
    void clearChunk() {
        std::vector<std::uint8_t>().swap(chunk_);
        cursor_ = 0;
    }

    std::atomic<ULONG> references_{1};
    std::weak_ptr<FileTransfer> manager_;
    std::vector<std::uint8_t> chunk_;
    std::size_t cursor_ = 0;
    std::uint64_t id_;
    std::uint32_t index_;
    std::uint64_t size_;
    std::uint64_t position_;
};

class VirtualDataObject final : public IDataObject {
public:
    VirtualDataObject(std::shared_ptr<FileTransfer> manager, std::uint64_t id, std::vector<FileTransfer::Entry> entries)
        : manager_(std::move(manager)), id_(id), entries_(std::move(entries)) {
        descriptorFormat_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW));
        contentsFormat_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
        dropEffectFormat_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) {
            return E_POINTER;
        }
        if (iid == IID_IUnknown || iid == IID_IDataObject) {
            *object = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++references_;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = --references_;
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* requested, STGMEDIUM* medium) override {
        if (!requested || !medium) {
            return E_POINTER;
        }
        if (requested->cfFormat == descriptorFormat_ && (requested->tymed & TYMED_HGLOBAL)) {
            const std::size_t size = offsetof(FILEGROUPDESCRIPTORW, fgd) + entries_.size() * sizeof(FILEDESCRIPTORW);
            HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size);
            if (!memory) {
                return E_OUTOFMEMORY;
            }
            auto* group = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(memory));
            if (!group) {
                GlobalFree(memory);
                return E_OUTOFMEMORY;
            }
            group->cItems = static_cast<UINT>(entries_.size());
            for (std::size_t index = 0; index < entries_.size(); ++index) {
                const auto& entry = entries_[index];
                FILEDESCRIPTORW& descriptor = group->fgd[index];
                descriptor.dwFlags = FD_ATTRIBUTES | FD_FILESIZE | FD_PROGRESSUI;
                descriptor.dwFileAttributes = entry.directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
                descriptor.nFileSizeLow = static_cast<DWORD>(entry.size & 0xffffffff);
                descriptor.nFileSizeHigh = static_cast<DWORD>(entry.size >> 32);
                wcsncpy_s(descriptor.cFileName, entry.relative.c_str(), _TRUNCATE);
            }
            GlobalUnlock(memory);
            std::memset(medium, 0, sizeof(*medium));
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = memory;
            return S_OK;
        }
        if (requested->cfFormat == contentsFormat_ && (requested->tymed & TYMED_ISTREAM) &&
            requested->lindex >= 0 && static_cast<std::size_t>(requested->lindex) < entries_.size()) {
            const auto& entry = entries_[requested->lindex];
            if (entry.directory) {
                return DV_E_TYMED;
            }
            std::memset(medium, 0, sizeof(*medium));
            medium->tymed = TYMED_ISTREAM;
            medium->pstm = new VirtualStream(manager_, id_, static_cast<std::uint32_t>(requested->lindex), entry.size);
            return S_OK;
        }
        if (requested->cfFormat == dropEffectFormat_ && (requested->tymed & TYMED_HGLOBAL)) {
            const DWORD effect = DROPEFFECT_COPY;
            return globalMedium(&effect, sizeof(effect), medium);
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* requested) override {
        if (!requested) {
            return E_POINTER;
        }
        if ((requested->cfFormat == descriptorFormat_ && (requested->tymed & TYMED_HGLOBAL)) ||
            (requested->cfFormat == dropEffectFormat_ && (requested->tymed & TYMED_HGLOBAL)) ||
            (requested->cfFormat == contentsFormat_ && (requested->tymed & TYMED_ISTREAM))) {
            return S_OK;
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* input, FORMATETC* output) override {
        if (!input || !output) {
            return E_POINTER;
        }
        *output = *input;
        return DATA_S_SAMEFORMATETC;
    }

    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** output) override {
        if (!output) {
            return E_POINTER;
        }
        if (direction != DATADIR_GET) {
            return E_NOTIMPL;
        }
        std::vector<FORMATETC> values{
            format(descriptorFormat_, TYMED_HGLOBAL),
            format(contentsFormat_, TYMED_ISTREAM),
            format(dropEffectFormat_, TYMED_HGLOBAL),
        };
        *output = new EnumFormats(std::move(values));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }

private:
    std::atomic<ULONG> references_{1};
    std::weak_ptr<FileTransfer> manager_;
    std::uint64_t id_;
    std::vector<FileTransfer::Entry> entries_;
    CLIPFORMAT descriptorFormat_ = 0;
    CLIPFORMAT contentsFormat_ = 0;
    CLIPFORMAT dropEffectFormat_ = 0;
};

}

FileTransfer::FileTransfer(std::shared_ptr<Network> network, EventHandler handler)
    : network_(std::move(network)), handler_(std::move(handler)),
      nextId_(GetTickCount64() ^ (static_cast<std::uint64_t>(GetCurrentProcessId()) << 32)) {
    offerWorker_ = std::thread(&FileTransfer::runOffers, this);
    requestWorker_ = std::thread(&FileTransfer::runRequests, this);
}

FileTransfer::~FileTransfer() {
    stop();
}

void FileTransfer::share(std::vector<std::wstring> paths) {
    if (paths.empty() || stopping_) {
        return;
    }
    {
        std::lock_guard lock(pendingMutex_);
        pending_.paths = std::move(paths);
        pending_.id = ++nextId_;
        pending_.generation = ++generation_;
    }
    pendingCondition_.notify_one();
    status(L"Preparando archivos");
}

void FileTransfer::discardLocal() {
    std::shared_ptr<Offer> old;
    {
        std::scoped_lock lock(pendingMutex_, offerMutex_);
        ++generation_;
        pending_ = {};
        old = std::move(offer_);
    }
    if (old) {
        dropRequests(old->id);
        network_->sendFileCancel(old->id);
    }
}

void FileTransfer::dropRequests(std::uint64_t id) {
    {
        std::lock_guard lock(requestMutex_);
        requests_.erase(std::remove_if(requests_.begin(), requests_.end(),
            [id](const Request& request) { return request.id == id; }), requests_.end());
        closeSource_ = true;
    }
    requestCondition_.notify_one();
}

bool FileTransfer::available(std::uint64_t id) const {
    return id != 0 && !stopping_ && remoteId_ == id && network_->connected();
}

bool FileTransfer::invalidateRemote(std::uint64_t id) {
    {
        std::lock_guard lock(responseMutex_);
        if (id == 0 || remoteId_ != id) {
            return false;
        }
        remoteId_ = 0;
        expectedId_ = 0;
        responseFailed_ = true;
        responseReady_ = false;
        std::vector<std::uint8_t>().swap(response_);
    }
    responseCondition_.notify_all();
    return true;
}

void FileTransfer::discardRemote(std::uint64_t id) {
    if (invalidateRemote(id)) {
        network_->sendFileCancel(id);
    }
}

void FileTransfer::stop() {
    if (stopping_.exchange(true)) {
        return;
    }
    {
        std::lock_guard lock(pendingMutex_);
        ++generation_;
        pending_ = {};
    }
    pendingCondition_.notify_one();
    {
        std::lock_guard lock(offerMutex_);
        offer_.reset();
    }
    {
        std::lock_guard lock(requestMutex_);
        requests_.clear();
    }
    requestCondition_.notify_one();
    {
        std::lock_guard lock(responseMutex_);
        responseFailed_ = true;
    }
    responseCondition_.notify_all();
    if (offerWorker_.joinable()) {
        offerWorker_.join();
    }
    if (requestWorker_.joinable()) {
        requestWorker_.join();
    }
}

void FileTransfer::runOffers() {
    while (!stopping_) {
        Pending pending;
        {
            std::unique_lock lock(pendingMutex_);
            pendingCondition_.wait(lock, [&] { return stopping_ || pending_.id != 0; });
            if (stopping_) {
                return;
            }
            pending = std::move(pending_);
            pending_ = Pending{};
        }
        sendOffer(pending);
    }
}

void FileTransfer::runRequests() {
    std::ifstream input;
    std::uint64_t openId = 0, nextOffset = 0;
    std::uint32_t openIndex = 0;
    while (!stopping_) {
        Request request;
        {
            std::unique_lock lock(requestMutex_);
            auto ready = [&] { return stopping_ || closeSource_ || !requests_.empty(); };
            if (input.is_open()) {
                // A cancelled paste may simply stop reading without notifying OLE.
                if (!requestCondition_.wait_for(lock, std::chrono::milliseconds(500), ready)) {
                    closeSource_ = true;
                }
            } else {
                requestCondition_.wait(lock, ready);
            }
            if (stopping_) {
                return;
            }
            if (closeSource_) {
                closeSource_ = false;
                lock.unlock();
                input = std::ifstream{};
                continue;
            }
            request = requests_.front();
            requests_.pop_front();
        }
        const auto offer = currentOffer();
        if (!offer || offer->id != request.id || request.index >= offer->entries.size()) {
            continue;
        }
        const Entry& entry = offer->entries[request.index];
        if (entry.directory || request.length == 0 || request.offset >= entry.size) {
            continue;
        }
        const std::size_t wanted = static_cast<std::size_t>(std::min<std::uint64_t>({
            request.length, protocol::MaxFileChunkBytes, entry.size - request.offset}));
        try {
            if (!input.is_open() || openId != request.id || openIndex != request.index) {
                input = std::ifstream(entry.source, std::ios::binary);
                openId = request.id;
                openIndex = request.index;
                nextOffset = 0;
            }
            if (nextOffset != request.offset) {
                input.seekg(static_cast<std::streamoff>(request.offset));
            }
            std::vector<std::uint8_t> bytes(wanted);
            input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(wanted));
            if (input.gcount() != static_cast<std::streamsize>(wanted)) {
                throw std::runtime_error("No se pudo leer el archivo");
            }
            nextOffset = request.offset + wanted;
            if (nextOffset == entry.size) {
                input = std::ifstream{};
            }
            if (stopping_ || currentOffer() != offer) {
                continue;
            }
            protocol::Writer header;
            header.u64(request.id);
            header.u32(request.index);
            header.u64(request.offset);
            auto packet = header.data();
            packet.insert(packet.end(), bytes.begin(), bytes.end());
            network_->sendFileData(packet);
        } catch (const std::exception& exception) {
            input = std::ifstream{};
            log(L"No se pudo leer el archivo: " + wide(exception.what()));
            network_->sendFileCancel(request.id);
        }
    }
}

bool FileTransfer::sendOffer(const Pending& pending) {
    try {
        auto offer = std::make_shared<Offer>();
        offer->id = pending.id;
        std::uint64_t total = 0;
        if (!collect(pending.paths, pending.generation, offer->entries, total)) {
            if (!cancelled(pending.generation)) {
                throw std::runtime_error("No hay archivos para compartir");
            }
            return false;
        }
        if (offer->entries.size() > 100000) {
            throw std::runtime_error("La selección contiene demasiados elementos");
        }
        protocol::Writer manifest;
        manifest.u64(offer->id);
        manifest.u32(static_cast<std::uint32_t>(offer->entries.size()));
        for (const Entry& entry : offer->entries) {
            const std::uint32_t pathBytes = static_cast<std::uint32_t>(entry.relative.size() * sizeof(wchar_t));
            manifest.u8(entry.directory ? 0 : 1);
            manifest.u32(pathBytes);
            manifest.bytes(entry.relative.data(), pathBytes);
            manifest.u64(entry.size);
        }
        if (manifest.data().size() > protocol::MaxManifestBytes || cancelled(pending.generation)) {
            return false;
        }
        std::uint64_t previous = 0;
        {
            std::lock_guard lock(offerMutex_);
            if (cancelled(pending.generation)) {
                return false;
            }
            if (offer_) {
                previous = offer_->id;
            }
            offer_ = offer;
            network_->sendFileManifest(manifest.data());
        }
        if (previous != 0) {
            dropRequests(previous);
            network_->sendFileCancel(previous);
        }
        status(L"Archivos listos para pegar en la otra PC", 100);
        return true;
    } catch (const std::exception& exception) {
        log(L"No se pudo compartir: " + wide(exception.what()));
        status(L"No se pudo compartir");
        return false;
    }
}

bool FileTransfer::collect(const std::vector<std::wstring>& paths, std::uint64_t generation,
                           std::vector<Entry>& entries, std::uint64_t& total) {
    std::set<std::wstring> used;
    for (const std::wstring& value : paths) {
        if (cancelled(generation)) {
            return false;
        }
        const std::filesystem::path source(value);
        if (!collectEntry(source, uniqueName(source, used), generation, entries, total)) {
            if (cancelled(generation)) {
                return false;
            }
            throw std::runtime_error("Revisa rutas, permisos y enlaces");
        }
    }
    return !entries.empty();
}

bool FileTransfer::collectEntry(const std::filesystem::path& source, const std::wstring& relative,
                                std::uint64_t generation, std::vector<Entry>& entries, std::uint64_t& total) {
    if (cancelled(generation) || entries.size() >= 100000) {
        return false;
    }
    std::error_code error;
    const auto status = std::filesystem::symlink_status(source, error);
    if (error || std::filesystem::is_symlink(status)) {
        return false;
    }
    Entry entry;
    entry.source = source;
    entry.relative = relative;
    if (std::filesystem::is_directory(status)) {
        entry.directory = true;
        entries.push_back(entry);
        std::filesystem::directory_iterator iterator(source, error);
        const std::filesystem::directory_iterator end;
        if (error) {
            return false;
        }
        for (; iterator != end; iterator.increment(error)) {
            if (error || !collectEntry(iterator->path(), relative + L"\\" + iterator->path().filename().wstring(),
                                       generation, entries, total)) {
                return false;
            }
        }
        return true;
    }
    if (!std::filesystem::is_regular_file(status)) {
        return false;
    }
    entry.size = std::filesystem::file_size(source, error);
    if (error || entry.size > std::numeric_limits<std::uint64_t>::max() - total) {
        return false;
    }
    total += entry.size;
    entries.push_back(entry);
    return true;
}

void FileTransfer::handle(const NetworkEvent& event) {
    switch (event.kind) {
    case NetworkEventKind::Status:
        if (!event.connected) {
            discardLocal();
            invalidateRemote(remoteId_.load());
        }
        break;
    case NetworkEventKind::FileManifest:
        receiveManifest(event.bytes);
        break;
    case NetworkEventKind::FileData:
        receiveData(event.bytes);
        break;
    case NetworkEventKind::FileRequest:
        receiveRequest(event.bytes);
        break;
    case NetworkEventKind::FileCancel: {
        protocol::Frame frame;
        frame.payload = event.bytes;
        std::uint64_t id = 0;
        if (protocol::parseTimestamp(frame, id)) {
            cancel(id);
        }
        break;
    }
    default:
        break;
    }
}

void FileTransfer::receiveManifest(const std::vector<std::uint8_t>& bytes) {
    protocol::Reader reader(bytes);
    std::uint64_t id = 0;
    std::uint32_t count = 0;
    std::uint64_t total = 0;
    std::vector<Entry> entries;
    std::set<std::wstring> unique;
    if (!reader.u64(id) || !id || !reader.u32(count) || count == 0 || count > 100000) {
        return;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        std::uint8_t type = 0;
        std::uint32_t pathBytes = 0;
        const std::uint8_t* pathData = nullptr;
        Entry entry;
        if (!reader.u8(type) || !reader.u32(pathBytes) || type > 1 || pathBytes == 0 ||
            pathBytes % 2 != 0 || pathBytes > 65536 || !reader.take(pathBytes, pathData) || !reader.u64(entry.size)) {
            return;
        }
        entry.relative.assign(reinterpret_cast<const wchar_t*>(pathData), pathBytes / sizeof(wchar_t));
        entry.directory = type == 0;
        if (!safeRelative(entry.relative) || (entry.directory && entry.size != 0) ||
            !unique.insert(lower(entry.relative)).second || entry.size > std::numeric_limits<std::uint64_t>::max() - total) {
            return;
        }
        total += entry.size;
        entries.push_back(std::move(entry));
    }
    if (!reader.done()) {
        return;
    }
    if (remoteId_ == id || stopping_) {
        return;
    }
    discardRemote(remoteId_.load());
    remoteId_ = id;
    FileEvent event;
    event.kind = FileEventKind::Files;
    event.text = L"Listo para pegar";
    event.progress = 100;
    event.id = id;
    event.object = createDataObject(id, std::move(entries));
    emit(std::move(event));
    status(L"Listo para pegar", 100);
}

void FileTransfer::receiveData(const std::vector<std::uint8_t>& bytes) {
    protocol::Reader reader(bytes);
    std::uint64_t id = 0;
    std::uint64_t offset = 0;
    std::uint32_t index = 0;
    const std::uint8_t* data = nullptr;
    const std::size_t size = bytes.size() - 20;
    if (!reader.u64(id) || !reader.u32(index) || !reader.u64(offset) || !reader.take(size, data) || !reader.done()) {
        return;
    }
    {
        std::lock_guard lock(responseMutex_);
        if (id && id == expectedId_ && index == expectedIndex_ && offset == expectedOffset_ && !responseReady_) {
            response_.assign(data, data + size);
            responseReady_ = true;
        }
    }
    responseCondition_.notify_all();
}

void FileTransfer::receiveRequest(const std::vector<std::uint8_t>& bytes) {
    protocol::Reader reader(bytes);
    Request request;
    if (!reader.u64(request.id) || !reader.u32(request.index) || !reader.u64(request.offset) ||
        !reader.u32(request.length) || !reader.done() || request.length == 0 ||
        request.length > protocol::MaxFileChunkBytes) {
        return;
    }
    {
        std::lock_guard lock(requestMutex_);
        if (requests_.size() >= 1024) {
            return;
        }
        requests_.push_back(request);
    }
    requestCondition_.notify_one();
}

void FileTransfer::cancel(std::uint64_t id) {
    bool local = false;
    {
        std::lock_guard lock(offerMutex_);
        if (offer_ && offer_->id == id) {
            offer_.reset();
            local = true;
        }
    }
    if (local) {
        dropRequests(id);
        status(L"Sin transferencia activa");
    }
    if (invalidateRemote(id)) {
        FileEvent event;
        event.kind = FileEventKind::Expired;
        event.id = id;
        emit(std::move(event));
    }
}

std::shared_ptr<FileTransfer::Offer> FileTransfer::currentOffer() {
    std::lock_guard lock(offerMutex_);
    return offer_;
}

std::shared_ptr<IDataObject> FileTransfer::createDataObject(std::uint64_t id, std::vector<Entry> entries) {
    return std::shared_ptr<IDataObject>(new VirtualDataObject(shared_from_this(), id, std::move(entries)), [](IDataObject* object) {
        object->Release();
    });
}

bool FileTransfer::requestChunk(std::uint64_t id, std::uint32_t index, std::uint64_t offset,
                                std::uint32_t length, std::vector<std::uint8_t>& data) {
    if (stopping_ || length == 0 || length > protocol::MaxFileChunkBytes) {
        return false;
    }
    std::unique_lock chunkLock(chunkMutex_);
    std::unique_lock responseLock(responseMutex_);
    if (!available(id)) {
        return false;
    }
    expectedId_ = id;
    expectedIndex_ = index;
    expectedOffset_ = offset;
    response_.clear();
    responseReady_ = false;
    responseFailed_ = false;
    network_->sendFileRequest(id, index, offset, length);
    const bool completed = responseCondition_.wait_for(responseLock, std::chrono::seconds(20), [&] {
        return responseReady_ || responseFailed_ || stopping_ || remoteId_ != id;
    });
    if (completed && responseReady_ && !responseFailed_ && response_.size() <= length) {
        data = std::move(response_);
        expectedId_ = 0;
        return true;
    }
    expectedId_ = 0;
    responseReady_ = false;
    return false;
}

void FileTransfer::emit(FileEvent event) {
    if (handler_) {
        handler_(std::move(event));
    }
}

void FileTransfer::status(const std::wstring& text, int progress) {
    FileEvent event;
    event.kind = FileEventKind::Status;
    event.text = text;
    event.progress = progress;
    emit(std::move(event));
}

void FileTransfer::log(const std::wstring& text) {
    FileEvent event;
    event.kind = FileEventKind::Log;
    event.text = text;
    emit(std::move(event));
}

bool FileTransfer::cancelled(std::uint64_t generation) const {
    return stopping_ || generation_ != generation;
}

}
