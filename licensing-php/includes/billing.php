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

/**
 * Whether HTTP Host matches the host in configured site_url (www / apex variants).
 */
function billing_request_host_matches_site_url(string $requestHostHeader, string $configuredSiteUrl): bool {
    $requestHostHeader = trim($requestHostHeader);
    if ($requestHostHeader === '' || $configuredSiteUrl === '') {
        return false;
    }
    $parsed = parse_url($configuredSiteUrl);
    if (!is_array($parsed) || empty($parsed['host'])) {
        return false;
    }
    $req = strtolower(preg_replace('/:\d+$/', '', $requestHostHeader));
    $cfgHost = strtolower((string) $parsed['host']);
    if ($req === '' || $cfgHost === '') {
        return false;
    }
    return $req === $cfgHost
        || $req === 'www.' . $cfgHost
        || $cfgHost === 'www.' . $req;
}

/**
 * Origin (scheme://host[:port]) for Stripe/PayPal return URLs. Does not trust HTTP_HOST unless it matches
 * site_url or billing_trust_request_host is true (avoids host-header open redirects).
 *
 * @param array<string, mixed> $cfg Root config (billing_trust_request_host)
 */
function billing_checkout_origin_for_redirects(array $billingCfg, array $cfg, ?array $server = null): string {
    $server = $server ?? $_SERVER;
    $full = billing_site_url($billingCfg);
    if ($full === '') {
        return '';
    }
    $parsed = parse_url($full);
    if (!is_array($parsed) || empty($parsed['scheme']) || empty($parsed['host'])) {
        return $full;
    }
    $cfgOrigin = $parsed['scheme'] . '://' . $parsed['host'] . (isset($parsed['port']) ? ':' . $parsed['port'] : '');
    $hostHeader = (string) ($server['HTTP_HOST'] ?? '');
    $hostOkRegex = $hostHeader !== '' && (bool) preg_match('/^[a-zA-Z0-9._-]+(\.[a-zA-Z0-9._-]+)*(:[0-9]+)?$/', $hostHeader);
    // billing_trust_request_host=true is dangerous: an attacker who can craft
    // HTTP_HOST (most reverse proxies pass it through verbatim) gets to choose
    // the origin Stripe/PayPal redirects back to. Refuse it for HTTPS production
    // sites unless the operator has explicitly set BSAFE_ALLOW_HOST_HEADER_ORIGIN=1.
    $trustHostHeader = !empty($cfg['billing_trust_request_host']);
    if ($trustHostHeader) {
        $isProdHttps = stripos((string) ($cfg['site_url'] ?? ''), 'https://') === 0;
        if ($isProdHttps && getenv('BSAFE_ALLOW_HOST_HEADER_ORIGIN') !== '1') {
            error_log('[BSAFE] Ignoring billing_trust_request_host=true in production (set BSAFE_ALLOW_HOST_HEADER_ORIGIN=1 to override). Falling back to site_url-derived origin.');
            $trustHostHeader = false;
        }
    }
    if ($trustHostHeader && $hostOkRegex) {
        $scheme = (!empty($server['HTTPS']) && $server['HTTPS'] !== 'off') ? 'https' : 'http';
        return rtrim($scheme . '://' . $hostHeader, '/');
    }
    if (billing_request_host_matches_site_url($hostHeader, $full) && $hostOkRegex) {
        $scheme = (!empty($server['HTTPS']) && $server['HTTPS'] !== 'off') ? 'https' : 'http';
        if (($parsed['scheme'] ?? '') === 'https') {
            $xf = strtolower((string) ($server['HTTP_X_FORWARDED_PROTO'] ?? ''));
            if ($xf === 'https') {
                $scheme = 'https';
            }
        }
        return rtrim($scheme . '://' . $hostHeader, '/');
    }
    return rtrim($cfgOrigin, '/');
}

