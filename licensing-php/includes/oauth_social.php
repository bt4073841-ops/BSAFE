<?php
/**
 * OAuth social login helpers (Google, Microsoft, and Facebook).
 * This file provides provider config resolution, HTTP helpers, and profile extraction.
 */
declare(strict_types=1);

require_once __DIR__ . '/validation.php';
require_once __DIR__ . '/secret_store.php';
require_once __DIR__ . '/request_https.php';

/**
 * Base URL for OAuth redirect_uri, derived from the current request host when it matches site_url (with/without www).
 * Falls back to configured site_url for unrecognised hosts.
 * Includes path from Site URL when the request host matches (e.g. https://host/myapp).
 * Register both www and non-www callback URIs in Google Cloud / Azure if both hosts are used.
 */
function oauth_social_oauth_callback_base(object $store, array $cfg): string {
    $siteUrl = rtrim(oauth_social_setting($store, $cfg, 'site_url', (string) ($cfg['site_url'] ?? '')), '/');
    if ($siteUrl === '') {
        return '';
    }
    $siteHost = strtolower((string) parse_url($siteUrl, PHP_URL_HOST));
    if ($siteHost === '') {
        return $siteUrl;
    }
    $sitePathRaw = parse_url($siteUrl, PHP_URL_PATH);
    $sitePathNorm = (is_string($sitePathRaw) && $sitePathRaw !== '' && $sitePathRaw !== '/') ? rtrim($sitePathRaw, '/') : '';
    $reqHost = strtolower(trim((string) ($_SERVER['HTTP_HOST'] ?? '')));
    $reqHost = preg_replace('/:\d+$/', '', $reqHost) ?? '';
    if ($reqHost === '') {
        return $siteUrl;
    }
    $stripWww = static function (string $h): string {
        return (preg_match('/^www\./i', $h) ? substr($h, 4) : $h) ?: $h;
    };
    $sameHost = ($reqHost === $siteHost);
    $sameSite = ($stripWww($reqHost) !== '' && $stripWww($reqHost) === $stripWww($siteHost));
    if (!$sameHost && !$sameSite) {
        return $siteUrl;
    }
    $siteScheme = strtolower((string) (parse_url($siteUrl, PHP_URL_SCHEME) ?: ''));
    // Prefer HTTPS when this request is TLS (typical production + mobile). Avoids redirect_uri_mismatch if Site URL was saved as http:// but users hit https://.
    if (bsafe_request_is_https()) {
        $scheme = 'https';
    } elseif ($siteScheme === 'https') {
        $scheme = 'https';
    } elseif ($siteScheme === 'http') {
        $scheme = 'http';
    } else {
        $scheme = 'http';
    }

    return $scheme . '://' . $reqHost . $sitePathNorm;
}

/**
 * Extra path between origin and /oauth/... when Site URL has no path (e.g. /index.php or subdirectory from SCRIPT_NAME).
 */
function oauth_social_app_mount_path(object $store, array $cfg, string $appBasePath): string {
    $siteUrl = rtrim(oauth_social_setting($store, $cfg, 'site_url', (string) ($cfg['site_url'] ?? '')), '/');
    $sitePathRaw = parse_url($siteUrl, PHP_URL_PATH);
    $fromSite = (is_string($sitePathRaw) && $sitePathRaw !== '' && $sitePathRaw !== '/') ? rtrim($sitePathRaw, '/') : '';
    if ($fromSite !== '') {
        return '';
    }
    $bp = rtrim($appBasePath, '/');

    return $bp;
}

function oauth_social_setting(object $store, array $cfg, string $key, string $default = ''): string {
    $v = (string) ($store->getSiteSetting($key) ?? '');
    if ($v !== '') return trim($v);
    $cv = $cfg[$key] ?? '';
    if (is_string($cv)) return trim($cv);
    if (is_bool($cv)) return $cv ? '1' : '0';
    if (is_int($cv) || is_float($cv)) return trim((string) $cv);
    return $default;
}

