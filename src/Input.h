#pragma once

#include "Network.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <set>
#include <thread>

#include <windows.h>

namespace lazo {

class Input {
public:
    using StateHandler = std::function<void(bool)>;

    Input(Network& network, StateHandler stateHandler);
    ~Input();

    bool start(bool secondaryRight, std::wstring& error);
    void stop();
    void requestReturn();
    bool remoteActive() const;

    static bool injectMouseMove(const protocol::Screen& screen, std::int32_t x, std::int32_t y);
    static bool injectMouseButton(std::uint8_t button, bool down);
    static bool injectMouseWheel(std::int32_t delta, bool horizontal);
    static bool injectKey(std::uint32_t key, bool down, bool extended);

private:
    void captureLoop(std::promise<std::wstring> ready);
    bool install(HWND window, std::wstring& error);
    void uninstall();
    void rawInput(HRAWINPUT input);
    void returnToLocal();
    static LRESULT CALLBACK mouseProcedure(int code, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK keyboardProcedure(int code, WPARAM wParam, LPARAM lParam);
    LRESULT mouseMessage(WPARAM message, const MSLLHOOKSTRUCT& data);
    LRESULT keyboardMessage(WPARAM message, const KBDLLHOOKSTRUCT& data);
    void enterRemote(POINT point);
    void releasePressedInputs();
    bool hotkeyPressed(std::uint32_t key, bool down) const;

    static thread_local Input* instance_;

    Network& network_;
    StateHandler stateHandler_;
    std::thread thread_;
    DWORD threadId_ = 0;
    HHOOK mouseHook_ = nullptr;
    HHOOK keyboardHook_ = nullptr;
    bool secondaryRight_ = true;
    std::atomic<bool> remote_{false};
    bool cursorHidden_ = false;
    POINT anchor_{};
    std::int32_t remoteX_ = 0;
    std::int32_t remoteY_ = 0;
    std::map<std::uint32_t, bool> pressedKeys_;
    std::set<std::uint8_t> pressedButtons_;
};

}
