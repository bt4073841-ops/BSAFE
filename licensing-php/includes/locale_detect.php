<?php
/**
 * Locale/currency detection for store pricing.
 * 1. Try Accept-Language first (e.g. en-GB -> GBP)
 * 2. If ambiguous, fall back to IP geolocation (ip-api.com, no key)
 * 3. Default to USD
 *
 * No Composer.
 */
declare(strict_types=1);

/** Country code to ISO 4217 currency. Partial list; USD default for unknown. */
const LOCALE_COUNTRY_TO_CURRENCY = [
    'GB' => 'GBP',
    'UK' => 'GBP',
    'IE' => 'EUR',
    'DE' => 'EUR',
    'FR' => 'EUR',
    'IT' => 'EUR',
    'ES' => 'EUR',
    'NL' => 'EUR',
    'BE' => 'EUR',
    'AT' => 'EUR',
    'PT' => 'EUR',
    'FI' => 'EUR',
    'GR' => 'EUR',
    'PL' => 'PLN',
    'CZ' => 'CZK',
    'SE' => 'SEK',
    'DK' => 'DKK',
    'NO' => 'NOK',
    'CH' => 'CHF',
    'AU' => 'AUD',
    'NZ' => 'NZD',
    'CA' => 'CAD',
    'JP' => 'JPY',
    'IN' => 'INR',
    'BR' => 'BRL',
    'MX' => 'MXN',
    'PH' => 'PHP',
];

/** Locale/region (e.g. en_GB) to currency. Used when Accept-Language has region. */
const LOCALE_REGION_TO_CURRENCY = [
    'en_GB' => 'GBP',
    'en_IE' => 'EUR',
    'en_AU' => 'AUD',
    'en_NZ' => 'NZD',
    'en_CA' => 'CAD',
    'en_IN' => 'INR',
    'de_DE' => 'EUR',
    'de_AT' => 'EUR',
    'de_CH' => 'CHF',
    'fr_FR' => 'EUR',
    'fr_BE' => 'EUR',
    'fr_CA' => 'CAD',
    'it_IT' => 'EUR',
    'es_ES' => 'EUR',
    'es_MX' => 'MXN',
    'en_PH' => 'PHP',
    'pt_BR' => 'BRL',
    'pt_PT' => 'EUR',
    'nl_NL' => 'EUR',
    'nl_BE' => 'EUR',
    'pl_PL' => 'PLN',
    'sv_SE' => 'SEK',
    'da_DK' => 'DKK',
    'nb_NO' => 'NOK',
    'ja_JP' => 'JPY',
];

/** Language (no region) to likely currency. Fallback when region unknown. */
const LOCALE_LANG_TO_CURRENCY = [
    'en' => 'USD',
    'de' => 'EUR',
    'fr' => 'EUR',
    'it' => 'EUR',
    'es' => 'EUR',
    'pt' => 'EUR',
    'nl' => 'EUR',
    'pl' => 'PLN',
    'sv' => 'SEK',
    'da' => 'DKK',
    'nb' => 'NOK',
    'ja' => 'JPY',
];

/**
 * Parse Accept-Language and return best-guess currency.
 * Returns ['currency' => 'USD', 'country' => null, 'source' => 'accept-language']
 * or ['currency' => 'GBP', 'country' => 'GB', 'source' => 'accept-language'].
 */
function locale_from_accept_language(string $header): array {
    $header = trim($header);
    if ($header === '') {
        return ['currency' => 'USD', 'country' => null, 'source' => 'default'];
    }
    $parts = array_map('trim', explode(',', $header));
    $first = $parts[0] ?? '';
    $first = str_replace('-', '_', $first);
    $segments = explode(';', $first, 2);
    $locale = strtolower(trim($segments[0] ?? ''));
    if ($locale === '') {
        return ['currency' => 'USD', 'country' => null, 'source' => 'default'];
    }
    if (strpos($locale, '_') !== false) {
        $region = strtoupper(substr($locale, strrpos($locale, '_') + 1));
        $key = str_replace('_', '_', $locale);
        if (isset(LOCALE_REGION_TO_CURRENCY[$key])) {
            return ['currency' => LOCALE_REGION_TO_CURRENCY[$key], 'country' => $region, 'source' => 'accept-language'];
        }
        if (isset(LOCALE_COUNTRY_TO_CURRENCY[$region])) {
            return ['currency' => LOCALE_COUNTRY_TO_CURRENCY[$region], 'country' => $region, 'source' => 'accept-language'];
        }
    }
    $lang = explode('_', $locale)[0];
    if (isset(LOCALE_LANG_TO_CURRENCY[$lang])) {
        return ['currency' => LOCALE_LANG_TO_CURRENCY[$lang], 'country' => null, 'source' => 'accept-language'];
    }
    return ['currency' => 'USD', 'country' => null, 'source' => 'accept-language'];
}

