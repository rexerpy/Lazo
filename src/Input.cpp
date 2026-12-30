#include "Input.h"

#include <algorithm>

namespace lazo {
namespace {

constexpr UINT ReturnMessage = WM_APP + 1;

}

thread_local Input* Input::instance_ = nullptr;

Input::Input(Network& network, StateHandler stateHandler)
    : network_(network), stateHandler_(std::move(stateHandler)) {}

Input::~Input() {
    stop();
}

bool Input::start(bool secondaryRight, std::wstring& error) {
    if (thread_.joinable()) {
        return true;
    }
    secondaryRight_ = secondaryRight;
    std::promise<std::wstring> ready;
    auto result = ready.get_future();
    try {
        thread_ = std::thread(&Input::captureLoop, this, std::move(ready));
    } catch (const std::system_error&) {
        error = L"No se pudo iniciar el hilo de captura";
        return false;
    }
    error = result.get();
    if (!error.empty()) {
        thread_.join();
        return false;
    }
    return true;
}

void Input::stop() {
    if (thread_.joinable()) {
        PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
        thread_.join();
    }
}

void Input::requestReturn() {
    if (thread_.joinable()) {
        PostThreadMessageW(threadId_, ReturnMessage, 0, 0);
    }
}

void Input::captureLoop(std::promise<std::wstring> ready) {
    // Low-level hooks run on the installing thread. Keep its queue independent of UI/OLE.
    threadId_ = GetCurrentThreadId();
    HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE,
                                  nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        ready.set_value(L"No se pudo crear la ventana de captura");
        return;
    }
    instance_ = this;
    std::wstring error;
    if (install(window, error)) {
        ready.set_value(L"");
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (!message.hwnd && message.message == ReturnMessage) {
                returnToLocal();
            } else if (message.hwnd == window && message.message == WM_INPUT) {
                rawInput(reinterpret_cast<HRAWINPUT>(message.lParam));
                DefWindowProcW(window, message.message, message.wParam, message.lParam);
            } else {
                DispatchMessageW(&message);
            }
        }
    } else {
        ready.set_value(std::move(error));
    }
    uninstall();
    instance_ = nullptr;
    DestroyWindow(window);
}

bool Input::install(HWND window, std::wstring& error) {
    RAWINPUTDEVICE rawDevice{};
    rawDevice.usUsagePage = 1;
    rawDevice.usUsage = 2;
    rawDevice.dwFlags = RIDEV_INPUTSINK;
    rawDevice.hwndTarget = window;
    if (!RegisterRawInputDevices(&rawDevice, 1, sizeof(rawDevice))) {
        error = L"No se pudo capturar Raw Input";
        return false;
    }
    const HINSTANCE module = GetModuleHandleW(nullptr);
    mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, mouseProcedure, module, 0);
    if (!mouseHook_) {
        error = L"No se pudo capturar el mouse";
        return false;
    }
    keyboardHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProcedure, module, 0);
    if (!keyboardHook_) {
        error = L"No se pudo capturar el teclado";
        return false;
    }
    return true;
}

void Input::uninstall() {
    returnToLocal();
    if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
    }
    if (keyboardHook_) {
        UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
    }
    RAWINPUTDEVICE rawDevice{1, 2, RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&rawDevice, 1, sizeof(rawDevice));
}

void Input::returnToLocal() {
    if (!remote_.exchange(false)) {
        return;
    }
    releasePressedInputs();
    if (cursorHidden_) {
        ShowCursor(TRUE);
        cursorHidden_ = false;
    }
    const int hostLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int hostRight = hostLeft + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    SetCursorPos(secondaryRight_ ? hostRight - 2 : hostLeft + 1, anchor_.y);
    if (stateHandler_) {
        stateHandler_(false);
    }
}

bool Input::remoteActive() const {
    return remote_;
}

LRESULT CALLBACK Input::mouseProcedure(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && instance_) {
        return instance_->mouseMessage(wParam, *reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam));
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

LRESULT CALLBACK Input::keyboardProcedure(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && instance_) {
        return instance_->keyboardMessage(wParam, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam));
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

