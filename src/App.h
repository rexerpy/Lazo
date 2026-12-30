#pragma once

#include "Clipboard.h"
#include "Config.h"
#include "FileTransfer.h"
#include "Input.h"
#include "Network.h"
#include "RemoteInput.h"

#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

#include <windows.h>
#include <shellapi.h>

namespace lazo {

class App {
public:
    explicit App(HINSTANCE instance);
    ~App();

    int run(int showCommand);

private:
    struct WindowEvent {
        NetworkEvent event;
        RemoteInput::Metrics input;
        SYSTEMTIME time{};
        std::chrono::steady_clock::time_point received{};
    };

    static LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void createControls();
    void createFonts();
    void updateControls();
    void updateStatus(const std::wstring& text);
    void appendLog(const std::wstring& text);
    void startSession();
    void stopSession();
    void shutdown();
    void onNetwork(NetworkEvent event);
    void onFile(FileEvent event);
    void handleNetwork(const WindowEvent& pending);
    void updateLatency(const WindowEvent& pending);
    void saveLatencyReport();
    void handleFile(const FileEvent& event);
    void showTrayMenu();
    void addTrayIcon();
    void setRemoteState(bool active);
    int px(int value) const;
    HFONT font(int kind) const;
    void drawButton(const DRAWITEMSTRUCT& item);
    void paint();

    HINSTANCE instance_;
    HWND window_ = nullptr;
    Config config_;
    std::shared_ptr<Network> network_;
    std::unique_ptr<Input> input_;
    std::unique_ptr<RemoteInput> remoteInput_;
    std::unique_ptr<Clipboard> clipboard_;
    std::shared_ptr<FileTransfer> files_;
    bool running_ = false;
    bool connected_ = false;
    bool remote_ = false;
    bool trayNoticeShown_ = false;
    bool inputErrorLogged_ = false;
    UINT dpi_ = 96;
    std::wstring statusText_ = L"Listo para iniciar";
    std::wstring fileText_ = L"Sin transferencia activa";
    std::wstring latencyText_ = L"Ping: —";
    std::deque<std::uint64_t> latencySamples_;
    std::deque<std::string> latencyReport_;
    std::mutex networkEventsMutex_;
    std::deque<WindowEvent> networkEvents_;
    std::deque<FileEvent> fileEvents_;
    std::deque<std::wstring> logs_;

    HWND headerStatus_ = nullptr;
    HWND headerTitle_ = nullptr;
    HWND headerSubtitle_ = nullptr;
    HWND primaryButton_ = nullptr;
    HWND secondaryButton_ = nullptr;
    HWND leftButton_ = nullptr;
    HWND rightButton_ = nullptr;
    HWND locationLabel_ = nullptr;
    HWND ipv6Check_ = nullptr;
    HWND addressEdit_ = nullptr;
    HWND portEdit_ = nullptr;
    HWND startButton_ = nullptr;
    HWND statusLabel_ = nullptr;
    HWND fileLabel_ = nullptr;
    HWND progress_ = nullptr;
    HWND controlLabel_ = nullptr;
    HWND latencyLabel_ = nullptr;
    HWND logList_ = nullptr;
    HFONT fonts_[5]{};
    HBRUSH navyBrush_ = nullptr;
    HBRUSH mintBrush_ = nullptr;
    NOTIFYICONDATAW tray_{};
};

}
