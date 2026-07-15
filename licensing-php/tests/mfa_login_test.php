<?php
/**
 * MFA login helper tests: method resolution, TOTP verify, encrypted secret at rest.
 * Run: php tests/mfa_login_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

if (!extension_loaded('pdo_sqlite')) {
    echo "SKIP: pdo_sqlite extension not loaded\n";
    exit(0);
}

$root = dirname(__DIR__);
require_once $root . '/includes/storage_interface.php';
require_once $root . '/storage_json.php';
require_once $root . '/auth.php';
require_once $root . '/includes/totp.php';
require_once $root . '/includes/secret_store.php';
require_once $root . '/includes/mfa_login.php';

// Session must start before any stdout (begin_challenge binds pending MFA to session).
require_once $root . '/includes/session_config.php';
if (session_status() === PHP_SESSION_NONE) {
    @session_start();
}

$passed = 0;
$failed = 0;

function assert_true(bool $v, string $name): void {
    global $passed, $failed;
    if ($v) {
        $passed++;
        echo "  OK: $name\n";
    } else {
        $failed++;
        echo "  FAIL: $name\n";
    }
}

$dataDir = sys_get_temp_dir() . DIRECTORY_SEPARATOR . 'bsafe_mfa_test_' . getmypid();
if (!is_dir($dataDir)) {
    mkdir($dataDir, 0755, true);
}
$store = new JsonStore($dataDir);
$cfg = ['secret_store_key' => base64_encode(random_bytes(32))];
$now = gmdate('Y-m-d\TH:i:s\Z');

echo "Method resolution\n";
$uid = 'usr-mfa-' . bin2hex(random_bytes(4));
$store->createUser($uid, 'mfa@test.local', auth_hash_password('x'), $now);
assert_true(bsafe_mfa_method_for_user($store, $uid) === 'none', 'no MFA by default');

$store->setUserMfaEnabled($uid, true, $now);
assert_true(bsafe_mfa_method_for_user($store, $uid) === 'email', 'email MFA active');

$secret = totp_generate_secret();
$secretEnc = secret_store_encrypt_value($secret, $store, $cfg);
$hashes = array_map(static fn($c) => auth_hash_password(totp_normalize_backup_code($c)), totp_generate_backup_codes(10));
$store->setUserTotp($uid, $secretEnc, true, $hashes, $now);
assert_true(bsafe_mfa_method_for_user($store, $uid) === 'authenticator', 'totp takes priority over email');

echo "\nTOTP verify + backup code consumption\n";
$code = totp_code_at($secret);
assert_true(bsafe_mfa_verify_totp_code($store, $cfg, $uid, $code), 'valid TOTP accepted');
assert_true(!bsafe_mfa_verify_totp_code($store, $cfg, $uid, '000000'), 'invalid TOTP rejected');
assert_true(secret_store_is_encrypted($store->getUserMfa($uid)['totp_secret']), 'secret encrypted at rest');

$mfa = $store->getUserMfa($uid);
$plainBackup = totp_generate_backup_codes(1)[0];
$store->setUserTotpBackupCodes($uid, [auth_hash_password(totp_normalize_backup_code($plainBackup))], $now);
assert_true(bsafe_mfa_verify_totp_code($store, $cfg, $uid, $plainBackup), 'backup code accepted once');
assert_true(!bsafe_mfa_verify_totp_code($store, $cfg, $uid, $plainBackup), 'backup code consumed');

echo "\nBegin challenge (authenticator = no email)\n";
$begin = bsafe_mfa_begin_challenge($store, $cfg, $uid, 'mfa@test.local', '/account');
assert_true($begin['ok'] === true && ($begin['method'] ?? '') === 'totp', 'totp challenge begins without error');

// Cleanup temp JSON shards
foreach (glob($dataDir . DIRECTORY_SEPARATOR . '*') ?: [] as $f) {
    if (is_file($f)) {
        @unlink($f);
    }
}
@rmdir($dataDir);

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