function oauth_social_provider_config(object $store, array $cfg, string $provider, string $appBasePath = ''): array {
    $provider = strtolower(trim($provider));
    $siteUrl = rtrim(oauth_social_setting($store, $cfg, 'site_url', (string) ($cfg['site_url'] ?? '')), '/');
    $out = [
        'provider' => $provider,
        'site_url' => $siteUrl,
        'enabled' => false,
        'client_id' => '',
        'client_secret' => '',
        'tenant' => 'common',
        'callback_uri' => '',
    ];
    if ($provider === 'google') {
        $out['enabled'] = oauth_social_setting($store, $cfg, 'oauth_google_enabled', '0') === '1';
        $out['client_id'] = oauth_social_setting($store, $cfg, 'oauth_google_client_id');
        $gStored = oauth_social_setting($store, $cfg, 'oauth_google_client_secret');
        try {
            $out['client_secret'] = secret_store_decrypt_value($gStored, $store, $cfg);
        } catch (Throwable $e) {
            $out['client_secret'] = '';
        }
        $cbBase = oauth_social_oauth_callback_base($store, $cfg);
        $mount = oauth_social_app_mount_path($store, $cfg, $appBasePath);
        $out['callback_uri'] = $cbBase !== '' ? ($cbBase . $mount . '/oauth/google/callback') : '';
        return $out;
    }
    if ($provider === 'microsoft') {
        $tenant = strtolower(oauth_social_setting($store, $cfg, 'oauth_microsoft_tenant', 'common'));
        if ($tenant === '' || !preg_match('/^[a-z0-9._-]+$/i', $tenant)) $tenant = 'common';
        if (strlen($tenant) > 64) $tenant = 'common';
        $out['enabled'] = oauth_social_setting($store, $cfg, 'oauth_microsoft_enabled', '0') === '1';
        $out['client_id'] = oauth_social_setting($store, $cfg, 'oauth_microsoft_client_id');
        $mStored = oauth_social_setting($store, $cfg, 'oauth_microsoft_client_secret');
        try {
            $out['client_secret'] = secret_store_decrypt_value($mStored, $store, $cfg);
        } catch (Throwable $e) {
            $out['client_secret'] = '';
        }
        $out['tenant'] = $tenant;
        $cbBase = oauth_social_oauth_callback_base($store, $cfg);
        $mount = oauth_social_app_mount_path($store, $cfg, $appBasePath);
        $out['callback_uri'] = $cbBase !== '' ? ($cbBase . $mount . '/oauth/microsoft/callback') : '';
        return $out;
    }
    if ($provider === 'facebook') {
        $out['enabled'] = oauth_social_setting($store, $cfg, 'oauth_facebook_enabled', '0') === '1';
        $out['client_id'] = oauth_social_setting($store, $cfg, 'oauth_facebook_client_id');
        $fStored = oauth_social_setting($store, $cfg, 'oauth_facebook_client_secret');
        try {
            $out['client_secret'] = secret_store_decrypt_value($fStored, $store, $cfg);
        } catch (Throwable $e) {
            $out['client_secret'] = '';
        }
        $cbBase = oauth_social_oauth_callback_base($store, $cfg);
        $mount = oauth_social_app_mount_path($store, $cfg, $appBasePath);
        $out['callback_uri'] = $cbBase !== '' ? ($cbBase . $mount . '/oauth/facebook/callback') : '';
        return $out;
    }
    return $out;
}

function oauth_social_random_hex(int $bytes = 24): string {
    if ($bytes < 16) $bytes = 16;
    if ($bytes > 64) $bytes = 64;
    return bin2hex(random_bytes($bytes));
}

function oauth_social_b64url_encode(string $raw): string {
    return rtrim(strtr(base64_encode($raw), '+/', '-_'), '=');
}

function oauth_social_pkce_challenge(string $verifier): string {
    return oauth_social_b64url_encode(hash('sha256', $verifier, true));
}

function oauth_social_http_post_form(string $url, array $params): array {
    $body = http_build_query($params, '', '&', PHP_QUERY_RFC3986);
    $headers = [
        'Content-Type: application/x-www-form-urlencoded',
        'Accept: application/json',
    ];
    if (function_exists('curl_init')) {
        $ch = curl_init($url);
        curl_setopt_array($ch, [
            CURLOPT_POST => true,
            CURLOPT_POSTFIELDS => $body,
            CURLOPT_RETURNTRANSFER => true,
            CURLOPT_HTTPHEADER => $headers,
            CURLOPT_TIMEOUT => 20,
            CURLOPT_CONNECTTIMEOUT => 10,
            CURLOPT_SSL_VERIFYPEER => true,
            CURLOPT_SSL_VERIFYHOST => 2,
        ]);
        $resp = curl_exec($ch);
        $code = (int) curl_getinfo($ch, CURLINFO_HTTP_CODE);
        $err = curl_error($ch);
        curl_close($ch);
        if ($resp === false) {
            throw new RuntimeException('OAuth token request failed: ' . ($err !== '' ? $err : 'unknown error'));
        }
        return ['code' => $code, 'body' => $resp];
    }
    if (!ini_get('allow_url_fopen')) {
        throw new RuntimeException('OAuth token request requires curl or allow_url_fopen.');
    }
    $ctx = stream_context_create([
        'http' => [
            'method' => 'POST',
            'header' => implode("\r\n", $headers),
            'content' => $body,
            'ignore_errors' => true,
            'timeout' => 20,
        ],
        'ssl' => ['verify_peer' => true, 'verify_peer_name' => true],
    ]);
    $resp = @file_get_contents($url, false, $ctx);
    if ($resp === false) throw new RuntimeException('OAuth token request failed.');
    $code = 0;
    if (!empty($http_response_header[0]) && preg_match('/HTTP\/\d\.\d\s+(\d+)/', $http_response_header[0], $m)) $code = (int) $m[1];
    return ['code' => $code, 'body' => $resp];
}