LRESULT Input::mouseMessage(WPARAM message, const MSLLHOOKSTRUCT& data) {
    if (remote_ && !network_.connected()) {
        returnToLocal();
    }
    if (remote_ && (data.flags & LLMHF_INJECTED) != 0) {
        return CallNextHookEx(nullptr, HC_ACTION, message, reinterpret_cast<LPARAM>(&data));
    }
    if (!remote_) {
        if (message == WM_MOUSEMOVE && network_.connected()) {
            const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int right = left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
            if ((secondaryRight_ && data.pt.x >= right - 1) || (!secondaryRight_ && data.pt.x <= left)) {
                enterRemote(data.pt);
                return 1;
            }
        }
        return CallNextHookEx(nullptr, HC_ACTION, message, reinterpret_cast<LPARAM>(&data));
    }

    switch (message) {
    case WM_MOUSEMOVE:
        // Returning 1 keeps the local pointer in place. WM_INPUT provides the deltas.
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
        network_.sendMouseButton(1, message == WM_LBUTTONDOWN);
        if (message == WM_LBUTTONDOWN) {
            pressedButtons_.insert(1);
        } else {
            pressedButtons_.erase(1);
        }
        break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
        network_.sendMouseButton(2, message == WM_RBUTTONDOWN);
        if (message == WM_RBUTTONDOWN) {
            pressedButtons_.insert(2);
        } else {
            pressedButtons_.erase(2);
        }
        break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        network_.sendMouseButton(3, message == WM_MBUTTONDOWN);
        if (message == WM_MBUTTONDOWN) {
            pressedButtons_.insert(3);
        } else {
            pressedButtons_.erase(3);
        }
        break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
        const std::uint8_t button = HIWORD(data.mouseData) == XBUTTON2 ? 5 : 4;
        const bool down = message == WM_XBUTTONDOWN;
        network_.sendMouseButton(button, down);
        if (down) {
            pressedButtons_.insert(button);
        } else {
            pressedButtons_.erase(button);
        }
        break;
    }
    case WM_MOUSEWHEEL:
        network_.sendMouseWheel(static_cast<std::int16_t>(HIWORD(data.mouseData)), false);
        break;
    case WM_MOUSEHWHEEL:
        network_.sendMouseWheel(static_cast<std::int16_t>(HIWORD(data.mouseData)), true);
        break;
    default:
        break;
    }
    return 1;
}

LRESULT Input::keyboardMessage(WPARAM message, const KBDLLHOOKSTRUCT& data) {
    if (remote_ && !network_.connected()) {
        returnToLocal();
    }
    if ((data.flags & LLKHF_INJECTED) != 0) {
        return CallNextHookEx(nullptr, HC_ACTION, message, reinterpret_cast<LPARAM>(&data));
    }
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
    if ((!down && !up) || !remote_) {
        return CallNextHookEx(nullptr, HC_ACTION, message, reinterpret_cast<LPARAM>(&data));
    }
    if (hotkeyPressed(data.vkCode, down)) {
        returnToLocal();
        return 1;
    }
    const bool extended = (data.flags & LLKHF_EXTENDED) != 0;
    network_.sendKey(data.vkCode, down, extended);
    if (down) {
        pressedKeys_[data.vkCode] = extended;
    } else {
        pressedKeys_.erase(data.vkCode);
    }
    return 1;
}

