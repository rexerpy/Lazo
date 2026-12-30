#include "App.h"

#include "resource.h"

#include <algorithm>
#include <chrono>
#include <commctrl.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <shellapi.h>
#include <strsafe.h>

namespace lazo {
namespace {

constexpr UINT NetworkMessage = WM_APP + 1;
constexpr UINT FileMessage = WM_APP + 2;
constexpr UINT TrayMessage = WM_APP + 3;
constexpr UINT InputStateMessage = WM_APP + 4;
constexpr UINT ReturnHotkey = 1;
constexpr COLORREF Background = RGB(244, 248, 250);
constexpr COLORREF Navy = RGB(21, 38, 61);
constexpr COLORREF Teal = RGB(13, 138, 127);
constexpr COLORREF Mint = RGB(202, 246, 239);
constexpr COLORREF Text = RGB(28, 42, 57);
constexpr COLORREF Muted = RGB(92, 108, 121);
constexpr COLORREF Border = RGB(218, 228, 232);
constexpr COLORREF Red = RGB(181, 48, 63);

HWND makeControl(HWND parent, DWORD extendedStyle, const wchar_t* className, const wchar_t* text,
                 DWORD style, int x, int y, int width, int height, int id = 0) {
    return CreateWindowExW(extendedStyle, className, text, style | WS_CHILD | WS_VISIBLE,
                           x, y, width, height, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                           GetModuleHandleW(nullptr), nullptr);
}

std::wstring windowText(HWND window) {
    const int length = GetWindowTextLengthW(window);
    std::wstring text(length + 1, L'\0');
    GetWindowTextW(window, text.data(), length + 1);
    text.resize(length);
    return text;
}

}

App::App(HINSTANCE instance) : instance_(instance), config_(loadConfig()) {
    tray_.cbSize = sizeof(tray_);
    navyBrush_ = CreateSolidBrush(Navy);
    mintBrush_ = CreateSolidBrush(Mint);
}

App::~App() {
    stopSession();
    for (HFONT value : fonts_) {
        if (value) {
            DeleteObject(value);
        }
    }
    if (navyBrush_) {
        DeleteObject(navyBrush_);
    }
    if (mintBrush_) {
        DeleteObject(mintBrush_);
    }
}

int App::run(int showCommand) {
    SetProcessDPIAware();
    dpi_ = GetDpiForSystem();
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    const wchar_t* className = L"LazoNativeWindowV2";
    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.hInstance = instance_;
    windowClass.lpfnWndProc = windowProcedure;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP));
    windowClass.hIconSm = windowClass.hIcon;
    windowClass.lpszClassName = className;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return 1;
    }

    RECT rectangle{0, 0, px(560), px(680)};
    AdjustWindowRect(&rectangle, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    const int width = rectangle.right - rectangle.left;
    const int height = rectangle.bottom - rectangle.top;
    const int x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - width) / 2);
    const int y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - height) / 2);
    CreateWindowExW(0, className, L"Lazo 0.7.5", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                    x, y, width, height, nullptr, nullptr, instance_, this);
    if (!window_) {
        return 1;
    }
    ShowWindow(window_, showCommand);
    UpdateWindow(window_);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window_, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return static_cast<int>(message.wParam);
}