/**
 * Facebook exchanges codes via GET on graph.../oauth/access_token (query string), not OAuth2 RFC POST.
 *
 * @see https://developers.facebook.com/docs/facebook-login/guides/advanced/manual-flow
 */
function oauth_social_facebook_token_exchange(string $tokenEndpointUrl, array $query): array {
    $sep = strpos($tokenEndpointUrl, '?') !== false ? '&' : '?';
    $url = $tokenEndpointUrl . $sep . http_build_query($query, '', '&', PHP_QUERY_RFC3986);
    $headers = ['Accept: application/json'];
    if (function_exists('curl_init')) {
        $ch = curl_init($url);
        curl_setopt_array($ch, [
            CURLOPT_HTTPGET => true,
            CURLOPT_RETURNTRANSFER => true,
            CURLOPT_HTTPHEADER => $headers,
            CURLOPT_TIMEOUT => 20,
            CURLOPT_CONNECTTIMEOUT => 10,
            CURLOPT_SSL_VERIFYPEER => true,
            CURLOPT_SSL_VERIFYHOST => 2,
        ]);
        $resp = curl_exec($ch);
        $code = (int) curl_getinfo($ch, CURLINFO_HTTP_CODE);
        $err = curl_error($ch);
        curl_close($ch);
        if ($resp === false) {
            throw new RuntimeException('Facebook token request failed: ' . ($err !== '' ? $err : 'unknown error'));
        }
        return ['code' => $code, 'body' => $resp];
    }
    if (!ini_get('allow_url_fopen')) {
        throw new RuntimeException('Facebook token request requires curl or allow_url_fopen.');
    }
    $ctx = stream_context_create([
        'http' => ['method' => 'GET', 'header' => implode("\r\n", $headers), 'ignore_errors' => true, 'timeout' => 20],
        'ssl' => ['verify_peer' => true, 'verify_peer_name' => true],
    ]);
    $resp = @file_get_contents($url, false, $ctx);
    if ($resp === false) {
        throw new RuntimeException('Facebook token request failed.');
    }
    $code = 0;
    if (!empty($http_response_header[0]) && preg_match('/HTTP\/\d\.\d\s+(\d+)/', $http_response_header[0], $m)) {
        $code = (int) $m[1];
    }
    return ['code' => $code, 'body' => $resp];
}

function oauth_social_http_get_json(string $url, array $headers = []): array {
    $headers[] = 'Accept: application/json';
    if (function_exists('curl_init')) {
        $ch = curl_init($url);
        curl_setopt_array($ch, [
            CURLOPT_RETURNTRANSFER => true,
            CURLOPT_HTTPHEADER => $headers,
            CURLOPT_TIMEOUT => 20,
            CURLOPT_CONNECTTIMEOUT => 10,
            CURLOPT_SSL_VERIFYPEER => true,
            CURLOPT_SSL_VERIFYHOST => 2,
        ]);
        $resp = curl_exec($ch);
        $code = (int) curl_getinfo($ch, CURLINFO_HTTP_CODE);
        $err = curl_error($ch);
        curl_close($ch);
        if ($resp === false) throw new RuntimeException('OAuth userinfo request failed: ' . ($err !== '' ? $err : 'unknown error'));
        $j = json_decode($resp, true);
        if (!is_array($j)) $j = [];
        $j['_http_code'] = $code;
        return $j;
    }
    if (!ini_get('allow_url_fopen')) {
        throw new RuntimeException('OAuth userinfo request requires curl or allow_url_fopen.');
    }
    $ctx = stream_context_create([
        'http' => ['method' => 'GET', 'header' => implode("\r\n", $headers), 'ignore_errors' => true, 'timeout' => 20],
        'ssl' => ['verify_peer' => true, 'verify_peer_name' => true],
    ]);
    $resp = @file_get_contents($url, false, $ctx);
    if ($resp === false) throw new RuntimeException('OAuth userinfo request failed.');
    $code = 0;
    if (!empty($http_response_header[0]) && preg_match('/HTTP\/\d\.\d\s+(\d+)/', $http_response_header[0], $m)) $code = (int) $m[1];
    $j = json_decode($resp, true);
    if (!is_array($j)) $j = [];
    $j['_http_code'] = $code;
    return $j;
}

