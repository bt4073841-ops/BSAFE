<?php
/**
 * Minimal diagnostic script for localhost only.
 * Use to verify document root, config load, data dir, storage mode, PHP version.
 * Returns 403 when not from localhost (or when BSAFE_DEBUG is not set in dev).
 */
declare(strict_types=1);

$allow = (isset($_SERVER['REMOTE_ADDR']) && in_array($_SERVER['REMOTE_ADDR'], ['127.0.0.1', '::1'], true))
    || (getenv('BSAFE_DEBUG') === '1' && php_sapi_name() !== 'cli');

if (!$allow) {
    http_response_code(403);
    exit('Forbidden.');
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