LRESULT CALLBACK App::windowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        auto* app = static_cast<App*>(create->lpCreateParams);
        app->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return app ? app->handleMessage(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT App::handleMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        dpi_ = GetDpiForWindow(window_);
        createFonts();
        createControls();
        addTrayIcon();
        RegisterHotKey(window_, ReturnHotkey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_ESCAPE);
        updateControls();
        appendLog(L"Listo para iniciar");
        return 0;
    case WM_COMMAND:
        if (HIWORD(wParam) == BN_CLICKED) {
            switch (LOWORD(wParam)) {
            case IDC_PRIMARY:
                if (!running_) {
                    config_.primary = true;
                    updateControls();
                    saveConfig(config_);
                }
                return 0;
            case IDC_SECONDARY:
                if (!running_) {
                    config_.primary = false;
                    updateControls();
                    saveConfig(config_);
                }
                return 0;
            case IDC_LEFT:
                if (!running_) {
                    config_.secondaryRight = false;
                    updateControls();
                    saveConfig(config_);
                }
                return 0;
            case IDC_RIGHT:
                if (!running_) {
                    config_.secondaryRight = true;
                    updateControls();
                    saveConfig(config_);
                }
                return 0;
            case IDC_IPV6:
                if (!running_ && config_.primary) {
                    config_.listenIPv6 = SendMessageW(ipv6Check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
                    saveConfig(config_);
                }
                return 0;
            case IDC_START:
                if (running_) {
                    stopSession();
                    updateControls();
                } else {
                    startSession();
                }
                return 0;
            case ID_TRAY_OPEN:
                ShowWindow(window_, SW_RESTORE);
                SetForegroundWindow(window_);
                return 0;
            case ID_TRAY_EXIT:
                DestroyWindow(window_);
                return 0;
            default:
                break;
            }
        }
        break;
    case WM_DRAWITEM:
        drawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
        return TRUE;
    case WM_PAINT:
        paint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORSTATIC: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const HWND control = reinterpret_cast<HWND>(lParam);
        SetTextColor(dc, Text);
        SetBkMode(dc, TRANSPARENT);
        if (control == headerTitle_ || control == headerSubtitle_) {
            SetTextColor(dc, control == headerTitle_ ? RGB(255, 255, 255) : RGB(190, 205, 219));
            return reinterpret_cast<LRESULT>(navyBrush_);
        }
        if (control == headerStatus_) {
            SetTextColor(dc, Teal);
            return reinterpret_cast<LRESULT>(mintBrush_);
        }
        if (control == addressEdit_ || control == portEdit_) {
            SetTextColor(dc, Muted);
            SetBkColor(dc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
        }
        if (control == statusLabel_ || control == fileLabel_ || control == controlLabel_ || control == locationLabel_) {
            SetTextColor(dc, Text);
            SetBkColor(dc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
        }
        if (control == latencyLabel_) {
            SetTextColor(dc, Teal);
            SetBkColor(dc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
        }
        return reinterpret_cast<LRESULT>(GetStockObject(NULL_BRUSH));
    }
    case WM_CTLCOLORBTN:
        if (reinterpret_cast<HWND>(lParam) == ipv6Check_) {
            return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
        }
        break;
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wParam), Text);
        SetBkColor(reinterpret_cast<HDC>(wParam), RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    case WM_CTLCOLORLISTBOX:
        SetTextColor(reinterpret_cast<HDC>(wParam), Muted);
        SetBkColor(reinterpret_cast<HDC>(wParam), RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    case InputStateMessage:
        if (input_ && connected_ && input_->remoteActive() == (wParam != 0)) {
            setRemoteState(wParam != 0);
        }
        return 0;
    case WM_CLIPBOARDUPDATE:
        if (clipboard_) {
            clipboard_->localChange();
        }
        return 0;
    case WM_TIMER:
        if (wParam == Clipboard::RetryTimer && clipboard_) {
            clipboard_->retry();
            return 0;
        }
        break;
    case WM_HOTKEY:
        if (wParam == ReturnHotkey) {
            if (config_.primary && input_) {
                input_->requestReturn();
            } else if (network_) {
                network_->sendReturnControl();
            }
        }
        return 0;
    case NetworkMessage: {
        WindowEvent event;
        {
            std::lock_guard lock(networkEventsMutex_);
            if (networkEvents_.empty()) {
                return 0;
            }
            event = std::move(networkEvents_.front());
            networkEvents_.pop_front();
        }
        handleNetwork(event);
        return 0;
    }
    case FileMessage: {
        FileEvent event;
        {
            std::lock_guard lock(networkEventsMutex_);
            if (fileEvents_.empty()) {
                return 0;
            }
            event = std::move(fileEvents_.front());
            fileEvents_.pop_front();
        }
        handleFile(event);
        return 0;
    }
    case TrayMessage:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            ShowWindow(window_, SW_RESTORE);
            SetForegroundWindow(window_);
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            showTrayMenu();
        }
        return 0;
    case WM_CLOSE:
        ShowWindow(window_, SW_HIDE);
        if (!trayNoticeShown_) {
            tray_.uFlags = NIF_INFO;
            tray_.dwInfoFlags = NIIF_INFO;
            StringCchCopyW(tray_.szInfoTitle, ARRAYSIZE(tray_.szInfoTitle), L"Lazo sigue ejecutándose");
            StringCchCopyW(tray_.szInfo, ARRAYSIZE(tray_.szInfo), L"La conexión continúa activa. Usa el icono para abrir o salir.");
            Shell_NotifyIconW(NIM_MODIFY, &tray_);
            trayNoticeShown_ = true;
        }
        return 0;
    case WM_DESTROY:
        shutdown();
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window_, message, wParam, lParam);
}

void App::createFonts() {
    fonts_[0] = CreateFontW(-MulDiv(10, dpi_, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    fonts_[1] = CreateFontW(-MulDiv(10, dpi_, 72), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
    fonts_[2] = CreateFontW(-MulDiv(12, dpi_, 72), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
    fonts_[3] = CreateFontW(-MulDiv(22, dpi_, 72), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
    fonts_[4] = CreateFontW(-MulDiv(9, dpi_, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

void App::createControls() {
    headerTitle_ = makeControl(window_, 0, L"STATIC", L"Lazo", SS_LEFT, px(83), px(22), px(260), px(40));
    headerSubtitle_ = makeControl(window_, 0, L"STATIC", L"Teclado, mouse y portapapeles compartidos", SS_LEFT,
                                  px(84), px(64), px(330), px(24));
    headerStatus_ = makeControl(window_, 0, L"STATIC", L"●  Sin conexión", SS_CENTER | SS_CENTERIMAGE,
                                px(412), px(45), px(124), px(34), IDC_HEADER_STATUS);
    makeControl(window_, 0, L"STATIC", L"Función de esta PC", SS_LEFT, px(40), px(145), px(300), px(22));
    primaryButton_ = makeControl(window_, 0, L"BUTTON", L"Principal", BS_OWNERDRAW | WS_TABSTOP,
                                 px(40), px(172), px(230), px(40), IDC_PRIMARY);
    secondaryButton_ = makeControl(window_, 0, L"BUTTON", L"Secundaria", BS_OWNERDRAW | WS_TABSTOP,
                                   px(290), px(172), px(230), px(40), IDC_SECONDARY);
    locationLabel_ = makeControl(window_, 0, L"STATIC", L"Ubicación de la PC secundaria", SS_LEFT,
                                 px(40), px(226), px(215), px(22));
    ipv6Check_ = makeControl(window_, 0, L"BUTTON", L"IPv6 local", BS_AUTOCHECKBOX | WS_TABSTOP,
                             px(266), px(223), px(100), px(22), IDC_IPV6);
    makeControl(window_, 0, L"STATIC", L"Puerto", SS_LEFT, px(400), px(226), px(120), px(22));
    leftButton_ = makeControl(window_, 0, L"BUTTON", L"Izquierda", BS_OWNERDRAW | WS_TABSTOP,
                              px(40), px(253), px(155), px(38), IDC_LEFT);
    rightButton_ = makeControl(window_, 0, L"BUTTON", L"Derecha", BS_OWNERDRAW | WS_TABSTOP,
                               px(205), px(253), px(155), px(38), IDC_RIGHT);
    addressEdit_ = makeControl(window_, 0, L"EDIT", config_.address.c_str(),
                               ES_AUTOHSCROLL | WS_TABSTOP, px(44), px(265), px(332), px(22), IDC_ADDRESS);
    portEdit_ = makeControl(window_, 0, L"EDIT", std::to_wstring(config_.port).c_str(),
                            ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, px(404), px(265), px(112), px(22), IDC_PORT);
    statusLabel_ = makeControl(window_, 0, L"STATIC", statusText_.c_str(), SS_LEFT,
                               px(40), px(314), px(320), px(42), IDC_STATUS);
    startButton_ = makeControl(window_, 0, L"BUTTON", L"Iniciar", BS_OWNERDRAW | WS_TABSTOP,
                               px(400), px(314), px(120), px(42), IDC_START);
    makeControl(window_, 0, L"STATIC", L"Archivos y carpetas", SS_LEFT, px(40), px(400), px(300), px(24));
    fileLabel_ = makeControl(window_, 0, L"STATIC", fileText_.c_str(), SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
                             px(40), px(431), px(480), px(24), IDC_FILE_STATUS);
    progress_ = makeControl(window_, 0, PROGRESS_CLASSW, nullptr, PBS_SMOOTH,
                            px(40), px(466), px(480), px(5), IDC_PROGRESS);
    SendMessageW(progress_, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    makeControl(window_, 0, L"STATIC", L"Actividad", SS_LEFT, px(40), px(520), px(180), px(24));
    controlLabel_ = makeControl(window_, 0, L"STATIC", L"Control local", SS_RIGHT,
                                px(360), px(520), px(160), px(24), IDC_CONTROL_STATE);
    latencyLabel_ = makeControl(window_, 0, L"STATIC", latencyText_.c_str(), SS_LEFT | SS_CENTERIMAGE,
                                px(40), px(549), px(480), px(26), IDC_LATENCY);
    logList_ = makeControl(window_, WS_EX_CLIENTEDGE, L"LISTBOX", nullptr, WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY,
                           px(40), px(585), px(480), px(50), IDC_LOG);
    makeControl(window_, 0, L"STATIC", L"Ctrl + Alt + Esc para volver   ·   Al cerrar, Lazo sigue en la bandeja", SS_CENTER,
                px(20), px(652), px(520), px(22));

    EnumChildWindows(window_, [](HWND child, LPARAM value) -> BOOL {
        SendMessageW(child, WM_SETFONT, value, TRUE);
        return TRUE;
    }, reinterpret_cast<LPARAM>(fonts_[0]));
    SendMessageW(headerTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[3]), TRUE);
    SendMessageW(primaryButton_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[1]), TRUE);
    SendMessageW(secondaryButton_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[1]), TRUE);
    SendMessageW(leftButton_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[1]), TRUE);
    SendMessageW(rightButton_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[1]), TRUE);
    SendMessageW(startButton_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[1]), TRUE);
    SendMessageW(latencyLabel_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[1]), TRUE);
    SendMessageW(logList_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[4]), TRUE);
}

void App::updateControls() {
    ShowWindow(leftButton_, config_.primary ? SW_SHOW : SW_HIDE);
    ShowWindow(rightButton_, config_.primary ? SW_SHOW : SW_HIDE);
    ShowWindow(addressEdit_, config_.primary ? SW_HIDE : SW_SHOW);
    ShowWindow(ipv6Check_, config_.primary ? SW_SHOW : SW_HIDE);
    SendMessageW(ipv6Check_, BM_SETCHECK, config_.listenIPv6 ? BST_CHECKED : BST_UNCHECKED, 0);
    EnableWindow(ipv6Check_, !running_);
    SetWindowTextW(locationLabel_, config_.primary ? L"Ubicación de la PC secundaria" : L"IP de la PC principal");
    EnableWindow(primaryButton_, !running_);
    EnableWindow(secondaryButton_, !running_);
    EnableWindow(leftButton_, !running_);
    EnableWindow(rightButton_, !running_);
    EnableWindow(addressEdit_, !running_);
    EnableWindow(portEdit_, !running_);
    SetWindowTextW(startButton_, running_ ? L"Detener" : L"Iniciar");
    SetWindowTextW(statusLabel_, statusText_.c_str());
    SetWindowTextW(fileLabel_, fileText_.c_str());
    SetWindowTextW(controlLabel_, remote_ ? L"Control remoto" : L"Control local");
    SetWindowTextW(latencyLabel_, latencyText_.c_str());
    SetWindowTextW(headerStatus_, connected_ ? L"●  Conectado" : (running_ ? L"●  Conectando" : L"●  Sin conexión"));
    InvalidateRect(window_, nullptr, TRUE);
}

void App::updateStatus(const std::wstring& text) {
    statusText_ = text;
    updateControls();
}

void App::appendLog(const std::wstring& text) {
    if (!logList_ || text.empty()) {
        return;
    }
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t prefix[16];
    swprintf_s(prefix, L"%02u:%02u  ", time.wHour, time.wMinute);
    logs_.push_back(prefix + text);
    if (logs_.size() > 100) {
        logs_.pop_front();
        SendMessageW(logList_, LB_DELETESTRING, 0, 0);
    }
    SendMessageW(logList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(logs_.back().c_str()));
    SendMessageW(logList_, LB_SETTOPINDEX, logs_.size() - 1, 0);
}

void App::startSession() {
    const std::wstring portText = windowText(portEdit_);
    wchar_t* end = nullptr;
    const unsigned long port = wcstoul(portText.c_str(), &end, 10);
    if (port < 1024 || port > 65535 || !end || *end != L'\0') {
        MessageBoxW(window_, L"Usa un puerto entre 1024 y 65535", L"Lazo", MB_OK | MB_ICONWARNING);
        return;
    }
    config_.address = windowText(addressEdit_);
    config_.port = static_cast<std::uint16_t>(port);
    if (!config_.primary && config_.address.empty()) {
        MessageBoxW(window_, L"Escribe la IP del equipo principal", L"Lazo", MB_OK | MB_ICONWARNING);
        return;
    }
    saveConfig(config_);
    statusText_ = config_.primary ? L"Iniciado como principal" : L"Iniciado como secundario";
    fileText_ = L"Sin transferencia activa";
    latencyText_ = L"Ping: —";
    running_ = true;
    connected_ = false;
    inputErrorLogged_ = false;

    network_ = std::make_shared<Network>(config_.primary, config_.primary ? L"" : config_.address, config_.port,
                                         [this](NetworkEvent event) { onNetwork(std::move(event)); }, config_.listenIPv6);
    files_ = std::make_shared<FileTransfer>(network_, [this](FileEvent event) { onFile(std::move(event)); });
    clipboard_ = std::make_unique<Clipboard>(*network_, *files_, config_.shareClipboard,
                                             [this](const std::wstring& text) { appendLog(text); });
    clipboard_->attach(window_);
    if (config_.primary) {
        input_ = std::make_unique<Input>(*network_, [window = window_](bool active) {
            PostMessageW(window, InputStateMessage, active, 0);
        });
        std::wstring error;
        if (!input_->start(config_.secondaryRight, error)) {
            MessageBoxW(window_, error.c_str(), L"No se pudo iniciar Lazo", MB_OK | MB_ICONERROR);
            stopSession();
            updateControls();
            return;
        }
    } else {
        try {
            remoteInput_ = std::make_unique<RemoteInput>();
        } catch (const std::system_error&) {
            MessageBoxW(window_, L"No se pudo iniciar la entrada remota", L"Lazo", MB_OK | MB_ICONERROR);
            stopSession();
            updateControls();
            return;
        }
    }
    std::wstring error;
    if (!network_->start(error)) {
        MessageBoxW(window_, error.c_str(), L"No se pudo iniciar Lazo", MB_OK | MB_ICONERROR);
        stopSession();
        updateControls();
        return;
    }
    appendLog(statusText_);
    updateControls();
}

void App::stopSession() {
    if (input_) {
        input_->stop();
    }
    if (remoteInput_) {
        // Stop accepting input immediately, even if OLE or a file transfer
        // takes time to shut down. Keep the object alive until the reader exits.
        remoteInput_->stop();
    }
    if (clipboard_) {
        clipboard_->detach();
    }
    if (network_) {
        network_->stop();
    }
    if (files_) {
        files_->stop();
    }
    remoteInput_.reset();
    {
        std::lock_guard lock(networkEventsMutex_);
        networkEvents_.clear();
        fileEvents_.clear();
    }
    clipboard_.reset();
    input_.reset();
    files_.reset();
    network_.reset();
    running_ = false;
    connected_ = false;
    remote_ = false;
    statusText_ = L"Detenido";
    saveLatencyReport();
    latencySamples_.clear();
    latencyText_ = L"Ping: —";
}

void App::shutdown() {
    stopSession();
    UnregisterHotKey(window_, ReturnHotkey);
    if (tray_.hWnd) {
        Shell_NotifyIconW(NIM_DELETE, &tray_);
        tray_.hWnd = nullptr;
    }
}

void App::onNetwork(NetworkEvent event) {
    if (event.kind == NetworkEventKind::Status && !event.connected && files_) {
        files_->handle(event);
    }
    if (remoteInput_) {
        switch (event.kind) {
        case NetworkEventKind::MouseMove:
        case NetworkEventKind::MouseButton:
        case NetworkEventKind::MouseWheel:
        case NetworkEventKind::Key:
            if (!remoteInput_->enqueue(std::move(event))) {
                network_->sendReturnControl();
            }
            return;
        case NetworkEventKind::Status:
            if (!event.connected) {
                remoteInput_->reset();
            }
            break;
        default:
            break;
        }
    }
    if (event.kind == NetworkEventKind::FileManifest || event.kind == NetworkEventKind::FileData ||
        event.kind == NetworkEventKind::FileRequest || event.kind == NetworkEventKind::FileCancel) {
        if (files_) {
            files_->handle(event);
        }
        return;
    }
    WindowEvent pending;
    if (event.kind == NetworkEventKind::Latency) {
        pending.received = std::chrono::steady_clock::now();
        GetLocalTime(&pending.time);
        if (remoteInput_) {
            pending.input = remoteInput_->takeMetrics();
        }
    }
    pending.event = std::move(event);
    std::lock_guard lock(networkEventsMutex_);
    networkEvents_.push_back(std::move(pending));
    if (!PostMessageW(window_, NetworkMessage, 0, 0)) {
        networkEvents_.pop_back();
    }
}

void App::onFile(FileEvent event) {
    std::lock_guard lock(networkEventsMutex_);
    fileEvents_.push_back(std::move(event));
    if (!PostMessageW(window_, FileMessage, 0, 0)) {
        fileEvents_.pop_back();
    }
}

void App::handleNetwork(const WindowEvent& pending) {
    const auto& event = pending.event;
    switch (event.kind) {
    case NetworkEventKind::Status:
        connected_ = event.connected;
        if (!connected_) {
            if (clipboard_) {
                clipboard_->disconnected();
            }
            latencySamples_.clear();
            latencyText_ = L"Ping: —";
            remote_ = false;
            if (input_) {
                input_->requestReturn();
            }
        }
        updateStatus(event.text);
        appendLog(event.text);
        break;
    case NetworkEventKind::Log:
        appendLog(event.text);
        break;
    case NetworkEventKind::Screen:
        appendLog(L"Pantalla remota: " + std::to_wstring(event.screen.width) + L" × " + std::to_wstring(event.screen.height));
        break;
    case NetworkEventKind::Clipboard:
        if (clipboard_) {
            clipboard_->remoteText(event.bytes);
            appendLog(L"Portapapeles recibido");
        }
        break;
    case NetworkEventKind::Latency:
        updateLatency(pending);
        break;
    case NetworkEventKind::ReturnControl:
        if (input_) {
            input_->requestReturn();
        }
        break;
    default:
        break;
    }
}

void App::updateLatency(const WindowEvent& pending) {
    const auto& event = pending.event;
    const auto& metrics = pending.input;
    const auto elapsed = std::chrono::steady_clock::now() - pending.received;
    const auto windowUs = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
    if (metrics.rejected && !inputErrorLogged_) {
        appendLog(L"Windows rechazó la entrada simulada");
        inputErrorLogged_ = true;
    }
    latencySamples_.push_back(event.latencyUs);
    if (latencySamples_.size() > 10) {
        latencySamples_.pop_front();
    }
    const auto peak = *std::max_element(latencySamples_.begin(), latencySamples_.end());
    const bool ipv6 = config_.primary ? config_.listenIPv6 : config_.address.find(L':') != std::wstring::npos;
    wchar_t text[128];
    wchar_t mouse[48] = L"Mouse: TCP";
    if (event.udpActive) {
        swprintf_s(mouse, L"Mouse: UDP %.1f ms", event.udpRttUs / 1000.0);
    }
    swprintf_s(text, L"IPv%u  ·  %s  ·  TCP: %.1f ms  ·  Máx. TCP: %.1f ms",
               ipv6 ? 6u : 4u, mouse, event.latencyUs / 1000.0, peak / 1000.0);
    latencyText_ = text;
    SetWindowTextW(latencyLabel_, latencyText_.c_str());

    // Keep aggregate timing only. File I/O happens once the session has stopped.
    const auto& time = pending.time;
    char row[192];
    sprintf_s(row, "%02u:%02u:%02u.%03u,%s,IPv%u,%llu,%llu,", time.wHour, time.wMinute,
              time.wSecond, time.wMilliseconds, config_.primary ? "principal" : "secundaria",
              ipv6 ? 6u : 4u, event.latencyUs, event.queueDelayUs);
    std::string sample = row;
    if (event.hasTcpInfo) {
        sample += std::to_string(event.tcpRttUs) + "," + std::to_string(event.retransmittedBytes);
    } else {
        sample += ",";
    }
    sample += event.udpActive ? ",UDP," : ",TCP,";
    sample += std::to_string(event.udpRttUs) + "," + std::to_string(event.udpPeakUs) + "," +
              std::to_string(event.udpMissed) + ",";
    if (!config_.primary) {
        sample += std::to_string(metrics.mouseMaxUs) + "," + std::to_string(metrics.queueMaxUs) + "," +
                  std::to_string(metrics.injectMaxUs) + "," + std::to_string(metrics.rejected);
    } else {
        sample += ",,,";
    }
    sample += "," + std::to_string(windowUs) + "," + std::to_string(event.clipboardReceived) +
              "," + std::to_string(event.fileBlocks);
    latencyReport_.push_back(std::move(sample));
    if (latencyReport_.size() > 120) {
        latencyReport_.pop_front();
    }
}

void App::saveLatencyReport() {
    if (latencyReport_.empty()) {
        return;
    }
    const auto path = std::filesystem::path(configPath()).parent_path() / L"lazo_latencia.csv";
    std::ofstream report(path);
    report << "hora,rol,protocolo,ping_us,cola_max_us,tcp_rtt_us,bytes_retransmitidos,"
              "mouse,udp_us,udp_max_us,udp_sin_respuesta,aplicar_mouse_max_us,"
              "cola_entrada_max_us,sendinput_max_us,entradas_rechazadas,ventana_us,"
              "copias_recibidas,bloques_archivo\n";
    for (const auto& sample : latencyReport_) {
        report << sample << '\n';
    }
    latencyReport_.clear();
}

void App::handleFile(const FileEvent& event) {
    switch (event.kind) {
    case FileEventKind::Status:
        fileText_ = event.text;
        SetWindowTextW(fileLabel_, fileText_.c_str());
        SendMessageW(progress_, PBM_SETPOS, event.progress, 0);
        break;
    case FileEventKind::Files:
        if (clipboard_ && clipboard_->remoteFiles(event.id, event.object)) {
            fileText_ = L"Listo para pegar con Ctrl + V";
            SetWindowTextW(fileLabel_, fileText_.c_str());
            SendMessageW(progress_, PBM_SETPOS, 100, 0);
            appendLog(L"Archivos disponibles desde la otra PC");
        }
        break;
    case FileEventKind::Expired:
        if (clipboard_) {
            clipboard_->expire(event.id);
        }
        fileText_ = L"Sin transferencia activa";
        SetWindowTextW(fileLabel_, fileText_.c_str());
        SendMessageW(progress_, PBM_SETPOS, 0, 0);
        break;
    case FileEventKind::Log:
        appendLog(event.text);
        break;
    }
}

void App::addTrayIcon() {
    tray_.hWnd = window_;
    tray_.uID = 1;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray_.uCallbackMessage = TrayMessage;
    tray_.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP));
    StringCchCopyW(tray_.szTip, ARRAYSIZE(tray_.szTip), L"Lazo — teclado, mouse y portapapeles");
    Shell_NotifyIconW(NIM_ADD, &tray_);
}