void Input::rawInput(HRAWINPUT input) {
    if (!remote_) {
        return;
    }
    RAWINPUT raw{};
    UINT size = sizeof(raw);
    const UINT copied = GetRawInputData(input, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER));
    if (copied == static_cast<UINT>(-1) || copied < sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) ||
        raw.header.dwType != RIM_TYPEMOUSE) {
        return;
    }
    const RAWMOUSE& mouse = raw.data.mouse;
    if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
        return;
    }
    const std::int32_t deltaX = mouse.lLastX;
    const std::int32_t deltaY = mouse.lLastY;
    if (deltaX == 0 && deltaY == 0) {
        return;
    }
    const auto screen = network_.remoteScreen();
    const std::int64_t nextX = static_cast<std::int64_t>(remoteX_) + deltaX;
    const std::int64_t remoteRight = static_cast<std::int64_t>(screen.left) + screen.width - 1;
    if ((secondaryRight_ && nextX < screen.left) || (!secondaryRight_ && nextX > remoteRight)) {
        returnToLocal();
        return;
    }
    const auto x = static_cast<std::int32_t>(std::clamp(nextX, static_cast<std::int64_t>(screen.left), remoteRight));
    const auto y = std::clamp(remoteY_ + deltaY, screen.top, screen.top + screen.height - 1);
    if (x == remoteX_ && y == remoteY_) {
        return;
    }
    remoteX_ = x;
    remoteY_ = y;
    network_.sendMouseMove(remoteX_, remoteY_);
}

void Input::enterRemote(POINT point) {
    const auto screen = network_.remoteScreen();
    if (screen.width <= 0 || screen.height <= 0) {
        return;
    }
    anchor_ = point;
    const int hostTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int hostHeight = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    remoteX_ = secondaryRight_ ? screen.left : screen.left + screen.width - 1;
    remoteY_ = screen.top + static_cast<std::int32_t>(
        static_cast<std::int64_t>(std::clamp<long>(point.y - hostTop, 0, hostHeight - 1)) * (screen.height - 1) /
        std::max(1, hostHeight - 1));
    remoteX_ = std::clamp(remoteX_, screen.left, screen.left + screen.width - 1);
    remoteY_ = std::clamp(remoteY_, screen.top, screen.top + screen.height - 1);
    remote_ = true;
    ShowCursor(FALSE);
    cursorHidden_ = true;
    SetCursorPos(anchor_.x, anchor_.y);
    network_.sendMouseMove(remoteX_, remoteY_);
    if (stateHandler_) {
        stateHandler_(true);
    }
}

void Input::releasePressedInputs() {
    for (const auto& [key, extended] : pressedKeys_) {
        network_.sendKey(key, false, extended);
    }
    for (std::uint8_t button : pressedButtons_) {
        network_.sendMouseButton(button, false);
    }
    pressedKeys_.clear();
    pressedButtons_.clear();
}

bool Input::hotkeyPressed(std::uint32_t key, bool down) const {
    // Suppressed modifier presses may not appear in Windows' asynchronous key state.
    return down && key == VK_ESCAPE &&
           (pressedKeys_.count(VK_LCONTROL) || pressedKeys_.count(VK_RCONTROL) ||
            (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) &&
           (pressedKeys_.count(VK_LMENU) || pressedKeys_.count(VK_RMENU) ||
            (GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
}

bool Input::injectMouseMove(const protocol::Screen& screen, std::int32_t x, std::int32_t y) {
    if (screen.width <= 0 || screen.height <= 0) {
        return false;
    }
    x = std::clamp(x, screen.left, screen.left + screen.width - 1);
    y = std::clamp(y, screen.top, screen.top + screen.height - 1);
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    input.mi.dx = static_cast<LONG>((static_cast<std::int64_t>(x - screen.left) * 65535) / std::max(1, screen.width - 1));
    input.mi.dy = static_cast<LONG>((static_cast<std::int64_t>(y - screen.top) * 65535) / std::max(1, screen.height - 1));
    return SendInput(1, &input, sizeof(input)) == 1;
}

bool Input::injectMouseButton(std::uint8_t button, bool down) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    switch (button) {
    case 1:
        input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        break;
    case 2:
        input.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        break;
    case 3:
        input.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
        break;
    case 4:
    case 5:
        input.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        input.mi.mouseData = button == 4 ? XBUTTON1 : XBUTTON2;
        break;
    default:
        return false;
    }
    return SendInput(1, &input, sizeof(input)) == 1;
}

bool Input::injectMouseWheel(std::int32_t delta, bool horizontal) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(delta);
    return SendInput(1, &input, sizeof(input)) == 1;
}

bool Input::injectKey(std::uint32_t key, bool down, bool extended) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = static_cast<WORD>(key);
    input.ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    return SendInput(1, &input, sizeof(input)) == 1;
}

}