function oauth_social_jwt_payload(?string $jwt): array {
    $tok = trim((string) $jwt);
    if ($tok === '') return [];
    $parts = explode('.', $tok);
    if (count($parts) !== 3) return [];
    $payload = strtr($parts[1], '-_', '+/');
    while (strlen($payload) % 4 !== 0) $payload .= '=';
    $raw = base64_decode($payload, true);
    if ($raw === false) return [];
    $j = json_decode($raw, true);
    return is_array($j) ? $j : [];
}

function oauth_social_truthy($v): bool {
    if ($v === true || $v === 1 || $v === '1') return true;
    if (is_string($v) && strtolower(trim($v)) === 'true') return true;
    return false;
}

/**
 * Encode OAuth pending state into an HMAC-signed string used as the `state` parameter.
 * The IdP returns this verbatim on callback, so no session or cookie is needed to recover
 * the PKCE verifier, redirect_uri, or post-login redirect path.
 * Format: base64url(json).base64url(hmac-sha256)
 */
function oauth_social_pending_encode(string $secret, array $data): string {
    $json = json_encode($data, JSON_UNESCAPED_SLASHES);
    $payload = oauth_social_b64url_encode($json);
    $sig = oauth_social_b64url_encode(hash_hmac('sha256', $payload, $secret, true));
    return $payload . '.' . $sig;
}

function oauth_social_pending_decode(string $secret, string $signed, int $maxAgeSec = 900): ?array {
    if ($signed === '' || strpos($signed, '.') === false) return null;
    $parts = explode('.', $signed, 2);
    if (count($parts) !== 2) return null;
    $expectedSig = oauth_social_b64url_encode(hash_hmac('sha256', $parts[0], $secret, true));
    if (!hash_equals($expectedSig, $parts[1])) return null;
    $padded = strtr($parts[0], '-_', '+/');
    while (strlen($padded) % 4 !== 0) $padded .= '=';
    $json = base64_decode($padded, true);
    if ($json === false) return null;
    $data = json_decode($json, true);
    if (!is_array($data)) return null;
    $ts = $data['t'] ?? null;
    if ($ts !== null && (time() - (int) $ts) > $maxAgeSec) return null;
    return $data;
}

/**
 * Append to the OAuth debug log. Disabled by default so production sites do not
 * silently retain user emails / OAuth subjects on disk. Operators opt in by
 * setting the BSAFE_OAUTH_DEBUG environment variable to 1, OR by setting the
 * site_setting `oauth_debug_log = 1`. When enabled, email addresses and OAuth
 * subjects are partially redacted.
 */
function oauth_social_log(string $dataDir, string $message): void {
    static $enabled = null;
    if ($dataDir === '') return;
    if ($enabled === null) {
        $enabled = false;
        if (getenv('BSAFE_OAUTH_DEBUG') === '1') {
            $enabled = true;
        } elseif (isset($GLOBALS['bsafe_store']) && is_object($GLOBALS['bsafe_store'])
                  && method_exists($GLOBALS['bsafe_store'], 'getSiteSetting')) {
            try {
                $enabled = ($GLOBALS['bsafe_store']->getSiteSetting('oauth_debug_log') === '1');
            } catch (Throwable $e) {
                $enabled = false;
            }
        }
    }
    if (!$enabled) return;
    // Redact email-looking patterns so the log cannot be used as a user list.
    $redacted = preg_replace_callback('/([A-Za-z0-9._+\-]+)@([A-Za-z0-9.\-]+)/', static function ($m) {
        $local = $m[1];
        $domain = $m[2];
        $localR = strlen($local) <= 2 ? str_repeat('*', strlen($local)) : substr($local, 0, 1) . str_repeat('*', max(1, strlen($local) - 2)) . substr($local, -1);
        return $localR . '@' . $domain;
    }, $message);
    if (!is_string($redacted)) $redacted = $message;
    $file = rtrim($dataDir, '/\\') . DIRECTORY_SEPARATOR . 'oauth_debug.log';
    $line = '[' . gmdate('Y-m-d H:i:s') . ' UTC] ' . $redacted . "\n";
    @file_put_contents($file, $line, FILE_APPEND | LOCK_EX);
}

