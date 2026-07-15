<?php
/**
 * Agent entitlement signing key (RSA). Portal login does not require this;
 * it is auto-created on first use so fresh HTTPS installs are not blocked.
 */
declare(strict_types=1);

function bsafe_license_private_key_path(array $cfg, string $dataDir): string
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    $configured = $cfg['private_key'] ?? null;
    if (is_string($configured) && trim($configured) !== '') {
        return str_replace(['/', '\\'], DIRECTORY_SEPARATOR, trim($configured));
    }
    return $dataDir . DIRECTORY_SEPARATOR . 'license_private_key.pem';
}

/**
 * Load or create the license signing private key PEM. Returns empty string if OpenSSL unavailable.
 */
function bsafe_resolve_license_private_key_pem(array $cfg, string $dataDir): string
{
    if (!extension_loaded('openssl')) {
        return '';
    }

    $privateKeyPath = bsafe_license_private_key_path($cfg, $dataDir);
    if (is_file($privateKeyPath)) {
        $pem = file_get_contents($privateKeyPath);
        return is_string($pem) && $pem !== '' ? $pem : '';
    }

    $configured = $cfg['private_key'] ?? null;
    if (is_string($configured) && trim($configured) !== '' && realpath($configured) !== realpath($privateKeyPath)) {
        error_log('[BSAFE] Configured private_key path missing: ' . $privateKeyPath);
        return '';
    }

    if (getenv('BSAFE_NO_KEY_AUTOGEN') === '1') {
        error_log('[BSAFE] License private key missing; set BSAFE_NO_KEY_AUTOGEN=0 or upload license_private_key.pem');
        return '';
    }

    $dir = dirname($privateKeyPath);
    if (!is_dir($dir) && !@mkdir($dir, 0755, true)) {
        error_log('[BSAFE] Cannot create directory for license private key: ' . $dir);
        return '';
    }

    $key = openssl_pkey_new([
        'private_key_bits' => 2048,
        'private_key_type' => OPENSSL_KEYTYPE_RSA,
    ]);
    if ($key === false) {
        error_log('[BSAFE] openssl_pkey_new failed for license private key');
        return '';
    }
    if (!openssl_pkey_export_to_file($key, $privateKeyPath, null, ['private_key_bits' => 2048])) {
        if (is_resource($key)) {
            openssl_free_key($key);
        }
        error_log('[BSAFE] Could not write license private key to ' . $privateKeyPath);
        return '';
    }
    if (is_resource($key)) {
        openssl_free_key($key);
    }
    @chmod($privateKeyPath, 0600);
    error_log('[BSAFE] Generated license private key at ' . $privateKeyPath . ' (fresh install).');

    $pem = file_get_contents($privateKeyPath);
    return is_string($pem) && $pem !== '' ? $pem : '';
}

/** @return array{ok:bool,path:string,message:string} */
function bsafe_license_key_status(array $cfg, string $dataDir): array
{
    $path = bsafe_license_private_key_path($cfg, $dataDir);
    if (is_file($path)) {
        return ['ok' => true, 'path' => $path, 'message' => 'License signing key present.'];
    }
    if (!extension_loaded('openssl')) {
        return ['ok' => false, 'path' => $path, 'message' => 'PHP OpenSSL extension is not loaded.'];
    }
    $pem = bsafe_resolve_license_private_key_pem($cfg, $dataDir);
    if ($pem !== '') {
        return ['ok' => true, 'path' => $path, 'message' => 'License signing key was created automatically.'];
    }
    return ['ok' => false, 'path' => $path, 'message' => 'License signing key missing and could not be created. Check lic-data writable.'];
}
