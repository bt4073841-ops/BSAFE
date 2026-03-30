<?php
/**
 * Secret storage helpers for encrypting sensitive values at rest.
 * Format: enc:v1:<base64(nonce||tag||ciphertext)> using AES-256-GCM.
 *
 * Key resolution order: config secret_store_key, env BSAFE_SECRET_STORE_KEY,
 * site setting secret_store_key, then auto-generate into site settings (like auth_secret).
 */
declare(strict_types=1);

/** Decode 64-char hex or base64(32 bytes) key material to raw 32-byte key. */
function secret_store_decode_key_raw(string $raw): string {
    $raw = trim($raw);
    if ($raw === '') return '';
    if (preg_match('/^[0-9a-f]{64}$/i', $raw)) {
        $bin = hex2bin($raw);
        return $bin === false ? '' : $bin;
    }
    $b64 = base64_decode($raw, true);
    if ($b64 !== false && strlen($b64) === 32) return $b64;
    return '';
}

/**
 * Key from config, env, or site settings only (no DB writes). Safe for GET / health checks.
 */
function secret_store_get_configured_key_bytes(?object $store, array $cfg): string {
    $raw = trim((string) ($cfg['secret_store_key'] ?? ''));
    if ($raw === '') {
        $raw = trim((string) (getenv('BSAFE_SECRET_STORE_KEY') ?: ''));
    }
    if ($raw === '' && $store !== null) {
        $raw = trim((string) ($store->getSiteSetting('secret_store_key') ?: ''));
    }
    return secret_store_decode_key_raw($raw);
}

/**
 * Resolve 32-byte AES key for encrypt/decrypt. When $store is set and no key is configured,
 * generates one and saves base64(secret_store_key) to site settings.
 */
function secret_store_resolve_key_bytes(?object $store, array $cfg): string {
    $bin = secret_store_get_configured_key_bytes($store, $cfg);
    if ($bin !== '') return $bin;
    if ($store === null) return '';
    $genB64 = base64_encode(random_bytes(32));
    $now = gmdate('Y-m-d\TH:i:s\Z');
    $store->upsertSiteSetting('secret_store_key', $genB64, $now);
    $bin = secret_store_decode_key_raw($genB64);
    return $bin;
}

/**
 * True if OAuth/secret encryption can run: key already configured, or $store is set so one
 * can be auto-generated on first encrypt (admin and API with storage).
 */
function secret_store_has_key(?object $store, array $cfg): bool {
    if (secret_store_get_configured_key_bytes($store, $cfg) !== '') return true;
    return $store !== null;
}

/** How the secret-store key is sourced (for admin display). */
function secret_store_key_source(?object $store, array $cfg): string {
    $rawCfg = trim((string) ($cfg['secret_store_key'] ?? ''));
    if ($rawCfg !== '') return 'config.php';
    $rawEnv = trim((string) (getenv('BSAFE_SECRET_STORE_KEY') ?: ''));
    if ($rawEnv !== '') return 'environment';
    if ($store !== null && trim((string) ($store->getSiteSetting('secret_store_key') ?: '')) !== '') {
        return 'site settings';
    }
    return 'will auto-generate on first use';
}

function secret_store_is_encrypted(string $stored): bool {
    return strpos($stored, 'enc:v1:') === 0;
}

/** @return 'empty'|'encrypted'|'plaintext' */
function secret_store_oauth_secret_status(string $stored): string {
    $stored = trim($stored);
    if ($stored === '') return 'empty';
    if (secret_store_is_encrypted($stored)) return 'encrypted';
    return 'plaintext';
}

function secret_store_encrypt_value(string $plain, ?object $store, array $cfg): string {
    $plain = (string) $plain;
    if ($plain === '') return '';
    $key = secret_store_resolve_key_bytes($store, $cfg);
    if ($key === '') throw new RuntimeException('Secret store key is missing.');
    if (!function_exists('openssl_encrypt')) throw new RuntimeException('OpenSSL extension is required for secret encryption.');
    $nonce = random_bytes(12);
    $tag = '';
    $cipher = openssl_encrypt($plain, 'aes-256-gcm', $key, OPENSSL_RAW_DATA, $nonce, $tag, '', 16);
    if ($cipher === false || strlen($tag) !== 16) {
        throw new RuntimeException('Could not encrypt secret.');
    }
    return 'enc:v1:' . base64_encode($nonce . $tag . $cipher);
}

function secret_store_decrypt_value(string $stored, ?object $store, array $cfg): string {
    $stored = (string) $stored;
    if ($stored === '') return '';
    if (!secret_store_is_encrypted($stored)) return $stored; // legacy plaintext
    $key = secret_store_resolve_key_bytes($store, $cfg);
    if ($key === '') throw new RuntimeException('Secret store key is missing.');
    if (!function_exists('openssl_decrypt')) throw new RuntimeException('OpenSSL extension is required for secret decryption.');
    $payloadB64 = substr($stored, 7);
    $payload = base64_decode($payloadB64, true);
    if ($payload === false || strlen($payload) < 12 + 16 + 1) throw new RuntimeException('Invalid encrypted secret format.');
    $nonce = substr($payload, 0, 12);
    $tag = substr($payload, 12, 16);
    $cipher = substr($payload, 28);
    $plain = openssl_decrypt($cipher, 'aes-256-gcm', $key, OPENSSL_RAW_DATA, $nonce, $tag, '');
    if ($plain === false) throw new RuntimeException('Could not decrypt secret.');
    return $plain;
}
