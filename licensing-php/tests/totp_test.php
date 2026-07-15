<?php
/**
 * TOTP (RFC 6238) and backup-code unit tests.
 * Run: php tests/totp_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
require_once $root . '/includes/totp.php';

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

function assert_eq($expected, $actual, string $name): void {
    assert_true($expected === $actual, $name . ' (expected ' . json_encode($expected) . ', got ' . json_encode($actual) . ')');
}

echo "RFC 6238 official test vectors\n";
assert_true(totp_self_test(), 'totp_self_test()');

$secretB32 = totp_base32_encode('12345678901234567890');
assert_eq('287082', totp_code_at($secretB32, 59), 'vector T=59');
assert_eq('081804', totp_code_at($secretB32, 1111111109), 'vector T=1111111109');

echo "\nBase32 round-trip\n";
$raw = random_bytes(20);
$b32 = totp_base32_encode($raw);
assert_eq($raw, totp_base32_decode($b32), 'base32 encode/decode');

echo "\nVerification window\n";
$liveSecret = totp_generate_secret();
$liveCode = totp_code_at($liveSecret);
assert_true(totp_verify($liveSecret, $liveCode, 0), 'exact step verifies');
assert_true(!totp_verify($liveSecret, '000000', 0), 'wrong code rejected');

echo "\notpauth URI\n";
$uri = totp_build_uri('BSAFE', 'user@example.com', $liveSecret);
assert_true(strpos($uri, 'otpauth://totp/') === 0, 'otpauth scheme');
assert_true(strpos($uri, 'secret=' . $liveSecret) !== false, 'secret in URI');

echo "\nBackup codes\n";
$codes = totp_generate_backup_codes(10);
assert_eq(10, count($codes), 'generates 10 codes');
assert_true(preg_match('/^[23456789abcdefghjkmnpqrstuvwxyz]{5}-[23456789abcdefghjkmnpqrstuvwxyz]{5}$/', $codes[0]) === 1, 'backup code format');
$norm = totp_normalize_backup_code($codes[0]);
assert_true(strlen($norm) === 10, 'normalized backup length');

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
