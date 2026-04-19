<?php
/**
 * Unit tests for bsafe_canonical_email_for_cap (audit W7.4).
 * Run: php tests/email_canonical_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
require_once $root . '/includes/email_canonical.php';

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

echo "bsafe_canonical_email_for_cap\n";
assert_eq('user@gmail.com', bsafe_canonical_email_for_cap('User@Gmail.com'), 'lowercase + domain');
assert_eq('user@gmail.com', bsafe_canonical_email_for_cap('  user@gmail.com  '), 'trim');
assert_eq('user@gmail.com', bsafe_canonical_email_for_cap('user+anything@gmail.com'), 'gmail +tag stripped');
assert_eq('user@gmail.com', bsafe_canonical_email_for_cap('u.s.e.r@gmail.com'), 'gmail dots ignored');
assert_eq('user@gmail.com', bsafe_canonical_email_for_cap('us.er+billing@googlemail.com'), 'googlemail aliased and tag stripped');
assert_eq('user@gmail.com', bsafe_canonical_email_for_cap('User+Newsletter@GoogleMail.COM'), 'mixed case googlemail');
assert_eq('alice@example.com', bsafe_canonical_email_for_cap('alice+work@example.com'), 'non-gmail +tag still stripped');
assert_eq('alice.smith@example.com', bsafe_canonical_email_for_cap('alice.smith@example.com'), 'non-gmail dots preserved');
assert_eq('', bsafe_canonical_email_for_cap(''), 'empty returns empty');
assert_eq('not-an-email', bsafe_canonical_email_for_cap('not-an-email'), 'no @ returns lowercased input');
assert_eq('user@gmail.com', bsafe_canonical_email_for_cap('user@gmail.com'), 'idempotent');
assert_eq(bsafe_canonical_email_for_cap('user+1@gmail.com'),
          bsafe_canonical_email_for_cap('us.er+2@googlemail.com'),
          'two attacker variants collapse to same key');
echo "\n";

echo "bsafe_email_looks_disposable\n";
assert_eq(true, bsafe_email_looks_disposable('foo@mailinator.com'), 'mailinator caught');
assert_eq(true, bsafe_email_looks_disposable('Foo+x@MAILINATOR.COM'), 'case + tag still caught');
assert_eq(false, bsafe_email_looks_disposable('foo@gmail.com'), 'gmail not disposable');
assert_eq(true, bsafe_email_looks_disposable('a@evil.com', ['evil.com']), 'custom blocklist honored');
assert_eq(false, bsafe_email_looks_disposable('a@safe.com', ['evil.com']), 'custom blocklist negative');
echo "\n";

echo "--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