/**
 * Get country from IP. Defaults to https://ipapi.co/{ip}/country/ which is
 * free, no key, and HTTPS-only. Previously this used http://ip-api.com which
 * leaked the visitor IP to a third party in cleartext and allowed a network
 * attacker to tamper with the country code (and thus the displayed currency).
 *
 * Operators can override the URL via BSAFE_GEOIP_URL (must be https://) if
 * they have a paid key for a different provider. The {IP} placeholder gets
 * replaced with the urlencoded IP. The response is parsed as either a JSON
 * object containing a country/countryCode field, or as a single line of text.
 *
 * Returns country code or null on failure / private IP.
 */
function locale_country_from_ip(string $ip): ?string {
    $ip = trim($ip);
    if ($ip === '' || $ip === '127.0.0.1' || $ip === '::1' || strpos($ip, '192.168.') === 0 || strpos($ip, '10.') === 0) {
        return null;
    }
    if (filter_var($ip, FILTER_VALIDATE_IP) === false) {
        return null;
    }
    $tmpl = (string) (getenv('BSAFE_GEOIP_URL') ?: 'https://ipapi.co/{IP}/country/');
    if (strncmp($tmpl, 'https://', 8) !== 0) {
        // Refuse to fall back to plaintext geolocation; better no answer than
        // leaking the visitor IP and accepting an attacker-controlled answer.
        error_log('locale_detect: BSAFE_GEOIP_URL must be https://; got ' . $tmpl);
        return null;
    }
    $url = str_replace('{IP}', urlencode($ip), $tmpl);
    $ctx = stream_context_create([
        'http' => [
            'timeout' => 2,
            'ignore_errors' => true,
            'header' => "User-Agent: BSAFE-Licensing\r\n",
        ],
        'ssl' => [
            'verify_peer' => true,
            'verify_peer_name' => true,
            'allow_self_signed' => false,
        ],
    ]);
    $raw = @file_get_contents($url, false, $ctx);
    if ($raw === false || $raw === '') {
        return null;
    }
    $code = '';
    $data = json_decode($raw, true);
    if (is_array($data)) {
        $code = (string) ($data['country'] ?? $data['countryCode'] ?? $data['country_code'] ?? '');
    }
    if ($code === '') {
        // Some endpoints (e.g. ipapi.co/{ip}/country/) return plain text.
        $line = trim((string) strtok($raw, "\n"));
        if (preg_match('/^[A-Za-z]{2}$/', $line)) {
            $code = $line;
        }
    }
    if ($code === '' || !preg_match('/^[A-Za-z]{2}$/', $code)) {
        return null;
    }
    return strtoupper($code);
}

/** USD to other currency rates (1 USD = X). Fallback when live API unavailable. */
const LOCALE_USD_RATES = [
    'USD' => 1.0,
    'GBP' => 0.79,
    'EUR' => 0.92,
    'AUD' => 1.53,
    'CAD' => 1.36,
    'CHF' => 0.88,
    'JPY' => 149.0,
    'PLN' => 3.95,
    'SEK' => 10.5,
    'DKK' => 6.88,
    'NOK' => 10.7,
    'CZK' => 22.5,
    'INR' => 83.0,
    'BRL' => 4.97,
    'MXN' => 17.1,
    'NZD' => 1.63,
    'PHP' => 56.0,
];

/**
 * Frankfurter API (api.frankfurter.dev): free, no API key, no rate limits.
 * Data is updated daily around 16:00 CET. We only probe after that time, every 5 min,
 * until we get that day's update; then we don't fetch again until the next refresh window.
 */
const LOCALE_LIVE_RATES_URL = 'https://api.frankfurter.dev/v1/latest?from=USD';
/** 16:00 CET = 15:00 UTC (winter); start probing after this hour. */
const LOCALE_FRANKFURTER_REFRESH_UTC_HOUR = 15;
/** Min seconds between fetch attempts during the daily window (probe every 5 min). */
const LOCALE_FRANKFURTER_PROBE_INTERVAL = 300;

