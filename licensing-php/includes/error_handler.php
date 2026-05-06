<?php
/**
 * BSAFE site-wide error handler.
 * Catches uncaught exceptions and fatal errors, redirects to /oops or outputs clean HTML.
 * API requests (/api/*) get JSON 500; page requests get oops redirect or self-contained oops HTML.
 * Use ?debug=1 to bypass and see raw errors.
 * Writes full dump to lic-data/oops-dump.log and activity_log when store is available.
 */
declare(strict_types=1);

if (!function_exists('app_log_error')) {
    /**
     * Write caught errors (signup, email, etc.) to app-errors.log for Admin Logs view.
     * Does not require store. Uses bsafe_data_dir or config data_dir.
     */
    function app_log_error(string $context, string $message, array $extra = []): void {
        $dataDir = $GLOBALS['bsafe_data_dir'] ?? null;
        if ($dataDir === null && defined('BSAFE_PHP_ROOT')) {
            $cfg = @(require BSAFE_PHP_ROOT . DIRECTORY_SEPARATOR . 'config.php');
            $dataDir = $cfg['data_dir'] ?? (BSAFE_PHP_ROOT . DIRECTORY_SEPARATOR . 'lic-data');
        }
        if ($dataDir === null) {
            $dataDir = (__DIR__ . DIRECTORY_SEPARATOR . '..' . DIRECTORY_SEPARATOR . 'lic-data');
        }
        $dataDir = str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir);
        if (!is_dir($dataDir)) {
            @mkdir($dataDir, 0755, true);
        }
        $file = $dataDir . DIRECTORY_SEPARATOR . 'app-errors.log';
        $now = gmdate('Y-m-d\TH:i:s\Z');
        $dump = array_merge(['ts' => $now, 'context' => $context, 'message' => $message, 'path' => $_SERVER['REQUEST_URI'] ?? '?', 'ip' => $_SERVER['REMOTE_ADDR'] ?? '?'], $extra);
        $line = $now . ' [' . $context . '] ' . json_encode($dump, JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE) . "\n";
        @file_put_contents($file, $line, FILE_APPEND | LOCK_EX);
    }
}

if (!function_exists('bsafe_oops_debug_enabled')) {
    /**
     * Verbose oops dumps (full stack traces, query strings, referers) only run
     * when explicitly enabled. In production we don't want detailed crash
     * dumps on disk: even though lic-data/ is denied via .htaccess, a single
     * misconfigured host or backup leak then exposes stack traces with file
     * paths, line numbers, and source context. Operators that need a deep
     * trace can flip the switch temporarily.
     */
    function bsafe_oops_debug_enabled(): bool {
        if (getenv('BSAFE_DEBUG') === '1') {
            return true;
        }
        $store = $GLOBALS['bsafe_store'] ?? null;
        if ($store instanceof LicensingStorageInterface && method_exists($store, 'getSiteSetting')) {
            try {
                $v = (string) ($store->getSiteSetting('oops_verbose_dump') ?? '');
                if ($v === '1' || strtolower($v) === 'true' || strtolower($v) === 'on') {
                    return true;
                }
            } catch (Throwable $e) { /* ignore */ }
        }
        return false;
    }
}

