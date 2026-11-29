#include "bsafe_smtp.h"

#include <curl/curl.h>

#include <cstring>
#include <mutex>
#include <string>

// ---------------------------------------------------------------------------
// One-time libcurl global init / cleanup
// ---------------------------------------------------------------------------

namespace {

struct CurlGlobalGuard {
    CurlGlobalGuard()  { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlGlobalGuard() { curl_global_cleanup(); }
};

void ensure_curl_init() {
    static CurlGlobalGuard guard;
    (void)guard;
}

// ---------------------------------------------------------------------------
// Read callback: streams the RFC 822 message payload to libcurl
// ---------------------------------------------------------------------------

struct UploadContext {
    std::string payload;
    size_t offset = 0;
};

size_t read_callback(char* buffer, size_t size, size_t nmemb, void* userp) {
    auto* ctx = static_cast<UploadContext*>(userp);
    size_t room = size * nmemb;
    size_t left = ctx->payload.size() - ctx->offset;
    if (left == 0) return 0;
    size_t n = (left < room) ? left : room;
    std::memcpy(buffer, ctx->payload.data() + ctx->offset, n);
    ctx->offset += n;
    return n;
}

// ---------------------------------------------------------------------------
// Write callback for HTTP token requests
// ---------------------------------------------------------------------------

static constexpr size_t kMaxTokenResponseBytes = 64 * 1024;

size_t write_callback(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    size_t bytes = size * nmemb;
    if (out->size() + bytes > kMaxTokenResponseBytes)
        return 0;
    out->append(ptr, bytes);
    return bytes;
}

static bool is_safe_tenant_id(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Minimal JSON value extractor -- pulls the string value for a given key
// from a flat JSON object.  No dependency on a JSON library.
// ---------------------------------------------------------------------------

static std::string json_extract(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size()) return {};
    if (json[pos] == '"') {
        ++pos;
        auto end = json.find('"', pos);
        if (end == std::string::npos) return {};
        return json.substr(pos, end - pos);
    }
    // Bare value (number, boolean, null)
    auto end = pos;
    while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != ' ' && json[end] != '\n')
        ++end;
    return json.substr(pos, end - pos);
}

// ---------------------------------------------------------------------------
// Simple OAuth2 token cache (one per provider/clientId combo)
// ---------------------------------------------------------------------------

struct TokenCacheEntry {
    std::string accessToken;
    time_t expiresAt = 0;
};

static std::mutex g_tokenCacheMtx;
static std::string g_cachedKey;
static TokenCacheEntry g_cachedToken;

static std::string get_cached_token(const std::string& cacheKey) {
    std::lock_guard<std::mutex> lk(g_tokenCacheMtx);
    if (cacheKey == g_cachedKey && g_cachedToken.expiresAt > time(nullptr) + 60)
        return g_cachedToken.accessToken;
    return {};
}

static void set_cached_token(const std::string& cacheKey, const std::string& token, int expiresIn) {
    std::lock_guard<std::mutex> lk(g_tokenCacheMtx);
    g_cachedKey = cacheKey;
    g_cachedToken.accessToken = token;
    g_cachedToken.expiresAt = time(nullptr) + expiresIn;
}

static void invalidate_cached_token(const std::string& cacheKey) {
    std::lock_guard<std::mutex> lk(g_tokenCacheMtx);
    if (cacheKey == g_cachedKey) {
        g_cachedToken.accessToken.clear();
        g_cachedToken.expiresAt = 0;
    }
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// Smtp::acquireOAuth2Token  --  Client Credentials grant
// ---------------------------------------------------------------------------

std::string Smtp::acquireOAuth2Token(const Config& cfg, std::string& outError) {
    outError.clear();

    if (cfg.oauthClientId.empty() || cfg.oauthClientSecret.empty()) {
        outError = "OAuth2 client ID and client secret are required.";
        return {};
    }

    std::string cacheKey = cfg.oauthProvider + "|" + cfg.oauthClientId;
    std::string cached = get_cached_token(cacheKey);
    if (!cached.empty()) return cached;

    ensure_curl_init();
    CURL* curl = curl_easy_init();
    if (!curl) { outError = "curl_easy_init failed for OAuth2 token request"; return {}; }

    std::string tokenUrl;
    std::string postFields;

    auto escape_or_fail = [&](const std::string& s) -> std::string {
        char* esc = curl_easy_escape(curl, s.c_str(), (int)s.size());
        if (!esc) return {};
        std::string out(esc);
        curl_free(esc);
        return out;
    };

    if (cfg.oauthProvider == "google") {
        tokenUrl = "https://oauth2.googleapis.com/token";
        std::string cid  = escape_or_fail(cfg.oauthClientId);
        std::string csec = escape_or_fail(cfg.oauthClientSecret);
        if (cid.empty() || csec.empty()) {
            outError = "Failed to URL-encode OAuth2 credentials.";
            curl_easy_cleanup(curl);
            return {};
        }
        postFields = std::string("grant_type=client_credentials")
            + "&client_id=" + cid
            + "&client_secret=" + csec
            + "&scope=https%3A%2F%2Fmail.google.com%2F";
    } else {
        // Default: Microsoft (Azure AD)
        if (cfg.oauthTenantId.empty()) {
            outError = "OAuth2 tenant ID is required for Microsoft 365.";
            curl_easy_cleanup(curl);
            return {};
        }
        if (!is_safe_tenant_id(cfg.oauthTenantId)) {
            outError = "OAuth2 tenant ID contains invalid characters (expected UUID or domain).";
            curl_easy_cleanup(curl);
            return {};
        }
        tokenUrl = "https://login.microsoftonline.com/" + cfg.oauthTenantId + "/oauth2/v2.0/token";
        std::string cid  = escape_or_fail(cfg.oauthClientId);
        std::string csec = escape_or_fail(cfg.oauthClientSecret);
        if (cid.empty() || csec.empty()) {
            outError = "Failed to URL-encode OAuth2 credentials.";
            curl_easy_cleanup(curl);
            return {};
        }
        postFields = std::string("grant_type=client_credentials")
            + "&client_id=" + cid
            + "&client_secret=" + csec
            + "&scope=https%3A%2F%2Foutlook.office365.com%2F.default";
    }

    std::string responseBody;
    curl_easy_setopt(curl, CURLOPT_URL, tokenUrl.c_str());
    curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, postFields.c_str());
    // Scrub the client secret from local memory now that curl has its own copy.
    for (char& c : postFields) c = '\0';
    postFields.clear();
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseBody);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        outError = std::string("OAuth2 token request failed: ") + curl_easy_strerror(res);
        curl_easy_cleanup(curl);
        return {};
    }

    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (httpCode != 200) {
        std::string errDesc = json_extract(responseBody, "error_description");
        if (errDesc.empty()) errDesc = json_extract(responseBody, "error");
        if (errDesc.empty()) errDesc = "HTTP " + std::to_string(httpCode);
        outError = "OAuth2 token request failed: " + errDesc;
        return {};
    }

    std::string accessToken = json_extract(responseBody, "access_token");
    if (accessToken.empty()) {
        outError = "OAuth2 response did not contain an access_token.";
        return {};
    }

    std::string expiresStr = json_extract(responseBody, "expires_in");
    int expiresIn = 3600;
    if (!expiresStr.empty()) {
        int v = std::atoi(expiresStr.c_str());
        if (v > 0) expiresIn = v;
    }

    set_cached_token(cacheKey, accessToken, expiresIn);
    return accessToken;
}

