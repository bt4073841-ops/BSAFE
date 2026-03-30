<?php
/**
 * OAuth social login helpers (Google and Microsoft).
 * This file provides provider config resolution, HTTP helpers, and profile extraction.
 */
declare(strict_types=1);

require_once __DIR__ . '/validation.php';
require_once __DIR__ . '/secret_store.php';

function oauth_social_setting(object $store, array $cfg, string $key, string $default = ''): string {
    $v = (string) ($store->getSiteSetting($key) ?? '');
    if ($v !== '') return trim($v);
    $cv = $cfg[$key] ?? '';
    if (is_string($cv)) return trim($cv);
    if (is_bool($cv)) return $cv ? '1' : '0';
    if (is_int($cv) || is_float($cv)) return trim((string) $cv);
    return $default;
}

function oauth_social_provider_config(object $store, array $cfg, string $provider): array {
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
        $out['callback_uri'] = $siteUrl !== '' ? ($siteUrl . '/oauth/google/callback') : '';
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
        $out['callback_uri'] = $siteUrl !== '' ? ($siteUrl . '/oauth/microsoft/callback') : '';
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
        }
    }
    $sub = trim((string) (($userinfo['sub'] ?? '') !== '' ? $userinfo['sub'] : ($claims['sub'] ?? '')));
    $emailRaw = (string) ($userinfo['email'] ?? '');
    if ($emailRaw === '') $emailRaw = (string) ($claims['email'] ?? '');
    if ($emailRaw === '' && $provider === 'microsoft') $emailRaw = (string) ($claims['preferred_username'] ?? '');
    $email = validation_email($emailRaw);
    $emailVerified = oauth_social_truthy($userinfo['email_verified'] ?? null) || oauth_social_truthy($claims['email_verified'] ?? null);
    return [
        'sub' => $sub,
        'email' => $email,
        'email_verified' => $emailVerified,
        'claims' => $claims,
        'userinfo' => $userinfo,
    ];
}
