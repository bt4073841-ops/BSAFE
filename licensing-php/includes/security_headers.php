<?php
/**
 * Security headers for production. Call early in request lifecycle.
 */
declare(strict_types=1);

$_bsafe_csp_nonce = null;

function bsafe_csp_nonce(): string {
    global $_bsafe_csp_nonce;
    if ($_bsafe_csp_nonce === null) {
        $_bsafe_csp_nonce = base64_encode(random_bytes(16));
    }
    return $_bsafe_csp_nonce;
}

function bsafe_csp_nonce_attr(): string {
    return ' nonce="' . htmlspecialchars(bsafe_csp_nonce(), ENT_QUOTES, 'UTF-8') . '"';
}

function bsafe_security_headers(): void {
    $https = (!empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off')
        || (!empty($_SERVER['HTTP_X_FORWARDED_PROTO']) && $_SERVER['HTTP_X_FORWARDED_PROTO'] === 'https')
        || (!empty($_SERVER['HTTP_X_FORWARDED_SSL']) && $_SERVER['HTTP_X_FORWARDED_SSL'] === 'on');
    if (headers_sent()) return;
    if ($https) {
        header('Strict-Transport-Security: max-age=31536000; includeSubDomains; preload');
    }
    $nonce = bsafe_csp_nonce();
    header("Content-Security-Policy: default-src 'self'; script-src 'self' 'nonce-{$nonce}'; style-src 'self' 'nonce-{$nonce}' 'unsafe-inline'; img-src 'self' data: https:; font-src 'self'; connect-src 'self' https://checkout.stripe.com https://js.stripe.com; frame-src https://checkout.stripe.com https://js.stripe.com; frame-ancestors 'none'");
    header('X-Content-Type-Options: nosniff');
    header('X-Frame-Options: DENY');
    header('Referrer-Policy: strict-origin-when-cross-origin');
    header('Permissions-Policy: geolocation=(), microphone=(), camera=(), usb=(), interest-cohort=()');
}