// ---------------------------------------------------------------------------
// Smtp::send
// ---------------------------------------------------------------------------

static Smtp::Result send_impl(const Smtp::Config& cfg, const std::string& to,
                              const std::string& subject, const std::string& body,
                              const std::string& bearerToken) {
    Smtp::Result result;

    CURL* curl = curl_easy_init();
    if (!curl) {
        result.error = "curl_easy_init failed";
        return result;
    }

    std::string url;
    if (cfg.useTls && cfg.port == "465")
        url = "smtps://" + cfg.host + ":465";
    else
        url = "smtp://" + cfg.host + ":" + cfg.port;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());

    if (cfg.useTls && cfg.port != "465")
        curl_easy_setopt(curl, CURLOPT_USE_SSL, (long)CURLUSESSL_ALL);

    if (cfg.authMethod == Smtp::AuthMethod::OAuth2) {
        curl_easy_setopt(curl, CURLOPT_USERNAME, cfg.user.c_str());
        curl_easy_setopt(curl, CURLOPT_XOAUTH2_BEARER, bearerToken.c_str());
        curl_easy_setopt(curl, CURLOPT_LOGIN_OPTIONS, "AUTH=XOAUTH2");
    } else {
        if (!cfg.user.empty()) {
            curl_easy_setopt(curl, CURLOPT_USERNAME, cfg.user.c_str());
            if (!cfg.password.empty())
                curl_easy_setopt(curl, CURLOPT_PASSWORD, cfg.password.c_str());
        }
    }

    std::string mailFrom = cfg.from.empty() ? "bsafe@localhost" : cfg.from;
    curl_easy_setopt(curl, CURLOPT_MAIL_FROM, mailFrom.c_str());

    struct curl_slist* recipients = nullptr;
    recipients = curl_slist_append(recipients, to.c_str());
    curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, recipients);

    UploadContext ctx;
    ctx.payload  = "From: " + mailFrom + "\r\n";
    ctx.payload += "To: " + to + "\r\n";
    ctx.payload += "Subject: " + subject + "\r\n";
    ctx.payload += "\r\n";
    ctx.payload += body + "\r\n";

    curl_easy_setopt(curl, CURLOPT_READFUNCTION, read_callback);
    curl_easy_setopt(curl, CURLOPT_READDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);

    CURLcode res = curl_easy_perform(curl);

    if (res == CURLE_OK) {
        result.ok = true;
    } else {
        result.error = curl_easy_strerror(res);
    }

    curl_slist_free_all(recipients);
    curl_easy_cleanup(curl);
    return result;
}

Smtp::Result Smtp::send(const Config& cfg, const std::string& to,
                        const std::string& subject, const std::string& body) {
    ensure_curl_init();

    if (cfg.authMethod != AuthMethod::OAuth2)
        return send_impl(cfg, to, subject, body, {});

    // OAuth2: acquire token, send, retry once with a fresh token on auth failure.
    std::string cacheKey = cfg.oauthProvider + "|" + cfg.oauthClientId;
    Result result;
    std::string bearerToken = acquireOAuth2Token(cfg, result.error);
    if (bearerToken.empty())
        return result;

    result = send_impl(cfg, to, subject, body, bearerToken);
    if (result.ok)
        return result;

    // CURLE_LOGIN_DENIED (67) or SMTP 535 indicates the token may be stale.
    bool isAuthError = (result.error.find("Login denied") != std::string::npos ||
                        result.error.find("login denied") != std::string::npos ||
                        result.error.find("535") != std::string::npos ||
                        result.error.find("Authentication") != std::string::npos);
    if (!isAuthError)
        return result;

    invalidate_cached_token(cacheKey);
    bearerToken = acquireOAuth2Token(cfg, result.error);
    if (bearerToken.empty())
        return result;

    return send_impl(cfg, to, subject, body, bearerToken);
}