void App::showTrayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, L"Abrir Lazo");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Salir");
    POINT point;
    GetCursorPos(&point);
    SetForegroundWindow(window_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr);
    DestroyMenu(menu);
    PostMessageW(window_, WM_NULL, 0, 0);
}

void App::setRemoteState(bool active) {
    remote_ = active;
    SetWindowTextW(controlLabel_, active ? L"Control remoto" : L"Control local");
    statusText_ = active ? L"Controlando la PC secundaria. Ctrl + Alt + Esc para volver" :
                          L"Secundario conectado. Cruza el borde para controlarlo";
    SetWindowTextW(statusLabel_, statusText_.c_str());
}

int App::px(int value) const {
    return MulDiv(value, dpi_, 96);
}

void App::drawButton(const DRAWITEMSTRUCT& item) {
    const int id = static_cast<int>(item.CtlID);
    bool selected = false;
    COLORREF color = RGB(255, 255, 255);
    COLORREF textColor = Muted;
    if (id == IDC_START) {
        color = running_ ? Red : Teal;
        textColor = RGB(255, 255, 255);
    } else {
        selected = (id == IDC_PRIMARY && config_.primary) || (id == IDC_SECONDARY && !config_.primary) ||
                   (id == IDC_LEFT && !config_.secondaryRight) || (id == IDC_RIGHT && config_.secondaryRight);
        if (selected) {
            color = Mint;
            textColor = Teal;
        }
    }
    HBRUSH background = CreateSolidBrush(color);
    HPEN pen = CreatePen(PS_SOLID, 1, selected || id == IDC_START ? color : Border);
    HGDIOBJ oldBrush = SelectObject(item.hDC, background);
    HGDIOBJ oldPen = SelectObject(item.hDC, pen);
    RoundRect(item.hDC, item.rcItem.left, item.rcItem.top, item.rcItem.right, item.rcItem.bottom, px(10), px(10));
    SelectObject(item.hDC, oldBrush);
    SelectObject(item.hDC, oldPen);
    DeleteObject(background);
    DeleteObject(pen);
    wchar_t text[128];
    GetWindowTextW(item.hwndItem, text, 128);
    std::wstring label = selected ? L"✓  " : L"";
    label += text;
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, textColor);
    DrawTextW(item.hDC, label.c_str(), -1, const_cast<RECT*>(&item.rcItem), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (item.itemState & ODS_FOCUS) {
        RECT focus = item.rcItem;
        InflateRect(&focus, -px(4), -px(4));
        DrawFocusRect(item.hDC, &focus);
    }
}

