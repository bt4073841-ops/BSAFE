<?php
/**
 * Router for PHP built-in web server (dev only).
 * Usage: from licensing-php dir: php -S localhost:8080 -t public public/router.php
 * Sends non-file requests to the main index.php so clean URLs and API work.
 */
$appRoot = dirname(__DIR__);
if (!defined('BSAFE_PHP_ROOT')) {
    define('BSAFE_PHP_ROOT', $appRoot);
}

$uri = parse_url($_SERVER['REQUEST_URI'] ?? '/', PHP_URL_PATH);
if ($uri === '' || $uri === '/') {
    $uri = '/';
}
// Let the server serve static assets directly (images, css, js) so they always load
if (preg_match('#^/(images|css|js)/#', $uri)) {
    return false;
}
// Any other existing file under public/ (e.g. router.php, README)
$file = __DIR__ . str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $uri);
if ($uri !== '/' && is_file($file)) {
    $realFile = realpath($file);
    $realDir = realpath(__DIR__);
    if ($realFile !== false && $realDir !== false && ($realFile === $realDir || strpos($realFile, $realDir . DIRECTORY_SEPARATOR) === 0)) {
        return false;
    }
}
$_SERVER['SCRIPT_NAME'] = '/index.php';
$_SERVER['SCRIPT_FILENAME'] = $appRoot . DIRECTORY_SEPARATOR . 'index.php';
chdir($appRoot);
require $appRoot . DIRECTORY_SEPARATOR . 'index.php';
return true;
