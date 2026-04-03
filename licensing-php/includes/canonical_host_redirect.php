<?php
/**
 * Optional redirect to a single canonical host (e.g. apex -> www) so OAuth redirect_uri matches IdP config.
 * Set canonical_host in config.php, BSAFE_CANONICAL_HOST in the environment, or rely on auto: if site_url's
 * host starts with www., requests to the bare domain redirect to that www host.
 */
declare(strict_types=1);

require_once __DIR__ . '/request_https.php';

/**
 * Normalize config/env value to a lowercase hostname (no port).
 */
function bsafe_canonical_host_parse(string $raw): string {
    $raw = trim($raw);
    if ($raw === '') {
        return '';
    }
    if (strpos($raw, '//') !== false) {
        $h = parse_url($raw, PHP_URL_HOST);

        return is_string($h) && $h !== '' ? strtolower(preg_replace('/:\d+$/', '', $h) ?? $h) : '';
    }

    return strtolower(preg_replace('/:\d+$/', '', $raw) ?? $raw);
}

/**
 * Effective canonical host: explicit canonical_host / env, else www host from site_url when applicable.
 */
function bsafe_canonical_host_resolve(array $cfg): string {
    $explicit = trim((string) ($cfg['canonical_host'] ?? ''));
    if ($explicit === '') {
        $explicit = trim((string) getenv('BSAFE_CANONICAL_HOST'));
    }
    if ($explicit !== '') {
        return bsafe_canonical_host_parse($explicit);
    }
    $site = trim((string) ($cfg['site_url'] ?? ''));
    if ($site === '') {
        return '';
    }
    $host = strtolower((string) parse_url($site, PHP_URL_HOST));
    $host = preg_replace('/:\d+$/', '', $host) ?? '';
    if ($host !== '' && preg_match('/^www\./i', $host)) {
        return $host;
    }

    return '';
}

function bsafe_canonical_host_request_hostname(): string {
    $host = strtolower(trim((string) ($_SERVER['HTTP_HOST'] ?? '')));

    return preg_replace('/:\d+$/', '', $host) ?? '';
}

function bsafe_canonical_host_should_skip(string $host): bool {
    if ($host === '' || $host === 'localhost') {
        return true;
    }
    if ($host === '127.0.0.1' || $host === '[::1]' || $host === '::1') {
        return true;
    }
    if (filter_var($host, FILTER_VALIDATE_IP)) {
        return true;
    }

    return false;
}

/**
 * Load config.php once per request (static cache) and redirect if needed.
 */
function bsafe_canonical_host_redirect_from_request(string $appRoot, string $requestUri): void {
    static $byRoot = [];
    $key = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $appRoot), DIRECTORY_SEPARATOR);
    if (!array_key_exists($key, $byRoot)) {
        $p = $key . DIRECTORY_SEPARATOR . 'config.php';
        $byRoot[$key] = is_file($p) ? require $p : null;
    }
    $cfg = $byRoot[$key];
    if (!is_array($cfg)) {
        return;
    }
    bsafe_canonical_host_redirect_if_needed($cfg, $requestUri);
}

/**
 * If the request host differs from the canonical host, send 308 to the same path and query on canonical.
 * Call early (before sessions). Safe for POST webhooks (method preserved).
 */
function bsafe_canonical_host_redirect_if_needed(array $cfg, string $requestUri): void {
    if (PHP_SAPI === 'cli') {
        return;
    }
    $canonical = bsafe_canonical_host_resolve($cfg);
    if ($canonical === '' || !preg_match('/^[a-z0-9]([a-z0-9.-]*[a-z0-9])?$/i', $canonical)) {
        return;
    }
    $current = bsafe_canonical_host_request_hostname();
    if ($current === '' || bsafe_canonical_host_should_skip($current)) {
        return;
    }
    if ($current === $canonical) {
        return;
    }
    $scheme = bsafe_request_is_https() ? 'https' : 'http';
    $siteUrl = trim((string) ($cfg['site_url'] ?? ''));
    if ($siteUrl !== '' && stripos($siteUrl, 'https://') === 0) {
        $scheme = 'https';
    }
    $path = $requestUri;
    if ($path === '' || $path[0] !== '/') {
        $path = '/' . $path;
    }
    $target = $scheme . '://' . $canonical . $path;
    header('Location: ' . $target, true, 308);
    exit;
}
