#pragma once

#include <cstdint>
#include <string>

namespace lazo {

struct Config {
    bool primary = true;
    bool secondaryRight = true;
    bool listenIPv6 = false;
    bool shareClipboard = true;
    std::wstring address;
    std::uint16_t port = 24680;
};

std::wstring configPath();
Config loadConfig();
void saveConfig(const Config& config);

}