if (!function_exists('bsafe_oops_dump')) {
    /**
     * Write a single error line to oops-dump.log. By default the line is
     * minimal (timestamp, kind, IP, sanitized URL path, message); the full
     * trace / referer / query string only get written when verbose dumping
     * is enabled (BSAFE_DEBUG=1 or oops_verbose_dump site setting).
     */
    function bsafe_oops_dump(string $kind, string $message, array $extra = []): void {
        $dataDir = $GLOBALS['bsafe_data_dir'] ?? (defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__) . DIRECTORY_SEPARATOR . 'lic-data';
        if (!is_dir($dataDir)) {
            @mkdir($dataDir, 0755, true);
        }
        $file = $dataDir . DIRECTORY_SEPARATOR . 'oops-dump.log';
        $now = gmdate('Y-m-d\TH:i:s\Z');
        // Strip query string from URI for the minimal record so we don't log
        // ?ticket=... / ?token=... / ?email=... by accident.
        $rawPath = $_SERVER['REQUEST_URI'] ?? $_SERVER['PHP_SELF'] ?? '?';
        $pathOnly = ($q = strpos($rawPath, '?')) !== false ? substr($rawPath, 0, $q) : $rawPath;
        $verbose = bsafe_oops_debug_enabled();
        $dump = [
            'ts' => $now,
            'kind' => $kind,
            'message' => $verbose ? $message : substr($message, 0, 200),
            'path' => $pathOnly,
            'method' => $_SERVER['REQUEST_METHOD'] ?? '?',
            'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
        ];
        if ($verbose) {
            $dump['user_agent'] = $_SERVER['HTTP_USER_AGENT'] ?? '';
            $dump['query'] = $_SERVER['QUERY_STRING'] ?? '';
            $dump['referer'] = $_SERVER['HTTP_REFERER'] ?? '';
            $dump = array_merge($dump, $extra);
        } else {
            // Keep file/line for grepping later but drop trace, class, and any
            // caller-supplied opaque blob that may contain sensitive data.
            if (isset($extra['file'])) {
                $dump['file'] = basename((string) $extra['file']);
            }
            if (isset($extra['line'])) {
                $dump['line'] = (int) $extra['line'];
            }
        }
        $line = $now . ' [' . $kind . '] ' . json_encode($dump, JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE) . "\n";
        @file_put_contents($file, $line, FILE_APPEND | LOCK_EX);
    }
}

if (!function_exists('bsafe_request_prefers_html')) {
    /**
     * Decide whether the current request looks like a real browser navigation
     * (address bar, link click, bookmark) rather than a programmatic API call.
     *
     * Used by bsafe_api_error() so that broken links to /api/* render a
     * friendly HTML page instead of dumping `{"error":"..."}` into the
     * viewport. The negotiation rules are deliberately conservative:
     *
     *   - non-GET / non-HEAD    -> not browser navigation (forms, fetch, etc.)
     *   - X-Requested-With set  -> XHR / library, even from a browser
     *   - Accept: application/json (and not text/html) -> API client
     *   - Accept contains text/html -> browser navigation
     *   - Sec-Fetch-Mode: navigate (or nested-navigate) -> real tab/window
     *     navigation; used even when Accept is only star-slash-star (in-app
     *     browsers, mail clients). fetch() uses cors, not navigate.
     *   - Accept star-slash-star or empty, and no Sec-Fetch -> treat as API
     *     (curl, WinHTTP, older clients).
     */
    function bsafe_request_prefers_html(): bool {
        $method = strtoupper((string) ($_SERVER['REQUEST_METHOD'] ?? 'GET'));
        if ($method !== 'GET' && $method !== 'HEAD') {
            return false;
        }
        if (!empty($_SERVER['HTTP_X_REQUESTED_WITH'])) {
            return false;
        }
        $accept = (string) ($_SERVER['HTTP_ACCEPT'] ?? '');

        // Pure JSON clients (explicit Accept, no HTML, no wildcard)
        $hasJson = stripos($accept, 'application/json') !== false;
        $hasHtml = stripos($accept, 'text/html') !== false
            || stripos($accept, 'application/xhtml+xml') !== false;
        $hasWildcard = stripos($accept, '*/*') !== false || trim($accept) === '' || $accept === '*';
        if ($hasJson && !$hasHtml && !$hasWildcard) {
            return false;
        }

        // Chromium / Firefox / Safari: top-level navigation sends this even when
        // Accept is only */* (common in embedded webviews and some mail clients).
        // fetch() uses cors/same-origin, not navigate, so agents still get JSON.
        $mode = strtolower((string) ($_SERVER['HTTP_SEC_FETCH_MODE'] ?? ''));
        if (in_array($mode, ['navigate', 'nested-navigate'], true)) {
            return true;
        }

        if ($hasHtml) {
            return true;
        }

        // */* or empty Accept without Sec-Fetch (curl, WinHTTP, older stacks): API
        return false;
    }
}

