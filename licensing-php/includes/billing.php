<?php
/**
 * Stripe and PayPal helpers for PHP licensing portal (no Composer).
 * Stripe: create Checkout Session via REST API; verify webhook signature.
 * PayPal: create order and get approve URL via REST API.
 * HTTP: tries curl, then file_get_contents (allow_url_fopen), then raw sockets (no curl required).
 */
declare(strict_types=1);

/** @return array SSL context options. Pass cfg with billing_ssl_verify=false to disable (dev only). billing_cafile = path to CA bundle. */
function billing_ssl_options(array $cfg = []): array {
    $verify = ($cfg['billing_ssl_verify'] ?? true) !== false;
    if (!$verify) return ['verify_peer' => false, 'verify_peer_name' => false];
    $cafile = $cfg['billing_cafile'] ?? null;
    if ($cafile !== null && $cafile !== '' && is_file($cafile)) {
        return ['verify_peer' => true, 'verify_peer_name' => true, 'cafile' => $cafile];
    }
    return [];
}

/** POST via raw socket (SSL/TCP). Used when curl and allow_url_fopen are unavailable. */
function billing_http_post_socket(string $url, string $body, array $headers, array $sslOpts = []): array {
    $parsed = parse_url($url);
    if (empty($parsed['host'])) throw new RuntimeException('Invalid URL for HTTP request.');
    $host = $parsed['host'];
    $port = $parsed['port'] ?? (($parsed['scheme'] ?? '') === 'https' ? 443 : 80);
    $path = isset($parsed['path']) && $parsed['path'] !== '' ? $parsed['path'] : '/';
    if (!empty($parsed['query'])) $path .= '?' . $parsed['query'];
    $isHttps = ($parsed['scheme'] ?? '') === 'https';
    $target = ($isHttps ? 'ssl://' : '') . $host . ':' . $port;
    $sslCtx = $sslOpts ?: ['verify_peer' => true, 'verify_peer_name' => true];
    $ctx = $isHttps ? stream_context_create(['ssl' => $sslCtx]) : null;
    $errno = 0;
    $errstr = '';
    $fp = @stream_socket_client($target, $errno, $errstr, 30, STREAM_CLIENT_CONNECT, $ctx ?? stream_context_create([]));
    if ($fp === false) throw new RuntimeException('HTTP connection failed: ' . ($errstr ?: "errno $errno"));
    $headerBlock = implode("\r\n", $headers);
    $request = "POST $path HTTP/1.1\r\nHost: $host\r\nConnection: close\r\nContent-Length: " . strlen($body) . "\r\n$headerBlock\r\n\r\n$body";
    if (fwrite($fp, $request) === false) { fclose($fp); throw new RuntimeException('HTTP write failed.'); }
    $response = stream_get_contents($fp);
    fclose($fp);
    if ($response === false || $response === '') throw new RuntimeException('HTTP read failed.');
    $parts = preg_split('/\r\n\r\n/', $response, 2);
    $statusLine = $parts[0] ?? '';
    $code = 0;
    if (preg_match('/HTTP\/\d\.\d\s+(\d+)/', $statusLine, $m)) $code = (int) $m[1];
    $bodyOut = $parts[1] ?? '';
    return ['body' => $bodyOut, 'code' => $code];
}

/** GET to URL and return ['body' => string, 'code' => int]. */
function billing_http_get(string $url, array $headers, array $cfg = []): array {
    $sslOpts = billing_ssl_options($cfg);
    $verifySsl = empty($sslOpts) || ($sslOpts['verify_peer'] ?? true);
    $cafile = $sslOpts['cafile'] ?? null;
    if (function_exists('curl_init')) {
        $ch = curl_init($url);
        $curlOpts = [
            CURLOPT_RETURNTRANSFER => true,
            CURLOPT_HTTPHEADER => $headers,
            CURLOPT_SSL_VERIFYPEER => $verifySsl,
            CURLOPT_SSL_VERIFYHOST => $verifySsl ? 2 : 0,
        ];
        if ($verifySsl && $cafile !== null) $curlOpts[CURLOPT_CAINFO] = $cafile;
        curl_setopt_array($ch, $curlOpts);
        $response = curl_exec($ch);
        $code = (int) curl_getinfo($ch, CURLINFO_HTTP_CODE);
        curl_close($ch);
        if ($response === false) throw new RuntimeException('HTTP request failed.');
        return ['body' => $response, 'code' => $code];
    }
    if (ini_get('allow_url_fopen')) {
        $sslCtx = $sslOpts ?: ['verify_peer' => true, 'verify_peer_name' => true];
        if (!empty($sslOpts['cafile'])) $sslCtx['cafile'] = $sslOpts['cafile'];
        $opts = [
            'http' => ['method' => 'GET', 'header' => implode("\r\n", $headers), 'ignore_errors' => true],
            'ssl' => $sslCtx,
        ];
        $ctx = stream_context_create($opts);
        $response = @file_get_contents($url, false, $ctx);
        if ($response !== false) {
            $code = 0;
            if (!empty($http_response_header[0]) && preg_match('/HTTP\/\d\.\d\s+(\d+)/', $http_response_header[0], $m)) $code = (int) $m[1];
            return ['body' => $response, 'code' => $code];
        }
    }
    throw new RuntimeException('HTTP GET requires curl or allow_url_fopen.');
}