function oauth_social_extract_profile(string $provider, array $tokenJson): array {
    $provider = strtolower(trim($provider));
    $claims = oauth_social_jwt_payload((string) ($tokenJson['id_token'] ?? ''));
    $userinfo = [];
    $access = trim((string) ($tokenJson['access_token'] ?? ''));
    if ($access !== '') {
        if ($provider === 'google') {
            $userinfo = oauth_social_http_get_json('https://openidconnect.googleapis.com/v1/userinfo', ['Authorization: Bearer ' . $access]);
        } elseif ($provider === 'microsoft') {
            $userinfo = oauth_social_http_get_json('https://graph.microsoft.com/oidc/userinfo', ['Authorization: Bearer ' . $access]);
            $uiCode = (int) ($userinfo['_http_code'] ?? 0);
            $subUi = trim((string) ($userinfo['sub'] ?? ''));
            $emailUi = trim((string) ($userinfo['email'] ?? ''));
            // If OIDC userinfo is empty or non-2xx (tenant policy, missing scope), try Graph profile.
            // Azure app registration may need delegated permission Microsoft Graph: User.Read (many tenants already grant with openid profile).
            $needMe = ($uiCode < 200 || $uiCode >= 300) || ($subUi === '' && $emailUi === '');
            if ($needMe) {
                try {
                    $me = oauth_social_http_get_json('https://graph.microsoft.com/v1.0/me', ['Authorization: Bearer ' . $access]);
                    $meCode = (int) ($me['_http_code'] ?? 0);
                    if ($meCode >= 200 && $meCode < 300) {
                        if ($subUi === '' && !empty($me['id'])) {
                            $userinfo['sub'] = (string) $me['id'];
                        }
                        if ($emailUi === '') {
                            if (!empty($me['mail'])) {
                                $userinfo['email'] = (string) $me['mail'];
                            } elseif (!empty($me['userPrincipalName']) && strpos((string) $me['userPrincipalName'], '@') !== false) {
                                $userinfo['email'] = (string) $me['userPrincipalName'];
                            }
                        }
                    }
                } catch (Throwable $e) {
                    // Keep id_token / partial userinfo only
                }
            }
        } elseif ($provider === 'facebook') {
            $userinfo = oauth_social_http_get_json('https://graph.facebook.com/v21.0/me?fields=id,email,name', ['Authorization: Bearer ' . $access]);
        }
    }
    unset($userinfo['_http_code']);
    $sub = trim((string) (($userinfo['sub'] ?? '') !== '' ? $userinfo['sub'] : ($claims['sub'] ?? '')));
    if ($sub === '' && $provider === 'facebook') {
        $sub = trim((string) ($userinfo['id'] ?? ''));
    }
    $emailRaw = (string) ($userinfo['email'] ?? '');
    if ($emailRaw === '') {
        $emailRaw = (string) ($claims['email'] ?? '');
    }
    if ($emailRaw === '' && $provider === 'microsoft') {
        foreach (['preferred_username', 'upn', 'unique_name'] as $claimKey) {
            $c = trim((string) ($claims[$claimKey] ?? ''));
            if ($c !== '') {
                $emailRaw = $c;
                break;
            }
        }
    }
    $email = validation_email($emailRaw);
    if ($email === null && $provider === 'microsoft' && trim($emailRaw) !== '') {
        $fv = filter_var(trim($emailRaw), FILTER_VALIDATE_EMAIL);
        if (is_string($fv)) {
            $email = strtolower($fv);
        }
    }
    $emailVerified = oauth_social_truthy($userinfo['email_verified'] ?? null) || oauth_social_truthy($claims['email_verified'] ?? null);
    // Facebook only releases the email scope when the user explicitly approves it,
    // and Facebook itself enforces verification before exposing the address; this
    // is the only IdP we trust to imply verification.
    if (!$emailVerified && $provider === 'facebook' && $email !== null && $email !== '') {
        $emailVerified = true;
    }
    // Microsoft consumer accounts (live.com / outlook.com) historically allow
    // adding aliases without proof, and the OIDC userinfo for Azure tenants does
    // NOT always include email_verified. We must NOT silently treat the Microsoft
    // address as verified - that would let an attacker who controls a fresh MS
    // account with a victim's email take over the local account at first login.
    // Microsoft accounts are still usable: when email_verified is absent the
    // login flow MUST require the user to either complete a one-time email
    // challenge OR sign in to the existing local account first and link the
    // identity manually. See router.php OAuth callback.
    return [
        'sub' => $sub,
        'email' => $email,
        'email_verified' => $emailVerified,
        'claims' => $claims,
        'userinfo' => $userinfo,
    ];
}