if (!function_exists('bsafe_api_error')) {
    /**
     * Emit a status-coded error response that is safe for both browsers and
     * API clients. JSON for API callers; branded HTML for browser navigations.
     *
     * The HTML branch is intentionally generic (no internal detail, no echo
     * of input) so a leaked URL in a search engine or referrer header never
     * exposes more than a status code. For 401 specifically the browser is
     * redirected to /login with a return URL, matching what the page-side
     * already does.
     *
     * The $message parameter is what the API client (curl, agent, fetch)
     * sees in the JSON `error` field. The HTML page shown to a browser is
     * controlled by the $opts array so the caller can phrase the situation
     * correctly: a 403 from "missing download token" is a stale/expired
     * link (not a permissions problem), while a 403 from "you are not an
     * admin" really is an access-denied situation. Hard-coding "Access
     * denied" for every 403 reads as accusatory to a user who just clicked
     * a broken link.
     *
     * $opts keys (all optional, all strings unless noted):
     *   title        - HTML page heading (default depends on $status)
     *   html_message - body paragraph for the HTML page (default: $message)
     *   action_url   - where the primary button goes (default: site home)
     *   action_label - primary button text (default depends on $status)
     *
     * $extra keys are merged into the JSON payload (use for code/extras).
     *
     * Always exits the request.
     */
    function bsafe_api_error(int $status, string $message, ?string $code = null, array $extra = [], array $opts = []): void {
        if (ob_get_level()) {
            @ob_end_clean();
        }
        $browser = bsafe_request_prefers_html();
        if (!$browser) {
            if (!headers_sent()) {
                http_response_code($status);
                header('Content-Type: application/json; charset=utf-8');
                header('X-Content-Type-Options: nosniff');
            }
            $payload = ['error' => $message];
            if ($code !== null && $code !== '') {
                $payload['code'] = $code;
            }
            if ($status === 401) {
                $payload['unauthorized'] = true;
            }
            foreach ($extra as $k => $v) {
                if (!isset($payload[$k])) {
                    $payload[$k] = $v;
                }
            }
            echo json_encode($payload);
            exit;
        }

        $basePath = $GLOBALS['basePath'] ?? '';
        $base = $basePath ? rtrim($basePath, '/') : '';

        if ($status === 401) {
            $rawTarget = (string) ($_SERVER['REQUEST_URI'] ?? '/');
            if (function_exists('validation_redirect_path')) {
                $candidate = $rawTarget !== '' ? $rawTarget : '/';
                $checked = validation_redirect_path($candidate);
                $returnTo = $checked ?: '/account';
            } else {
                $returnTo = strpos($rawTarget, '/api/') === 0 ? '/account' : $rawTarget;
            }
            $loginUrl = ($base !== '' ? $base : '') . '/login?redirect=' . rawurlencode($returnTo);
            if (!headers_sent()) {
                http_response_code(302);
                header('Location: ' . $loginUrl);
            }
            echo '<!DOCTYPE html><html><head><meta charset="utf-8"><title>Sign in</title></head><body><p><a href="' . htmlspecialchars($loginUrl, ENT_QUOTES, 'UTF-8') . '">Please sign in to continue.</a></p></body></html>';
            exit;
        }

        $defaults = [
            400 => ['Link not valid', 'This link is not valid. Please check the URL or return to the home page.', 'Go home'],
            403 => ['Access denied', 'You do not have permission to view this page.', 'Go home'],
            404 => ['Not found', 'The page you were looking for could not be found.', 'Go home'],
            429 => ['Too many requests', 'Please wait a moment and try again.', 'Go home'],
            500 => ['Something went wrong', 'A server error occurred. Please try again.', 'Go home'],
            502 => ['Service unavailable', 'A required upstream service is unavailable. Please try again shortly.', 'Go home'],
            503 => ['Service unavailable', 'The service is temporarily unavailable. Please try again shortly.', 'Go home'],
        ];
        [$defTitle, $defMsg, $defLabel] = $defaults[$status] ?? ['Something went wrong', 'An unexpected error occurred.', 'Go home'];

        $homeUrl = $base !== '' ? $base . '/' : '/';
        $title = isset($opts['title']) ? (string) $opts['title'] : $defTitle;
        $bodyMessage = isset($opts['html_message']) ? (string) $opts['html_message'] : $defMsg;
        $actionUrl = isset($opts['action_url']) ? (string) $opts['action_url'] : $homeUrl;
        $actionLabel = isset($opts['action_label']) ? (string) $opts['action_label'] : $defLabel;

        if ($status >= 500) {
            // 5xx still routes through the dedicated oops page (which logs out
            // for safety) when the caller hasn't overridden the messaging.
            // If they DID override, render their custom card instead so the
            // user gets the tailored explanation.
            if (!isset($opts['title']) && !isset($opts['html_message'])) {
                bsafe_oops_output('Something went wrong. Please try again or contact support.', $base, false);
                exit;
            }
        }

        bsafe_standalone_page($title, $bodyMessage, $actionUrl, $actionLabel, $base, $status);
        exit;
    }
}

