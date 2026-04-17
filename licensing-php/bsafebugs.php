<?php
/**
 * Minimal diagnostic script. Loopback-only by design: serves over HTTP only
 * when the request originates from 127.0.0.1 / ::1 on the same machine. The
 * old BSAFE_DEBUG=1 remote bypass has been removed because it shipped enabled
 * to staging and exposed config/storage internals to anyone who could send a
 * request. If you really must inspect a remote install, run this file from
 * the CLI (`php bsafebugs.php`) where it is unauthenticated but local-only.
 *
 * To temporarily allow non-loopback access for an in-band diagnosis, set
 * BSAFE_BUGS_ALLOW_REMOTE=1 in the server environment AND restart php-fpm /
 * the webserver. There is no per-request override.
 */
declare(strict_types=1);

$remote = $_SERVER['REMOTE_ADDR'] ?? '';
$isLoopback = in_array($remote, ['127.0.0.1', '::1'], true);
$isCli = php_sapi_name() === 'cli';
$envAllowRemote = getenv('BSAFE_BUGS_ALLOW_REMOTE') === '1';

$allow = $isCli || $isLoopback || $envAllowRemote;

if (!$allow) {
    // Generic 404 (not 403) so probes cannot fingerprint that the file exists.
    http_response_code(404);
    exit('Not Found');
}

if ($envAllowRemote && !$isLoopback && !$isCli) {
    error_log('bsafebugs: serving non-loopback request because BSAFE_BUGS_ALLOW_REMOTE=1; remote=' . $remote);
}

header('Content-Type: application/json; charset=utf-8');

$appRoot = __DIR__;

$configPath = $appRoot . DIRECTORY_SEPARATOR . 'config.php';
$configLoaded = is_file($configPath);
$cfg = [];
if ($configLoaded) {
    try {
        $cfg = (require $configPath);
        if (!is_array($cfg)) {
            $cfg = [];
        }
    } catch (Throwable $e) {
        $configLoaded = false;
        $cfg['_load_error'] = $e->getMessage();
    }
}

$dataDir = $cfg['data_dir'] ?? $appRoot . DIRECTORY_SEPARATOR . 'lic-data';
if (!preg_match('#^[a-zA-Z0-9_./\\\\:-]+$#', $dataDir)) {
    $dataDir = $appRoot . DIRECTORY_SEPARATOR . 'lic-data';
}
$dataDirWritable = is_dir($dataDir) && is_writable($dataDir);

$storageMode = $cfg['storage'] ?? 'json';
if (!in_array($storageMode, ['json', 'pdo'], true)) {
    $storageMode = 'json';
}

echo json_encode([
    'document_root' => $_SERVER['DOCUMENT_ROOT'] ?? '',
    'script_dir' => $appRoot,
    'config_path' => $configPath,
    'config_exists' => is_file($configPath),
    'config_loaded' => $configLoaded,
    'data_dir' => $dataDir,
    'data_dir_writable' => $dataDirWritable,
    'storage' => $storageMode,
    'php_version' => PHP_VERSION,
], JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES);
