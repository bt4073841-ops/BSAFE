<?php
/**
 * Security headers for production. Call early in request lifecycle.
 */
declare(strict_types=1);

function bsafe_security_headers(): void {
    $https = (!empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off')
        || (!empty($_SERVER['HTTP_X_FORWARDED_PROTO']) && $_SERVER['HTTP_X_FORWARDED_PROTO'] === 'https')
        || (!empty($_SERVER['HTTP_X_FORWARDED_SSL']) && $_SERVER['HTTP_X_FORWARDED_SSL'] === 'on');
    if ($https && !headers_sent()) {
        header('Strict-Transport-Security: max-age=31536000; includeSubDomains; preload');
    }
}