/**
 * Return whether we should attempt a Frankfurter fetch now: after refresh time today (UTC)
 * and we don't yet have today's date in cache; throttle to one attempt per PROBE_INTERVAL.
 * Cache file must contain: rates, date (Y-m-d from API), updated, last_fetch_attempt.
 */
function locale_should_probe_frankfurter(string $cachePath): bool {
    $now = time();
    $today = gmdate('Y-m-d', $now);
    $hour = (int) gmdate('G', $now);
    if ($hour < LOCALE_FRANKFURTER_REFRESH_UTC_HOUR) {
        return false;
    }
    if (!is_file($cachePath)) {
        return true;
    }
    $raw = @file_get_contents($cachePath);
    if ($raw === false) {
        return true;
    }
    $data = json_decode($raw, true);
    if (!is_array($data) || !isset($data['rates']) || !is_array($data['rates'])) {
        return true;
    }
    $cacheDate = isset($data['date']) ? (string) $data['date'] : '';
    if ($cacheDate === $today) {
        return false;
    }
    $lastAttempt = isset($data['last_fetch_attempt']) ? (int) $data['last_fetch_attempt'] : 0;
    if ($now - $lastAttempt < LOCALE_FRANKFURTER_PROBE_INTERVAL) {
        return false;
    }
    return true;
}

/**
 * Fetch USD->currency rates from Frankfurter (or from cache).
 * Only probes Frankfurter after 15:00 UTC and only until we have today's date; then uses cache until next day.
 * If Frankfurter fails, returns stale cache file if present.
 *
 * @param string|null $cachePath Optional file path to cache JSON (rates, date, updated, last_fetch_attempt).
 * @return array<string, float>|null
 */
function locale_get_live_usd_rates(?string $cachePath = null): ?array {
    $path = ($cachePath !== null && $cachePath !== '') ? $cachePath : (sys_get_temp_dir() . DIRECTORY_SEPARATOR . 'bsafe_locale_rates.json');
    $now = time();
    $today = gmdate('Y-m-d', $now);

    if (is_file($path)) {
        $raw = @file_get_contents($path);
        if ($raw !== false) {
            $data = json_decode($raw, true);
            if (is_array($data) && isset($data['rates']) && is_array($data['rates'])) {
                $rates = $data['rates'];
                if (!isset($rates['USD'])) {
                    $rates = ['USD' => 1.0] + $rates;
                }
                $cacheDate = isset($data['date']) ? (string) $data['date'] : '';
                if ($cacheDate === $today) {
                    return $rates;
                }
                if (!locale_should_probe_frankfurter($path)) {
                    return $rates;
                }
            }
        }
    } else {
        if (!locale_should_probe_frankfurter($path)) {
            return null;
        }
    }

    $ctx = stream_context_create([
        'http' => [
            'timeout' => 3,
            'ignore_errors' => true,
        ],
    ]);
    $raw = @file_get_contents(LOCALE_LIVE_RATES_URL, false, $ctx);

    if ($raw !== false) {
        $data = json_decode($raw, true);
        if (is_array($data) && isset($data['rates']) && is_array($data['rates'])) {
            $rates = ['USD' => 1.0] + $data['rates'];
            $apiDate = isset($data['date']) ? (string) $data['date'] : $today;
            $payload = [
                'rates' => $rates,
                'date' => $apiDate,
                'updated' => $now,
                'last_fetch_attempt' => $now,
            ];
            if ($path !== '') {
                _locale_write_cache_locked($path, $payload);
            }
            return $rates;
        }
    }

    if ($path !== '' && is_file($path)) {
        $raw = @file_get_contents($path);
        if ($raw !== false) {
            $data = json_decode($raw, true);
            if (is_array($data) && isset($data['rates']) && is_array($data['rates'])) {
                $rates = $data['rates'];
                if (!isset($rates['USD'])) {
                    $rates = ['USD' => 1.0] + $rates;
                }
                $payload = is_array($data) ? $data : [];
                $payload['last_fetch_attempt'] = $now;
                _locale_write_cache_locked($path, $payload);
                return $rates;
            }
        }
    }
    return null;
}

/**
 * Write the locale rate cache atomically under an exclusive flock so two
 * concurrent requests don't interleave a partial write that the next request
 * then fails to json_decode (and therefore re-fetches Frankfurter for, busting
 * the throttle and leaking our outbound traffic pattern). Best-effort: on any
 * failure we silently bail rather than throw, since the cache is a hint.
 */