/** POST to URL and return ['body' => string, 'code' => int]. Tries curl, then file_get_contents, then sockets. Pass cfg for billing_ssl_verify, billing_cafile. */
function billing_http_post(string $url, string $body, array $headers, array $cfg = []): array {
    $sslOpts = billing_ssl_options($cfg);
    $verifySsl = empty($sslOpts) || ($sslOpts['verify_peer'] ?? true);
    $cafile = $sslOpts['cafile'] ?? null;
    if (function_exists('curl_init')) {
        $ch = curl_init($url);
        $curlOpts = [
            CURLOPT_POST => true,
            CURLOPT_POSTFIELDS => $body,
            CURLOPT_RETURNTRANSFER => true,
            CURLOPT_HTTPHEADER => $headers,
            CURLOPT_SSL_VERIFYPEER => $verifySsl,
            CURLOPT_SSL_VERIFYHOST => $verifySsl ? 2 : 0,
        ];
        if ($verifySsl && $cafile !== null) $curlOpts[CURLOPT_CAINFO] = $cafile;
        curl_setopt_array($ch, $curlOpts);
        $response = curl_exec($ch);
        $code = (int) curl_getinfo($ch, CURLINFO_HTTP_CODE);
        curl_close($ch);
        if ($response === false) throw new RuntimeException('HTTP request failed.');
        return ['body' => $response, 'code' => $code];
    }
    if (ini_get('allow_url_fopen')) {
        $sslCtx = $sslOpts ?: ['verify_peer' => true, 'verify_peer_name' => true];
        if (!empty($sslOpts['cafile'])) $sslCtx['cafile'] = $sslOpts['cafile'];
        $opts = [
            'http' => [
                'method' => 'POST',
                'header' => implode("\r\n", $headers),
                'content' => $body,
                'ignore_errors' => true,
            ],
            'ssl' => $sslCtx,
        ];
        $ctx = stream_context_create($opts);
        $response = @file_get_contents($url, false, $ctx);
        if ($response !== false) {
            $code = 0;
            if (!empty($http_response_header[0]) && preg_match('/HTTP\/\d\.\d\s+(\d+)/', $http_response_header[0], $m)) $code = (int) $m[1];
            return ['body' => $response, 'code' => $code];
        }
    }
    $socketSsl = $sslOpts ?: ['verify_peer' => true, 'verify_peer_name' => true];
    return billing_http_post_socket($url, $body, $headers, $socketSsl);
}

function billing_site_url(array $cfg): string {
    $url = ($cfg['site_url'] ?? '') ?: (getenv('BSAFE_SITE_URL') ?: '');
    return rtrim($url, '/');
}

/** @return array<string, mixed> Decoded stripe_price_map site setting; empty if invalid. */
function stripe_parse_price_map_json(string $json): array {
    if ($json === '') {
        return [];
    }
    $decoded = json_decode($json, true);
    return is_array($decoded) ? $decoded : [];
}

/** Look up a Stripe Price id (price_...) for plan + purchase type from Admin JSON map. */
function stripe_lookup_price_id_from_map(array $map, string $planId, string $purchaseType): ?string {
    if ($planId === '' || !isset($map[$planId]) || !is_array($map[$planId])) {
        return null;
    }
    $key = $purchaseType === 'perpetual' ? 'perpetual' : 'subscription';
    $row = $map[$planId];
    $id = isset($row[$key]) ? trim((string) $row[$key]) : '';
    if ($id === '' || !preg_match('/^price_[a-zA-Z0-9]+$/', $id)) {
        return null;
    }
    return $id;
}

/**
 * Use a catalog Price only when the charged per-seat amount matches list pricing (excludes nonprofit/reseller overrides).
 */