/**
 * When show_payment_errors is true, still avoid leaking Stripe/PayPal messages to browsers except on localhost
 * or when billing_allow_public_payment_errors is explicitly set.
 *
 * @param array<string, mixed> $cfg
 */
function billing_expose_payment_errors_to_client(array $cfg): bool {
    if (empty($cfg['show_payment_errors'])) {
        return false;
    }
    if (!empty($cfg['billing_allow_public_payment_errors'])) {
        return true;
    }
    $h = strtolower((string) ($_SERVER['HTTP_HOST'] ?? ''));
    return (bool) preg_match('/^(localhost|127\.0\.0\.1|\[::1\])(:\d+)?$/', $h);
}

if (!function_exists('get_billing_cfg')) {
    /**
     * Billing keys: admin UI can override config; store settings take precedence.
     *
     * @param object $store LicensingStorageInterface
     */
    function get_billing_cfg(object $store, array $cfg): array {
        return [
            'site_url' => $store->getSiteSetting('site_url') ?: ($cfg['site_url'] ?? '') ?: (getenv('BSAFE_SITE_URL') ?: ''),
            'stripe_secret_key' => $store->getSiteSetting('stripe_secret_key') ?: ($cfg['stripe_secret_key'] ?? ''),
            'stripe_webhook_secret' => $store->getSiteSetting('stripe_webhook_secret') ?: ($cfg['stripe_webhook_secret'] ?? ''),
            'stripe_logo_url' => $store->getSiteSetting('stripe_logo_url') ?: ($cfg['stripe_logo_url'] ?? ''),
            'stripe_display_name' => trim($store->getSiteSetting('stripe_display_name') ?: ($cfg['stripe_display_name'] ?? '') ?: '') ?: trim($store->getSiteSetting('site_name') ?: '') ?: 'BSAFE',
            'stripe_background_color' => $store->getSiteSetting('stripe_background_color') ?: ($cfg['stripe_background_color'] ?? '#0b0f19'),
            'stripe_button_color' => $store->getSiteSetting('stripe_button_color') ?: ($cfg['stripe_button_color'] ?? '#2563eb'),
            'stripe_font_family' => $store->getSiteSetting('stripe_font_family') ?: ($cfg['stripe_font_family'] ?? 'source_sans_pro'),
            'stripe_border_style' => $store->getSiteSetting('stripe_border_style') ?: ($cfg['stripe_border_style'] ?? 'rounded'),
            'paypal_client_id' => $store->getSiteSetting('paypal_client_id') ?: ($cfg['paypal_client_id'] ?? ''),
            'paypal_client_secret' => $store->getSiteSetting('paypal_client_secret') ?: ($cfg['paypal_client_secret'] ?? ''),
            'paypal_mode' => $store->getSiteSetting('paypal_mode') ?: ($cfg['paypal_mode'] ?? 'sandbox'),
            'paypal_brand_name' => trim($store->getSiteSetting('paypal_brand_name') ?: ($cfg['paypal_brand_name'] ?? '') ?: ''),
            'stripe_price_map' => (string) ($store->getSiteSetting('stripe_price_map') ?: ''),
            'billing_ssl_verify' => $cfg['billing_ssl_verify'] ?? true,
            'billing_cafile' => $cfg['billing_cafile'] ?? null,
        ];
    }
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
    $isRecurringSubscription = ($purchaseType !== 'perpetual');
    if ($isRecurringSubscription && $hasPaymentOverride) {
        throw new RuntimeException('Multi-currency price overrides are not supported for recurring subscriptions. Use USD or contact support.');
    }
    if ($isRecurringSubscription) {
        // Stripe Billing: monthly subscription per seat (auto-renew until canceled in Customer Portal).
        if ($useCatalogPrice) {
            $payload = [
                'mode' => 'subscription',
                'billing_address_collection' => 'required',
                'success_url' => $successUrl,
                'cancel_url' => $cancelUrl,
                'metadata[userId]' => $userId,
                'metadata[planId]' => $planId,
                'metadata[seats]' => (string) $seats,
                'metadata[purchaseType]' => 'subscription',
                'line_items[0][price]' => $stripePriceId,
                'line_items[0][quantity]' => (string) max(1, $seats),
            ];
        } else {
            $payload = [
                'mode' => 'subscription',
                'billing_address_collection' => 'required',
                'success_url' => $successUrl,
                'cancel_url' => $cancelUrl,
                'metadata[userId]' => $userId,
                'metadata[planId]' => $planId,
                'metadata[seats]' => (string) $seats,
                'metadata[purchaseType]' => 'subscription',
                'line_items[0][price_data][currency]' => $currency,
                'line_items[0][price_data][unit_amount]' => (string) max(0, $priceCents),
                'line_items[0][price_data][recurring][interval]' => 'month',
                'line_items[0][price_data][product_data][name]' => 'BSAFE ' . $planName . ' (per seat / month)',
                'line_items[0][quantity]' => (string) max(1, $seats),
            ];
        }
    } elseif ($useCatalogPrice) {
        $payload = [
            'mode' => 'payment',
            'billing_address_collection' => 'required',
            'success_url' => $successUrl,
            'cancel_url' => $cancelUrl,
            'metadata[userId]' => $userId,
            'metadata[planId]' => $planId,
            'metadata[seats]' => (string) $seats,
            'metadata[purchaseType]' => 'perpetual',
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
            'metadata[purchaseType]' => 'perpetual',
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

/** Retrieve Stripe Subscription by id (sub_...). */
function stripe_retrieve_subscription(array $cfg, string $subscriptionId): array {
    $secret = $cfg['stripe_secret_key'] ?? '';
    if ($secret === '') throw new RuntimeException('Stripe not configured.');
    $subscriptionId = preg_replace('/[^a-zA-Z0-9_]/', '', $subscriptionId);
    if ($subscriptionId === '') throw new RuntimeException('Invalid subscription ID.');
    $url = 'https://api.stripe.com/v1/subscriptions/' . $subscriptionId;
    $headers = ['Authorization: Bearer ' . $secret];
    $result = billing_http_get($url, $headers, $cfg);
    $data = json_decode($result['body'], true);
    if ($result['code'] !== 200 || !is_array($data)) {
        $err = is_array($data) ? ($data['error']['message'] ?? '') : '';
        throw new RuntimeException('Stripe subscription retrieve failed: ' . ($err ?: 'HTTP ' . $result['code']));
    }
    return $data;
}

/**
 * When Checkout mode=subscription, load Subscription and map billing fields for license rows.
 *
 * @return array{subscriptionExpiresAt:string, stripeCustomerId:string, stripeSubscriptionId:string, subscriptionStatus:string, subscriptionCancelAtPeriodEnd:bool}
 */
function stripe_checkout_session_subscription_license_params(array $session, array $billingCfg): array {
    $out = [
        'subscriptionExpiresAt' => '',
        'stripeCustomerId' => '',
        'stripeSubscriptionId' => '',
        'subscriptionStatus' => '',
        'subscriptionCancelAtPeriodEnd' => false,
    ];
    if (($session['mode'] ?? '') !== 'subscription') {
        return $out;
    }
    $subRef = $session['subscription'] ?? '';
    $subId = is_string($subRef) ? $subRef : (is_array($subRef) ? (string) ($subRef['id'] ?? '') : '');
    if ($subId === '') {
        return $out;
    }
    $cust = $session['customer'] ?? '';
    $custId = is_string($cust) ? $cust : (is_array($cust) ? (string) ($cust['id'] ?? '') : '');
    $sub = stripe_retrieve_subscription($billingCfg, $subId);
    $pe = (int) ($sub['current_period_end'] ?? 0);
    if ($pe > 0) {
        $out['subscriptionExpiresAt'] = gmdate('Y-m-d\TH:i:s\Z', $pe);
    }
    $out['stripeSubscriptionId'] = $subId;
    $out['stripeCustomerId'] = $custId;
    $out['subscriptionStatus'] = (string) ($sub['status'] ?? 'active');
    $out['subscriptionCancelAtPeriodEnd'] = !empty($sub['cancel_at_period_end']);
    return $out;
}

/**
 * Customer-facing billing portal: update payment method, cancel subscription, view invoices.
 * Enable the portal in Stripe Dashboard → Settings → Customer portal.
 */
function stripe_create_billing_portal_session(array $cfg, string $customerId, string $returnUrl): string {
    $secret = $cfg['stripe_secret_key'] ?? '';
    if ($secret === '') throw new RuntimeException('Stripe not configured.');
    $customerId = preg_replace('/[^a-zA-Z0-9_]/', '', $customerId);
    if ($customerId === '' || strpos($customerId, 'cus_') !== 0) {
        throw new RuntimeException('Invalid Stripe customer ID.');
    }
    if ($returnUrl === '' || !preg_match('#^https?://#i', $returnUrl)) {
        throw new RuntimeException('Invalid return URL for billing portal.');
    }
    $payload = http_build_query([
        'customer' => $customerId,
        'return_url' => $returnUrl,
    ]);
    $headers = [
        'Authorization: Bearer ' . $secret,
        'Content-Type: application/x-www-form-urlencoded',
    ];
    $result = billing_http_post('https://api.stripe.com/v1/billing_portal/sessions', $payload, $headers, $cfg);
    $data = json_decode($result['body'], true);
    if ($result['code'] !== 200 || !is_array($data)) {
        $err = is_array($data) ? ($data['error']['message'] ?? '') : '';
        throw new RuntimeException('Stripe billing portal error: ' . ($err ?: 'HTTP ' . $result['code']));
    }
    if (empty($data['url'])) throw new RuntimeException('Stripe did not return billing portal URL.');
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
    $t = '';
    $v1s = [];
    foreach (explode(',', $signatureHeader) as $part) {
        $kv = explode('=', trim($part), 2);
        if (count($kv) !== 2) {
            continue;
        }
        if ($kv[0] === 't') {
            $t = $kv[1];
        } elseif ($kv[0] === 'v1' && $kv[1] !== '') {
            $v1s[] = $kv[1];
        }
    }
    if ($t === '' || $v1s === []) throw new RuntimeException('Invalid Stripe signature.');
    $timestamp = (int) $t;
    if ($timestamp < time() - STRIPE_WEBHOOK_MAX_AGE_SEC || $timestamp > time() + 60) {
        throw new RuntimeException('Stripe webhook timestamp out of range (replay?).');
    }
    $signed = $t . '.' . $rawBody;
    $expected = hash_hmac('sha256', $signed, $webhookSecret);
    $ok = false;
    foreach ($v1s as $v1) {
        if (hash_equals($expected, $v1)) {
            $ok = true;
            break;
        }
    }
    if (!$ok) throw new RuntimeException('Stripe signature verification failed.');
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

// ---------- Stripe catalog (Products & Prices API for admin UI) ----------

/** @param array<string, string> $queryParams */
function stripe_collect_paginated_get(array $cfg, string $resourcePath, array $queryParams = []): array {
    $secret = $cfg['stripe_secret_key'] ?? '';
    if ($secret === '') {
        throw new RuntimeException('Stripe not configured.');
    }
    $resourcePath = trim($resourcePath, '/');
    $items = [];
    $startingAfter = null;
    for ($page = 0; $page < 50; $page++) {
        $q = array_merge($queryParams, ['limit' => '100']);
        if ($startingAfter !== null) {
            $q['starting_after'] = $startingAfter;
        }
        $url = 'https://api.stripe.com/v1/' . $resourcePath . '?' . http_build_query($q);
        $result = billing_http_get($url, ['Authorization: Bearer ' . $secret], $cfg);
        $data = json_decode($result['body'], true);
        if ($result['code'] !== 200 || !is_array($data)) {
            $err = is_array($data) ? (string) ($data['error']['message'] ?? '') : '';
            throw new RuntimeException('Stripe list failed: ' . ($err !== '' ? $err : 'HTTP ' . $result['code']));
        }
        $chunk = $data['data'] ?? [];
        if (!is_array($chunk)) {
            break;
        }
        foreach ($chunk as $row) {
            $items[] = $row;
        }
        if (empty($data['has_more']) || $chunk === []) {
            break;
        }
        $last = end($chunk);
        $startingAfter = is_array($last) ? (string) ($last['id'] ?? '') : '';
        if ($startingAfter === '') {
            break;
        }
    }
    return $items;
}

/** @return array{id:string,active:bool,currency:string,unit_amount:int,type:string,interval:string,interval_count:int,nickname:string} */
function stripe_admin_normalize_price(array $pr): array {
    $type = (string) ($pr['type'] ?? 'one_time');
    $rec = $pr['recurring'] ?? null;
    $interval = is_array($rec) ? (string) ($rec['interval'] ?? '') : '';
    $ic = is_array($rec) ? (int) ($rec['interval_count'] ?? 1) : 1;
    return [
        'id' => (string) ($pr['id'] ?? ''),
        'active' => !empty($pr['active']),
        'currency' => strtolower((string) ($pr['currency'] ?? 'usd')),
        'unit_amount' => (int) ($pr['unit_amount'] ?? 0),
        'type' => $type,
        'interval' => $interval,
        'interval_count' => $ic,
        'nickname' => (string) ($pr['nickname'] ?? ''),
    ];
}

/**
 * @return list<array{id:string,name:string,description:string,active:bool,metadata:array<string,string>,prices:list<array<string,mixed>>}>
 */
function stripe_admin_fetch_catalog(array $cfg): array {
    $rawProducts = stripe_collect_paginated_get($cfg, 'products', []);
    $out = [];
    foreach ($rawProducts as $p) {
        if (!is_array($p) || ($p['id'] ?? '') === '') {
            continue;
        }
        $pid = (string) $p['id'];
        $pricesRaw = stripe_collect_paginated_get($cfg, 'prices', ['product' => $pid]);
        $prices = [];
        foreach ($pricesRaw as $pr) {
            if (is_array($pr)) {
                $prices[] = stripe_admin_normalize_price($pr);
            }
        }
        $meta = $p['metadata'] ?? [];
        if (!is_array($meta)) {
            $meta = [];
        }
        $metaStr = [];
        foreach ($meta as $k => $v) {
            $metaStr[(string) $k] = (string) $v;
        }
        $out[] = [
            'id' => $pid,
            'name' => (string) ($p['name'] ?? ''),
            'description' => (string) ($p['description'] ?? ''),
            'active' => !empty($p['active']),
            'metadata' => $metaStr,
            'prices' => $prices,
        ];
    }
    return $out;
}

function stripe_post_form_to_stripe(array $cfg, string $methodPath, array $payload): array {
    $secret = $cfg['stripe_secret_key'] ?? '';
    if ($secret === '') {
        throw new RuntimeException('Stripe not configured.');
    }
    $methodPath = trim($methodPath, '/');
    $body = http_build_query($payload);
    $headers = [
        'Authorization: Bearer ' . $secret,
        'Content-Type: application/x-www-form-urlencoded',
    ];
    $result = billing_http_post('https://api.stripe.com/v1/' . $methodPath, $body, $headers, $cfg);
    $data = json_decode($result['body'], true);
    if (!is_array($data)) {
        throw new RuntimeException('Stripe invalid response (HTTP ' . $result['code'] . ').');
    }
    if ($result['code'] < 200 || $result['code'] >= 300 || isset($data['error'])) {
        $err = (string) ($data['error']['message'] ?? '');
        throw new RuntimeException($err !== '' ? $err : 'Stripe HTTP ' . $result['code']);
    }
    return $data;
}

function stripe_post_form_expect_id(array $cfg, string $endpoint, array $payload): string {
    $data = stripe_post_form_to_stripe($cfg, $endpoint, $payload);
    $id = (string) ($data['id'] ?? '');
    if ($id === '') {
        throw new RuntimeException('Stripe did not return an id.');
    }
    return $id;
}

/** @param array<string, string> $metadata Keys [a-z0-9_]{1,40} */
function stripe_create_product_api(array $cfg, string $name, string $description = '', array $metadata = []): string {
    $payload = ['name' => substr($name, 0, 256)];
    if ($description !== '') {
        $payload['description'] = substr($description, 0, 2000);
    }
    foreach ($metadata as $k => $v) {
        $ks = (string) $k;
        if (!preg_match('/^[a-z0-9_]{1,40}$/', $ks)) {
            continue;
        }
        $payload['metadata[' . $ks . ']'] = substr((string) $v, 0, 500);
    }
    return stripe_post_form_expect_id($cfg, 'products', $payload);
}

function stripe_create_recurring_price(array $cfg, string $productId, int $unitAmountCents, string $currency = 'usd'): string {
    $productId = preg_replace('/[^a-zA-Z0-9_]/', '', $productId);
    if ($productId === '' || strpos($productId, 'prod_') !== 0) {
        throw new RuntimeException('Invalid Stripe product id.');
    }
    if ($unitAmountCents < 1) {
        throw new RuntimeException('Unit amount must be at least 1 cent.');
    }
    $payload = [
        'product' => $productId,
        'currency' => strtolower($currency),
        'unit_amount' => (string) $unitAmountCents,
        'recurring[interval]' => 'month',
        'recurring[interval_count]' => '1',
    ];
    return stripe_post_form_expect_id($cfg, 'prices', $payload);
}

function stripe_create_onetime_price(array $cfg, string $productId, int $unitAmountCents, string $currency = 'usd'): string {
    $productId = preg_replace('/[^a-zA-Z0-9_]/', '', $productId);
    if ($productId === '' || strpos($productId, 'prod_') !== 0) {
        throw new RuntimeException('Invalid Stripe product id.');
    }
    if ($unitAmountCents < 1) {
        throw new RuntimeException('Unit amount must be at least 1 cent.');
    }
    $payload = [
        'product' => $productId,
        'currency' => strtolower($currency),
        'unit_amount' => (string) $unitAmountCents,
    ];
    return stripe_post_form_expect_id($cfg, 'prices', $payload);
}

function stripe_set_price_active(array $cfg, string $priceId, bool $active): void {
    $priceId = preg_replace('/[^a-zA-Z0-9_]/', '', $priceId);
    if ($priceId === '' || strpos($priceId, 'price_') !== 0) {
        throw new RuntimeException('Invalid price id.');
    }
    stripe_post_form_to_stripe($cfg, 'prices/' . $priceId, ['active' => $active ? 'true' : 'false']);
}

function stripe_set_product_active(array $cfg, string $productId, bool $active): void {
    $productId = preg_replace('/[^a-zA-Z0-9_]/', '', $productId);
    if ($productId === '' || strpos($productId, 'prod_') !== 0) {
        throw new RuntimeException('Invalid product id.');
    }
    stripe_post_form_to_stripe($cfg, 'products/' . $productId, ['active' => $active ? 'true' : 'false']);
}

function stripe_update_product_name(array $cfg, string $productId, string $name): void {
    $productId = preg_replace('/[^a-zA-Z0-9_]/', '', $productId);
    if ($productId === '' || strpos($productId, 'prod_') !== 0) {
        throw new RuntimeException('Invalid product id.');
    }
    stripe_post_form_to_stripe($cfg, 'products/' . $productId, ['name' => substr($name, 0, 256)]);
}

function stripe_find_product_id_by_plan_metadata(array $cfg, string $planId): ?string {
    $rawProducts = stripe_collect_paginated_get($cfg, 'products', []);
    foreach ($rawProducts as $p) {
        if (!is_array($p)) {
            continue;
        }
        $meta = $p['metadata'] ?? [];
        if (!is_array($meta)) {
            continue;
        }
        if ((string) ($meta['bsafe_plan_id'] ?? '') === $planId) {
            $id = (string) ($p['id'] ?? '');
            return $id !== '' ? $id : null;
        }
    }
    return null;
}

/**
 * Build HTML option list for mapping dropdowns. $kind is subscription|perpetual.
 *
 * @param list<array<string,mixed>>|null $catalogProducts from stripe_admin_fetch_catalog
 */
function stripe_admin_options_for_map(?array $catalogProducts, string $kind, string $selectedPriceId): string {
    $selectedPriceId = trim($selectedPriceId);
    $html = '<option value="">(none - use dynamic checkout amounts)</option>';
    $foundSelected = false;
    if ($catalogProducts === null) {
        if ($selectedPriceId !== '' && preg_match('/^price_[a-zA-Z0-9]+$/', $selectedPriceId)) {
            $html .= '<option value="' . htmlspecialchars($selectedPriceId, ENT_QUOTES, 'UTF-8') . '" selected>'
                . htmlspecialchars('Mapped: ' . $selectedPriceId . ' (load catalog to verify)', ENT_QUOTES, 'UTF-8') . '</option>';
        }
        return $html;
    }
    foreach ($catalogProducts as $prod) {
        if (!is_array($prod)) {
            continue;
        }
        $pname = htmlspecialchars((string) ($prod['name'] ?? ''), ENT_QUOTES, 'UTF-8');
        $pid = htmlspecialchars((string) ($prod['id'] ?? ''), ENT_QUOTES, 'UTF-8');
        $prices = $prod['prices'] ?? [];
        if (!is_array($prices)) {
            continue;
        }
        foreach ($prices as $pr) {
            if (!is_array($pr)) {
                continue;
            }
            $type = (string) ($pr['type'] ?? '');
            $interval = (string) ($pr['interval'] ?? '');
            $ic = (int) ($pr['interval_count'] ?? 1);
            $isSubCandidate = ($type === 'recurring' && $interval === 'month' && $ic === 1);
            $isPermCandidate = ($type === 'one_time');
            if ($kind === 'subscription' && !$isSubCandidate) {
                continue;
            }
            if ($kind === 'perpetual' && !$isPermCandidate) {
                continue;
            }
            $priceId = (string) ($pr['id'] ?? '');
            if ($priceId === '' || strpos($priceId, 'price_') !== 0) {
                continue;
            }
            $amt = (int) ($pr['unit_amount'] ?? 0);
            $cur = strtoupper((string) ($pr['currency'] ?? 'usd'));
            $label = $pname . ' - ' . $cur . ' ' . number_format($amt / 100, 2) . ($kind === 'subscription' ? '/mo per seat' : ' per seat one-time');
            if (empty($pr['active'])) {
                $label .= ' (inactive)';
            }
            $label .= ' - ' . $priceId;
            if ($priceId === $selectedPriceId) {
                $foundSelected = true;
            }
            $sel = ($priceId === $selectedPriceId) ? ' selected' : '';
            $html .= '<option value="' . htmlspecialchars($priceId, ENT_QUOTES, 'UTF-8') . '"' . $sel . '>' . htmlspecialchars($label, ENT_QUOTES, 'UTF-8') . '</option>';
        }
    }
    if ($selectedPriceId !== '' && !$foundSelected && preg_match('/^price_[a-zA-Z0-9]+$/', $selectedPriceId)) {
        $html .= '<option value="' . htmlspecialchars($selectedPriceId, ENT_QUOTES, 'UTF-8') . '" selected>'
            . htmlspecialchars('Mapped: ' . $selectedPriceId . ' (reload catalog if missing)', ENT_QUOTES, 'UTF-8') . '</option>';
    }
    return $html;
}