function _locale_write_cache_locked(string $path, array $payload): void {
    $dir = dirname($path);
    if ($dir === '' || (!is_dir($dir) && !@mkdir($dir, 0755, true))) {
        return;
    }
    $encoded = json_encode($payload);
    if ($encoded === false) {
        return;
    }
    $fp = @fopen($path, 'cb');
    if ($fp === false) {
        return;
    }
    if (@flock($fp, LOCK_EX)) {
        @ftruncate($fp, 0);
        @rewind($fp);
        @fwrite($fp, $encoded);
        @fflush($fp);
        @flock($fp, LOCK_UN);
    }
    @fclose($fp);
}

/**
 * Convert USD cents to target currency's smallest unit (cents/pence/etc).
 */
function locale_convert_cents(int $usdCents, string $currency): int {
    $rates = defined('LOCALE_USD_RATES_OVERRIDE') ? LOCALE_USD_RATES_OVERRIDE : LOCALE_USD_RATES;
    $rate = $rates[$currency] ?? 1.0;
    return (int) round($usdCents * $rate);
}

/**
 * Return the same rates array used for store display (override, static, or Frankfurter cache).
 * Use this for checkout so the charged amount matches what the store showed.
 */
function get_store_rates(?string $cachePath = null): array {
    if (defined('LOCALE_USD_RATES_OVERRIDE')) {
        return LOCALE_USD_RATES_OVERRIDE;
    }
    if (getenv('BSAFE_DISABLE_LIVE_RATES')) {
        return LOCALE_USD_RATES;
    }
    $path = $cachePath ?? (sys_get_temp_dir() . DIRECTORY_SEPARATOR . 'bsafe_locale_rates.json');
    $live = locale_get_live_usd_rates($path);
    return $live !== null ? $live : LOCALE_USD_RATES;
}

/** Currencies with no minor unit (Stripe/PayPal amount is whole units). */
const LOCALE_ZERO_DECIMAL_CURRENCIES = ['JPY', 'KRW', 'VND', 'CLP', 'XOF', 'XAF', 'BIF', 'DJF', 'GNF', 'KMF', 'XPF', 'PYG'];

/**
 * Convert USD cents to target currency smallest unit for Stripe (same rate as store display).
 * $rate = 1 USD = X units of currency (e.g. GBP 0.79).
 */
function locale_usd_cents_to_smallest_unit(int $usdCents, string $currency, float $rate): int {
    $currency = strtoupper($currency);
    $amount = ($usdCents / 100.0) * $rate;
    if (in_array($currency, LOCALE_ZERO_DECIMAL_CURRENCIES, true)) {
        return (int) round($amount);
    }
    return (int) round($amount * 100);
}

/**
 * Convert USD cents to PayPal value string (decimal, 2 places or 0 for zero-decimal).
 */
function locale_usd_cents_to_paypal_value(int $usdCents, string $currency, float $rate): string {
    $currency = strtoupper($currency);
    $amount = ($usdCents / 100.0) * $rate;
    if (in_array($currency, LOCALE_ZERO_DECIMAL_CURRENCIES, true)) {
        return (string) (int) round($amount);
    }
    return number_format(round($amount, 2), 2, '.', '');
}

/**
 * Detect locale: Accept-Language first, then IP geolocation, default USD.
 * Returns ['currency' => 'GBP', 'country' => 'GB', 'source' => 'accept-language'|'geolocation'|'default']
 */
function detect_locale(): array {
    $acceptLang = $_SERVER['HTTP_ACCEPT_LANGUAGE'] ?? '';
    $fromLang = locale_from_accept_language($acceptLang);
    if ($fromLang['country'] !== null || $fromLang['currency'] !== 'USD') {
        return $fromLang;
    }
    $ip = $_SERVER['REMOTE_ADDR'] ?? $_SERVER['HTTP_X_FORWARDED_FOR'] ?? $_SERVER['HTTP_X_REAL_IP'] ?? '';
    if (strpos($ip, ',') !== false) {
        $ip = trim(explode(',', $ip)[0]);
    }
    $country = locale_country_from_ip($ip);
    if ($country !== null && isset(LOCALE_COUNTRY_TO_CURRENCY[$country])) {
        return [
            'currency' => LOCALE_COUNTRY_TO_CURRENCY[$country],
            'country' => $country,
            'source' => 'geolocation',
        ];
    }
    return ['currency' => 'USD', 'country' => $country, 'source' => 'default'];
}
