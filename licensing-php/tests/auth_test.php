<?php
/**
 * Unit tests for auth helpers (auth_hash_password, auth_verify_password, auth_generate_license_key).
 * Run: php tests/auth_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
require_once $root . '/auth.php';

$passed = 0;
$failed = 0;

function assert_eq($expected, $actual, string $name): void {
    global $passed, $failed;
    if ($expected === $actual) {
        $passed++;
        echo "  OK: $name\n";
    } else {
        $failed++;
        echo "  FAIL: $name (expected " . json_encode($expected) . ", got " . json_encode($actual) . ")\n";
    }
}

function assert_true(bool $v, string $name): void {
    assert_eq(true, $v, $name);
}

function assert_false(bool $v, string $name): void {
    assert_eq(false, $v, $name);
}

echo "auth_hash_password / auth_verify_password\n";
$password = 'TestPassword123';
$hash = auth_hash_password($password);
assert_true(strpos($hash, 'pbkdf2$') === 0, 'hash starts with pbkdf2$');
assert_true(auth_verify_password($password, $hash), 'verify correct password');
assert_false(auth_verify_password('WrongPassword', $hash), 'verify wrong password');
assert_false(auth_verify_password($password, 'invalid'), 'invalid packed format');
$hash2 = auth_hash_password($password);
assert_true($hash !== $hash2, 'two hashes differ (salt)');

echo "\nauth_generate_license_key\n";
$key1 = auth_generate_license_key();
$key2 = auth_generate_license_key();
assert_true(preg_match('/^BSAFE-[a-f0-9]{8}-[a-f0-9]{8}-[a-f0-9]{8}-[a-f0-9]{8}$/', $key1) === 1, 'format BSAFE-xxxx-xxxx-xxxx-xxxx');
assert_true($key1 !== $key2, 'keys are unique');

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
