<?php
/**
 * Router for PHP built-in server. Use: php -S localhost:8080 dev_server.php
 * Sets BSAFE_SKIP_CONFIG_CHECK=1 for local dev.
 */
putenv('BSAFE_SKIP_CONFIG_CHECK=1');
$_ENV['BSAFE_SKIP_CONFIG_CHECK'] = '1';

$uri = parse_url($_SERVER['REQUEST_URI'] ?? '/', PHP_URL_PATH);
$uri = '/' . trim($uri, '/');

// Serve static files directly
$static = __DIR__ . $uri;
if ($uri !== '/' && $uri !== '' && is_file($static) && !preg_match('/\.php$/', $uri)) {
    return false;
}

// All other requests go to index.php
chdir(__DIR__);
$_SERVER['SCRIPT_NAME'] = '/index.php';
require __DIR__ . '/index.php';