function stripe_resolve_price_id_for_checkout(array $cfg, string $planId, string $purchaseType, int $effectivePriceCents, ?int $catalogSubCents, ?int $catalogPermCents): ?string {
    $mapJson = $cfg['stripe_price_map'] ?? '';
    if (!is_string($mapJson) || $mapJson === '') {
        return null;
    }
    $map = stripe_parse_price_map_json($mapJson);
    $id = stripe_lookup_price_id_from_map($map, $planId, $purchaseType);
    if ($id === null) {
        return null;
    }
    $catalogUnit = ($purchaseType === 'perpetual' && $catalogPermCents !== null && $catalogPermCents > 0)
        ? $catalogPermCents
        : ($catalogSubCents ?? 0);
    if ($catalogUnit <= 0 || $effectivePriceCents !== $catalogUnit) {
        return null;
    }
    return $id;
}

/**
 * Create Stripe Checkout Session. If $paymentCurrency (e.g. gbp) and $amountSmallestUnit are set,
 * charge in that currency so the invoice matches the store; otherwise charge in USD.
 * When $stripePriceId is set, Checkout uses that catalog Price with quantity = seats (per-seat unit amount in Stripe).
 */
function stripe_create_checkout_session(array $cfg, string $userId, string $planId, string $planName, int $seats, int $priceCents, string $successUrl, string $cancelUrl, string $customerEmail = '', string $purchaseType = 'subscription', array $extraMetadata = [], ?string $paymentCurrency = null, ?int $amountSmallestUnit = null, ?string $stripePriceId = null): string {
    $secret = $cfg['stripe_secret_key'] ?? '';
    if ($secret === '') throw new RuntimeException('Stripe not configured.');
    $currency = 'usd';
    $unitAmount = $priceCents * $seats;
    if ($paymentCurrency !== null && $paymentCurrency !== '' && $amountSmallestUnit !== null && $amountSmallestUnit > 0) {
        $currency = strtolower($paymentCurrency);
        if ($currency !== 'usd') {
            $unitAmount = $amountSmallestUnit;
        }
    }
    // Catalog Prices are USD-only in this portal; skip if caller passes any currency/amount override.
    $hasPaymentOverride = $paymentCurrency !== null && $paymentCurrency !== ''
        && $amountSmallestUnit !== null && $amountSmallestUnit > 0;
    $useCatalogPrice = $stripePriceId !== null && $stripePriceId !== '' && !$hasPaymentOverride;
    if ($useCatalogPrice) {
        $payload = [
            'mode' => 'payment',
            'billing_address_collection' => 'required',
            'success_url' => $successUrl,
            'cancel_url' => $cancelUrl,
            'metadata[userId]' => $userId,
            'metadata[planId]' => $planId,
            'metadata[seats]' => (string) $seats,
            'metadata[purchaseType]' => $purchaseType === 'perpetual' ? 'perpetual' : 'subscription',
            'line_items[0][price]' => $stripePriceId,
            'line_items[0][quantity]' => (string) max(1, $seats),
        ];
    } else {
        $payload = [
            'mode' => 'payment',
            'billing_address_collection' => 'required',
            'success_url' => $successUrl,
            'cancel_url' => $cancelUrl,
            'metadata[userId]' => $userId,
            'metadata[planId]' => $planId,
            'metadata[seats]' => (string) $seats,
            'metadata[purchaseType]' => $purchaseType === 'perpetual' ? 'perpetual' : 'subscription',
            'line_items[0][price_data][currency]' => $currency,
            'line_items[0][price_data][unit_amount]' => (string) $unitAmount,
            'line_items[0][price_data][product_data][name]' => 'BSAFE ' . $planName . ' - ' . $seats . ' seat' . ($seats > 1 ? 's' : ''),
            'line_items[0][quantity]' => '1',
        ];
    }
    foreach ($extraMetadata as $k => $v) {
        if ($k !== '' && (string) $v !== '') {
            $payload['metadata[' . substr($k, 0, 40) . ']'] = (string) substr($v, 0, 500);
        }
    }
    if ($customerEmail !== '' && filter_var($customerEmail, FILTER_VALIDATE_EMAIL)) {
        $payload['customer_email'] = $customerEmail;
    }
    $displayName = trim($cfg['stripe_display_name'] ?? '') ?: 'BSAFE';
    $logoUrl = trim($cfg['stripe_logo_url'] ?? '');
    $siteUrl = rtrim($cfg['site_url'] ?? '', '/');
    if ($displayName !== '') {
        $payload['branding_settings[display_name]'] = substr($displayName, 0, 100);
    }
    // Logo: use explicit stripe_logo_url, or default to site_url/images/android-chrome-192x192.png
    $logoToUse = ($logoUrl !== '' && strpos($logoUrl, 'http') === 0) ? $logoUrl : ($siteUrl !== '' ? $siteUrl . '/images/android-chrome-192x192.png' : '');
    if ($logoToUse !== '') {
        $payload['branding_settings[logo][type]'] = 'url';
        $payload['branding_settings[logo][url]'] = $logoToUse;
    }
    // Match site appearance: dark background, blue button, rounded corners, clean font
    $payload['branding_settings[background_color]'] = $cfg['stripe_background_color'] ?? '#0b0f19';
    $payload['branding_settings[button_color]'] = $cfg['stripe_button_color'] ?? '#2563eb';
    $payload['branding_settings[font_family]'] = $cfg['stripe_font_family'] ?? 'source_sans_pro';
    $payload['branding_settings[border_style]'] = $cfg['stripe_border_style'] ?? 'rounded';
    $body = http_build_query($payload);
    $headers = [
        'Authorization: Bearer ' . $secret,
        'Content-Type: application/x-www-form-urlencoded',
    ];
    $result = billing_http_post('https://api.stripe.com/v1/checkout/sessions', $body, $headers, $cfg);
    $response = $result['body'];
    $code = $result['code'];
    if ($code !== 200) {
        $err = is_string($response) ? json_decode($response, true) : [];
        throw new RuntimeException('Stripe error: ' . ($err['error']['message'] ?? $response ?: 'HTTP ' . $code));
    }
    $data = json_decode($response, true);
    if (empty($data['url'])) throw new RuntimeException('Stripe did not return checkout URL.');
    return $data['url'];
}

