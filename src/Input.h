#pragma once

#include "Network.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <set>

#include <windows.h>

namespace lazo {

class Input {
public:
    using StateHandler = std::function<void(bool)>;

    Input(Network& network, StateHandler stateHandler);
    ~Input();

    bool start(HWND window, bool secondaryRight, std::wstring& error);
    void stop();
    void rawInput(HRAWINPUT input);
    void returnToLocal();
    bool remoteActive() const;

    static bool injectMouseMove(const protocol::Screen& screen, std::int32_t x, std::int32_t y);
    static bool injectMouseButton(std::uint8_t button, bool down);
    static bool injectMouseWheel(std::int32_t delta, bool horizontal);
    static bool injectKey(std::uint32_t key, bool down, bool extended);

private:
    static LRESULT CALLBACK mouseProcedure(int code, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK keyboardProcedure(int code, WPARAM wParam, LPARAM lParam);
    LRESULT mouseMessage(WPARAM message, const MSLLHOOKSTRUCT& data);
    LRESULT keyboardMessage(WPARAM message, const KBDLLHOOKSTRUCT& data);
    void enterRemote(POINT point);
    void releasePressedInputs();
    bool hotkeyPressed(std::uint32_t key, bool down) const;

    static Input* instance_;

    Network& network_;
    StateHandler stateHandler_;
    HHOOK mouseHook_ = nullptr;
    HHOOK keyboardHook_ = nullptr;
    HWND rawWindow_ = nullptr;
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
