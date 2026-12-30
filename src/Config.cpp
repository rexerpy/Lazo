#include "Config.h"

#include <windows.h>

namespace lazo {

std::wstring configPath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    path.resize(length);
    const std::size_t separator = path.find_last_of(L"\\/");
    return (separator == std::wstring::npos ? L"." : path.substr(0, separator)) + L"\\lazo_native.ini";
}

Config loadConfig() {
    Config config;
    const std::wstring path = configPath();
    wchar_t buffer[256];
    GetPrivateProfileStringW(L"Lazo", L"Address", L"", buffer, 256, path.c_str());
    config.address = buffer;
    GetPrivateProfileStringW(L"Lazo", L"Port", L"24680", buffer, 32, path.c_str());
    unsigned long port = wcstoul(buffer, nullptr, 10);
    if (port >= 1024 && port <= 65535) {
        config.port = static_cast<std::uint16_t>(port);
    }
    config.primary = GetPrivateProfileIntW(L"Lazo", L"Host", 1, path.c_str()) != 0;
    config.secondaryRight = GetPrivateProfileIntW(L"Lazo", L"Right", 1, path.c_str()) != 0;
    config.listenIPv6 = GetPrivateProfileIntW(L"Lazo", L"ListenIPv6", 0, path.c_str()) != 0;
    config.shareClipboard = GetPrivateProfileIntW(L"Lazo", L"ShareClipboard", 1, path.c_str()) != 0;
    return config;
}

void saveConfig(const Config& config) {
    const std::wstring path = configPath();
    WritePrivateProfileStringW(L"Lazo", L"Host", config.primary ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Lazo", L"Right", config.secondaryRight ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Lazo", L"ListenIPv6", config.listenIPv6 ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Lazo", L"ShareClipboard", config.shareClipboard ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Lazo", L"Address", config.address.c_str(), path.c_str());
    const std::wstring port = std::to_wstring(config.port);
    WritePrivateProfileStringW(L"Lazo", L"Port", port.c_str(), path.c_str());
}

}
