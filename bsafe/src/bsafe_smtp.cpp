#include "bsafe_smtp.h"

#include <curl/curl.h>

#include <cstring>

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

}  // anonymous namespace

// ---------------------------------------------------------------------------
// Smtp::send
// ---------------------------------------------------------------------------

Smtp::Result Smtp::send(const Config& cfg, const std::string& to,
                        const std::string& subject, const std::string& body) {
    ensure_curl_init();

    Result result;

    CURL* curl = curl_easy_init();
    if (!curl) {
        result.error = "curl_easy_init failed";
        return result;
    }

    // Build the SMTP URL.
    // Port 465 = implicit TLS (smtps://), others = STARTTLS over smtp://.
    std::string url;
    if (cfg.useTls && cfg.port == "465")
        url = "smtps://" + cfg.host + ":465";
    else
        url = "smtp://" + cfg.host + ":" + cfg.port;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());

    // STARTTLS for non-465 ports when TLS is requested
    if (cfg.useTls && cfg.port != "465")
        curl_easy_setopt(curl, CURLOPT_USE_SSL, (long)CURLUSESSL_ALL);

    // Auth
    if (!cfg.user.empty()) {
        curl_easy_setopt(curl, CURLOPT_USERNAME, cfg.user.c_str());
        if (!cfg.password.empty())
            curl_easy_setopt(curl, CURLOPT_PASSWORD, cfg.password.c_str());
    }

    // Envelope
    std::string mailFrom = cfg.from.empty() ? "bsafe@localhost" : cfg.from;
    curl_easy_setopt(curl, CURLOPT_MAIL_FROM, mailFrom.c_str());

    struct curl_slist* recipients = nullptr;
    recipients = curl_slist_append(recipients, to.c_str());
    curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, recipients);

    // Build RFC 822 message payload
    UploadContext ctx;
    ctx.payload  = "From: " + mailFrom + "\r\n";
    ctx.payload += "To: " + to + "\r\n";
    ctx.payload += "Subject: " + subject + "\r\n";
    ctx.payload += "\r\n";
    ctx.payload += body + "\r\n";

    curl_easy_setopt(curl, CURLOPT_READFUNCTION, read_callback);
    curl_easy_setopt(curl, CURLOPT_READDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);

    // Timeout: 30 seconds for the whole transfer
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);

    // Perform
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