/** Retrieve Stripe checkout session by ID. Returns session array or throws. */
function stripe_retrieve_session(array $cfg, string $sessionId): array {
    $secret = $cfg['stripe_secret_key'] ?? '';
    if ($secret === '') throw new RuntimeException('Stripe not configured.');
    $sessionId = preg_replace('/[^a-zA-Z0-9_]/', '', $sessionId);
    if ($sessionId === '') throw new RuntimeException('Invalid session ID.');
    $url = 'https://api.stripe.com/v1/checkout/sessions/' . $sessionId;
    $headers = ['Authorization: Bearer ' . $secret];
    $result = billing_http_get($url, $headers, $cfg);
    $data = json_decode($result['body'], true);
    if ($result['code'] !== 200 || !is_array($data)) {
        $err = is_array($data) ? ($data['error']['message'] ?? '') : '';
        throw new RuntimeException('Stripe session retrieve failed: ' . ($err ?: 'HTTP ' . $result['code']));
    }
    return $data;
}

/** Reject webhooks older than this (replay protection). */
const STRIPE_WEBHOOK_MAX_AGE_SEC = 300;

function stripe_verify_webhook(string $rawBody, string $signatureHeader, string $webhookSecret): array {
    if ($webhookSecret === '') throw new RuntimeException('Stripe webhook secret not set.');
    $parts = [];
    foreach (explode(',', $signatureHeader) as $part) {
        $kv = explode('=', trim($part), 2);
        if (count($kv) === 2) $parts[$kv[0]] = $kv[1];
    }
    $t = $parts['t'] ?? '';
    $v1 = $parts['v1'] ?? '';
    if ($t === '' || $v1 === '') throw new RuntimeException('Invalid Stripe signature.');
    $timestamp = (int) $t;
    if ($timestamp < time() - STRIPE_WEBHOOK_MAX_AGE_SEC || $timestamp > time() + 60) {
        throw new RuntimeException('Stripe webhook timestamp out of range (replay?).');
    }
    $signed = $t . '.' . $rawBody;
    $expected = hash_hmac('sha256', $signed, $webhookSecret);
    if (!hash_equals($expected, $v1)) throw new RuntimeException('Stripe signature verification failed.');
    $event = json_decode($rawBody, true);
    if (!is_array($event)) throw new RuntimeException('Invalid Stripe event JSON.');
    return $event;
}