if (!function_exists('bsafe_redirect_oops')) {
    /**
     * Redirect to oops page. Use when a page catches an error and wants to send the user to oops.
     */
    function bsafe_redirect_oops(string $msg = 'Something went wrong.'): void {
        bsafe_oops_dump('redirect', $msg, ['source' => 'bsafe_redirect_oops']);
        $store = $GLOBALS['bsafe_store'] ?? null;
        if ($store instanceof LicensingStorageInterface) {
            require_once __DIR__ . '/activity.php';
            activity_record($store, 'error', $_SERVER['REMOTE_ADDR'] ?? '?', $_SERVER['REQUEST_URI'] ?? '/', ['msg' => $msg, 'source' => 'redirect']);
        }
        $basePath = $GLOBALS['basePath'] ?? rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/\\');
        if ($basePath === '' || $basePath === '.') $basePath = '';
        $oopsUrl = $basePath ? rtrim($basePath, '/') . '/oops' : '/oops';
        header('Location: ' . $oopsUrl . '?msg=' . rawurlencode($msg), true, 302);
        exit;
    }
}

if (!function_exists('bsafe_oops_output')) {
    /**
     * Output oops response: redirect if possible, else self-contained HTML.
     * @param string $msg User-facing message (safe to show)
     * @param string $basePath Base path for URLs (e.g. '' or '/subdir')
     * @param bool $isApi If true, output JSON 500 instead of oops
     */
    function bsafe_oops_output(string $msg, string $basePath = '', bool $isApi = false): void {
        if ($isApi) {
            if (!headers_sent()) {
                if (ob_get_level()) ob_end_clean();
                http_response_code(500);
                header('Content-Type: application/json; charset=utf-8');
                header('X-Content-Type-Options: nosniff');
            }
            echo json_encode(['error' => 'Server error.']);
            return;
        }
        $oopsUrl = $basePath ? rtrim($basePath, '/') . '/oops' : '/oops';
        $oopsUrl .= '?msg=' . rawurlencode($msg);
        if (!headers_sent()) {
            if (ob_get_level()) ob_end_clean();
            header('Location: ' . $oopsUrl, true, 302);
            header('Content-Type: text/html; charset=utf-8');
            echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta http-equiv="refresh" content="0;url=' . htmlspecialchars($oopsUrl) . '"></head><body><p><a href="' . htmlspecialchars($oopsUrl) . '">Something went wrong. Click to continue.</a></p></body></html>';
            return;
        }
        bsafe_oops_html($msg, $basePath);
    }

    /**
     * Output a BSAFE-styled standalone page (rate limit, access denied, etc.).
     * Same dark theme and card layout as oops. Use for early-exit error pages.
     */
    function bsafe_standalone_page(string $title, string $message, string $primaryUrl, string $primaryLabel, string $basePath = '', int $httpCode = 200, string $extraHtml = ''): void {
        if (!headers_sent()) {
            http_response_code($httpCode);
            header('Content-Type: text/html; charset=utf-8');
            header('X-Content-Type-Options: nosniff');
        }
        $base = $basePath ? rtrim($basePath, '/') . '/' : '/';
        $logoUrl = $base . 'images/banner-main.png';
        $safeMsg = htmlspecialchars($message, ENT_QUOTES, 'UTF-8');
        $safeTitle = htmlspecialchars($title, ENT_QUOTES, 'UTF-8');
        $n = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
        $css = 'body{font-family:system-ui,sans-serif;margin:0;background:#0b0f19;color:#d1d5db;min-height:100vh;display:flex;flex-direction:column;align-items:center;justify-content:center;padding:2rem;box-sizing:border-box}.standalone-brand{display:block;margin-bottom:1.5rem;text-decoration:none}.standalone-brand img{width:200px;height:auto;display:block}.wrap{max-width:420px;width:100%;text-align:center}.card{background:#111827;border:1px solid #1f2937;border-radius:.75rem;padding:2rem}.oops-title{font-size:1.5rem;color:#7aa2f7;margin:0 0 .5rem}.oops-detail{color:#9ca3af;font-size:.9rem;line-height:1.5;margin-bottom:1.25rem}.oops-actions{display:flex;flex-wrap:wrap;gap:.5rem;justify-content:center}.btn{padding:.6rem 1.25rem;background:#2563eb;color:#fff;border:0;border-radius:.4rem;font-size:.9rem;text-decoration:none;display:inline-block}.btn:hover{background:#1d4ed8}';
        $logoHtml = '<a href="' . htmlspecialchars($primaryUrl) . '" class="standalone-brand"><img src="' . htmlspecialchars($logoUrl) . '" alt="BSAFE" width="200" height="40"></a>';
        echo '<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><meta name="theme-color" content="#0b0f19"><title>' . $safeTitle . ' - BSAFE</title><style' . $n . '>' . $css . '</style></head><body>' . $logoHtml . '<div class="wrap"><div class="card"><h1 class="oops-title">' . $safeTitle . '</h1><p class="oops-detail">' . $safeMsg . '</p>' . $extraHtml . '<div class="oops-actions"><a href="' . htmlspecialchars($primaryUrl) . '" class="btn">' . htmlspecialchars($primaryLabel) . '</a></div></div></div></body></html>';
    }

    /**
     * Output self-contained oops HTML (no redirect, no layout includes).
     * Used when headers already sent (e.g. fatal after partial output).
     */
    function bsafe_oops_html(string $msg, string $basePath = ''): void {
        $base = $basePath ? rtrim($basePath, '/') . '/' : '/';
        $logoUrl = $base . 'images/banner-main.png';
        $homeUrl = $base ? $base : '/';
        $loginUrl = $base ? $base . 'login' : '/login';
        $safeMsg = htmlspecialchars($msg, ENT_QUOTES, 'UTF-8');
        $n = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
        $css = 'body{font-family:system-ui,sans-serif;margin:0;background:#0b0f19;color:#d1d5db;min-height:100vh;display:flex;flex-direction:column;align-items:center;justify-content:center;padding:2rem;box-sizing:border-box}.oops-brand{margin-bottom:1.5rem}.oops-brand img{width:200px;height:auto;display:block}.wrap{min-height:60vh;display:flex;align-items:center;justify-content:center;padding:2rem;font-family:system-ui,sans-serif;background:#0b0f19;color:#d1d5db;margin:0}.card{max-width:420px;text-align:center;background:#111827;border:1px solid #1f2937;border-radius:.75rem;padding:2rem}.oops-title{font-size:1.75rem;color:#7aa2f7;margin:0 0 .5rem}.oops-lead{color:#a9b1d6;margin-bottom:.75rem}.oops-detail{color:#6b7280;font-size:.9rem;margin-bottom:1.5rem}.oops-actions{display:flex;flex-wrap:wrap;gap:.5rem;justify-content:center}.btn{padding:.6rem 1.25rem;background:#2563eb;color:#fff;border:0;border-radius:.4rem;cursor:pointer;font-size:.9rem;text-decoration:none;display:inline-block}.btn-outline{background:transparent;border:1px solid #374151;color:#9ca3af}.btn-outline:hover{color:#fff;border-color:#6b7280}';
        $logoHtml = '<a href="' . htmlspecialchars($homeUrl) . '" class="oops-brand"><img src="' . htmlspecialchars($logoUrl) . '" alt="BSAFE" width="200" height="40"></a>';
        echo '<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>BSAFE Oops</title><style' . $n . '>' . $css . '</style></head><body>' . $logoHtml . '<div class="wrap"><div class="card"><h1 class="oops-title">BSAFE Oops</h1><p class="oops-lead">Something went wrong. We have logged you out for security.</p><p class="oops-detail">' . $safeMsg . '</p><div class="oops-actions"><a href="' . htmlspecialchars($homeUrl) . '" class="btn">Go home</a><a href="' . htmlspecialchars($loginUrl) . '" class="btn btn-outline">Sign in again</a></div></div></div></body></html>';
    }
}

