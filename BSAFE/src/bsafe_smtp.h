#pragma once

#include <string>

namespace Smtp {

struct Config {
    std::string host;
    std::string port = "587";
    std::string from;
    std::string user;
    std::string password;
    bool useTls = true;
};

struct Result {
    bool ok = false;
    std::string error;
};

Result send(const Config& cfg, const std::string& to,
            const std::string& subject, const std::string& body);

}  // namespace Smtp
