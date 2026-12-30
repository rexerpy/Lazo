#pragma once

#include "Network.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <objidl.h>

namespace lazo {

enum class FileEventKind {
    Status,
    Files,
    Expired,
    Log,
};

struct FileEvent {
    FileEventKind kind = FileEventKind::Status;
    std::wstring text;
    std::shared_ptr<IDataObject> object;
    std::uint64_t id = 0;
    int progress = 0;
};

class FileTransfer : public std::enable_shared_from_this<FileTransfer> {
public:
    using EventHandler = std::function<void(FileEvent)>;

    struct Entry {
        std::filesystem::path source;
        std::wstring relative;
        bool directory = false;
        std::uint64_t size = 0;
    };

    FileTransfer(std::shared_ptr<Network> network, EventHandler handler);
    ~FileTransfer();

    void share(std::vector<std::wstring> paths);
    void discardLocal();
    void discardRemote(std::uint64_t id);
    bool available(std::uint64_t id) const;
    void handle(const NetworkEvent& event);
    bool requestChunk(std::uint64_t id, std::uint32_t index, std::uint64_t offset,
                      std::uint32_t length, std::vector<std::uint8_t>& data);
    void stop();

private:
    struct Pending {
        std::vector<std::wstring> paths;
        std::uint64_t id = 0;
        std::uint64_t generation = 0;
    };

    struct Offer {
        std::uint64_t id = 0;
        std::vector<Entry> entries;
    };

    struct Request {
        std::uint64_t id = 0;
        std::uint32_t index = 0;
        std::uint64_t offset = 0;
        std::uint32_t length = 0;
    };

    void runOffers();
    void runRequests();
    bool sendOffer(const Pending& pending);
    bool collect(const std::vector<std::wstring>& paths, std::uint64_t generation,
                 std::vector<Entry>& entries, std::uint64_t& total);
    bool collectEntry(const std::filesystem::path& source, const std::wstring& relative, std::uint64_t generation,
                      std::vector<Entry>& entries, std::uint64_t& total);
    void receiveManifest(const std::vector<std::uint8_t>& bytes);
    void receiveData(const std::vector<std::uint8_t>& bytes);
    void receiveRequest(const std::vector<std::uint8_t>& bytes);
    void cancel(std::uint64_t id);
    std::shared_ptr<Offer> currentOffer();
    std::shared_ptr<IDataObject> createDataObject(std::uint64_t id, std::vector<Entry> entries);
    void dropRequests(std::uint64_t id);
    bool invalidateRemote(std::uint64_t id);
    void emit(FileEvent event);
    void status(const std::wstring& text, int progress = 0);
    void log(const std::wstring& text);
    bool cancelled(std::uint64_t generation) const;

    std::shared_ptr<Network> network_;
    EventHandler handler_;
    std::thread offerWorker_;
    std::thread requestWorker_;
    std::mutex pendingMutex_;
    std::condition_variable pendingCondition_;
    Pending pending_;
    std::mutex requestMutex_;
    std::condition_variable requestCondition_;
    std::deque<Request> requests_;
    bool closeSource_ = false;
    std::mutex offerMutex_;
    std::shared_ptr<Offer> offer_;
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<std::uint64_t> nextId_;
    std::atomic<std::uint64_t> remoteId_{0};

    std::mutex chunkMutex_;
    std::mutex responseMutex_;
    std::condition_variable responseCondition_;
    std::uint64_t expectedId_ = 0;
    std::uint32_t expectedIndex_ = 0;
    std::uint64_t expectedOffset_ = 0;
    std::vector<std::uint8_t> response_;
    bool responseReady_ = false;
    bool responseFailed_ = false;
};

}