/**
 * Install global exception and shutdown handlers.
 * Call early in index.php after path resolution.
 * ?debug=1 bypass only when localhost or BSAFE_DEBUG env.
 */
function bsafe_oops_install(string $path, string $basePath): void {
    $isApi = (strpos($path, '/api/') === 0);
    $basePath = rtrim($basePath, '/');
    $allowDebug = in_array($_SERVER['REMOTE_ADDR'] ?? '', ['127.0.0.1', '::1'], true) || !empty(getenv('BSAFE_DEBUG'));

    set_exception_handler(function (Throwable $e) use ($isApi, $basePath, $path, $allowDebug): void {
        if ($allowDebug && !empty($_GET['debug'])) {
            throw $e;
        }
        $msg = $e->getMessage();
        $file = $e->getFile();
        $line = $e->getLine();
        $trace = $e->getTraceAsString();
        // Trace is large and reveals source paths / call shapes. Only emit it
        // through error_log() when verbose dumping is enabled; otherwise keep
        // the stderr / php-error.log line tight so we don't fan out internals.
        if (bsafe_oops_debug_enabled()) {
            error_log('BSAFE uncaught exception: ' . $msg . ' in ' . $file . ':' . $line . "\n" . $trace);
        } else {
            error_log('BSAFE uncaught exception: ' . get_class($e) . ' in ' . basename($file) . ':' . $line);
        }
        bsafe_oops_dump('exception', $msg, [
            'file' => $file,
            'line' => $line,
            'trace' => $trace,
            'class' => get_class($e),
        ]);
        $store = $GLOBALS['bsafe_store'] ?? null;
        if ($store instanceof LicensingStorageInterface) {
            require_once __DIR__ . '/activity.php';
            activity_record($store, 'error', $_SERVER['REMOTE_ADDR'] ?? '?', $_SERVER['REQUEST_URI'] ?? $path, [
                'msg' => $msg,
                'file' => $file,
                'line' => $line,
                'source' => 'exception',
            ]);
        }
        $onOopsPage = (strpos($path, '/oops') !== false);
        if ($onOopsPage) {
            bsafe_oops_html('Something went wrong. Please try again or contact support.', $basePath);
            exit(1);
        }
        bsafe_oops_output('Something went wrong. Please try again or contact support.', $basePath, $isApi);
        exit(1);
    });

    register_shutdown_function(function () use ($isApi, $basePath, $allowDebug): void {
        if (($allowDebug && !empty($_GET['debug'])) || $isApi) {
            return;
        }
        $err = error_get_last();
        if ($err === null || !in_array($err['type'], [E_ERROR, E_PARSE, E_CORE_ERROR, E_COMPILE_ERROR], true)) {
            return;
        }
        $msg = $err['message'] . ' in ' . $err['file'] . ':' . $err['line'];
        error_log('BSAFE fatal error: ' . $msg);
        bsafe_oops_dump('fatal', $err['message'], [
            'file' => $err['file'],
            'line' => $err['line'],
            'type' => $err['type'],
        ]);
        $store = $GLOBALS['bsafe_store'] ?? null;
        if ($store instanceof LicensingStorageInterface) {
            require_once __DIR__ . '/activity.php';
            activity_record($store, 'error', $_SERVER['REMOTE_ADDR'] ?? '?', $_SERVER['REQUEST_URI'] ?? '/', [
                'msg' => $err['message'],
                'file' => $err['file'],
                'line' => $err['line'],
                'source' => 'fatal',
            ]);
        }
        bsafe_oops_output('A server error occurred. Please try again.', $basePath, $isApi);
    });
}