function paypal_get_access_token(array $cfg): string {
    $clientId = $cfg['paypal_client_id'] ?? '';
    $clientSecret = $cfg['paypal_client_secret'] ?? '';
    if ($clientId === '' || $clientSecret === '') throw new RuntimeException('PayPal not configured.');
    $mode = (($cfg['paypal_mode'] ?? 'sandbox') === 'live') ? 'live' : 'sandbox';
    $base = $mode === 'live' ? 'https://api-m.paypal.com' : 'https://api-m.sandbox.paypal.com';
    $body = 'grant_type=client_credentials';
    $headers = [
        'Authorization: Basic ' . base64_encode($clientId . ':' . $clientSecret),
        'Content-Type: application/x-www-form-urlencoded',
    ];
    $result = billing_http_post($base . '/v1/oauth2/token', $body, $headers, $cfg);
    $response = $result['body'];
    $code = $result['code'];
    if ($code !== 200) {
        $err = is_string($response) ? json_decode($response, true) : [];
        throw new RuntimeException('PayPal auth failed: ' . ($err['error_description'] ?? $response ?: 'HTTP ' . $code));
    }
    $data = json_decode($response, true);
    if (empty($data['access_token'])) throw new RuntimeException('PayPal no access token.');
    return $data['access_token'];
}

function paypal_base_url(array $cfg): string {
    $mode = (($cfg['paypal_mode'] ?? 'sandbox') === 'live') ? 'live' : 'sandbox';
    return $mode === 'live' ? 'https://api-m.paypal.com' : 'https://api-m.sandbox.paypal.com';
}

/**
 * Returns ['checkoutUrl' => approve URL]. If $paymentCurrency and $amountValue are set, charge in that currency
 * so the invoice matches the store; otherwise charge in USD. $extraCustomIdParts appended to custom_id.
 */
function paypal_create_order(array $cfg, string $userId, string $planId, string $planName, int $seats, int $priceCents, string $returnUrl, string $cancelUrl, string $purchaseType = 'subscription', array $extraCustomIdParts = [], ?string $paymentCurrency = null, ?string $amountValue = null): array {
    $token = paypal_get_access_token($cfg);
    $base = paypal_base_url($cfg);
    $customId = $userId . '|' . $planId . '|' . $seats . '|' . ($purchaseType === 'perpetual' ? 'perpetual' : 'subscription');
    foreach ($extraCustomIdParts as $part) {
        $customId .= '|' . (string) $part;
    }
    $currencyCode = 'USD';
    $value = number_format($priceCents * $seats / 100, 2, '.', '');
    if ($paymentCurrency !== null && $paymentCurrency !== '' && $amountValue !== null && $amountValue !== '') {
        $currencyCode = strtoupper($paymentCurrency);
        if ($currencyCode !== 'USD') {
            $value = $amountValue;
        }
    }
    $body = [
        'intent' => 'CAPTURE',
        'purchase_units' => [[
            'custom_id' => $customId,
            'amount' => ['currency_code' => $currencyCode, 'value' => $value],
            'description' => 'BSAFE ' . $planName . ' - ' . $seats . ' seat' . ($seats > 1 ? 's' : ''),
        ]],
        'application_context' => array_filter([
            'return_url' => $returnUrl,
            'cancel_url' => $cancelUrl,
            'brand_name' => ($cfg['paypal_brand_name'] ?? '') !== '' ? substr(trim($cfg['paypal_brand_name']), 0, 127) : null,
        ], static fn ($v) => $v !== null && $v !== ''),
    ];
    $bodyStr = json_encode($body);
    $headers = [
        'Authorization: Bearer ' . $token,
        'Content-Type: application/json',
    ];
    $result = billing_http_post($base . '/v2/checkout/orders', $bodyStr, $headers, $cfg);
    $response = $result['body'];
    $code = $result['code'];
    $data = json_decode($response, true);
    if ($code !== 201) throw new RuntimeException('PayPal error: ' . ($data['message'] ?? $response));
    $approve = null;
    foreach ($data['links'] ?? [] as $link) {
        if (($link['rel'] ?? '') === 'approve') { $approve = $link['href'] ?? ''; break; }
    }
    if ($approve === '') throw new RuntimeException('PayPal approve URL missing.');
    return ['checkoutUrl' => $approve, 'orderId' => $data['id'] ?? ''];
}

/** Capture PayPal order and return capture result. */
function paypal_capture_order(array $cfg, string $orderId): array {
    $token = paypal_get_access_token($cfg);
    $base = paypal_base_url($cfg);
    $headers = [
        'Authorization: Bearer ' . $token,
        'Content-Type: application/json',
    ];
    $result = billing_http_post($base . '/v2/checkout/orders/' . urlencode($orderId) . '/capture', '', $headers, $cfg);
    $response = $result['body'];
    $code = $result['code'];
    $data = json_decode($response, true);
    if (!is_array($data)) throw new RuntimeException('PayPal capture invalid response.');
    if ($code !== 201) throw new RuntimeException('PayPal capture: ' . ($data['message'] ?? $response));
    return $data;
}
