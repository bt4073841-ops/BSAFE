#pragma once

#include <string>

namespace Smtp {

enum class AuthMethod { Password, OAuth2 };

struct Config {
    std::string host;
    std::string port = "587";
    std::string from;
    std::string user;
    std::string password;
    bool useTls = true;

    AuthMethod authMethod = AuthMethod::Password;

    // OAuth2 Client Credentials flow (M365, Google Workspace)
    std::string oauthProvider;     // "microsoft" or "google"
    std::string oauthClientId;
    std::string oauthClientSecret;
    std::string oauthTenantId;     // M365: Azure AD tenant ID; Google: unused
};

struct Result {
    bool ok = false;
    std::string error;
};

// Acquire an OAuth2 access token using the Client Credentials grant.
// On failure, sets outError and returns empty string.
std::string acquireOAuth2Token(const Config& cfg, std::string& outError);

Result send(const Config& cfg, const std::string& to,
            const std::string& subject, const std::string& body);

}  // namespace Smtp