void App::paint() {
    PAINTSTRUCT paint;
    HDC dc = BeginPaint(window_, &paint);
    HBRUSH background = CreateSolidBrush(Background);
    FillRect(dc, &paint.rcPaint, background);
    DeleteObject(background);
    RECT header{0, 0, px(560), px(110)};
    HBRUSH navy = CreateSolidBrush(Navy);
    FillRect(dc, &header, navy);
    DeleteObject(navy);

    HBRUSH teal = CreateSolidBrush(Teal);
    HPEN tealPen = CreatePen(PS_SOLID, 2, RGB(170, 255, 242));
    SelectObject(dc, teal);
    SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, px(24), px(35), px(68), px(81), px(12), px(12));
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    SelectObject(dc, tealPen);
    Rectangle(dc, px(32), px(47), px(51), px(64));
    Rectangle(dc, px(44), px(55), px(63), px(72));
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    SelectObject(dc, GetStockObject(BLACK_PEN));
    DeleteObject(teal);
    DeleteObject(tealPen);

    const RECT cards[] = {
        {px(20), px(130), px(540), px(365)},
        {px(20), px(380), px(540), px(490)},
        {px(20), px(505), px(540), px(650)},
    };
    HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
    HPEN border = CreatePen(PS_SOLID, 1, Border);
    SelectObject(dc, white);
    SelectObject(dc, border);
    for (const RECT& card : cards) {
        RoundRect(dc, card.left, card.top, card.right, card.bottom, px(12), px(12));
    }
    if (!config_.primary) {
        RoundRect(dc, px(40), px(253), px(380), px(291), px(8), px(8));
    }
    RoundRect(dc, px(400), px(253), px(520), px(291), px(8), px(8));
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    SelectObject(dc, GetStockObject(BLACK_PEN));
    DeleteObject(white);
    DeleteObject(border);
    EndPaint(window_, &paint);
}

}
