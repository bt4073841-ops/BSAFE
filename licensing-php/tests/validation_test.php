<?php
/**
 * Unit tests for validation helpers.
 * Run: php tests/validation_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
require_once $root . '/includes/validation.php';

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

echo "validation_email\n";
assert_eq('a@b.co', validation_email('a@b.co'), 'valid simple');
assert_eq('user@example.com', validation_email('  User@Example.COM  '), 'normalizes trim and case');
assert_eq(null, validation_email(''), 'empty');
assert_eq(null, validation_email(null), 'null');
assert_eq(null, validation_email('invalid'), 'no @');
assert_eq(null, validation_email('a@b'), 'no tld');
assert_eq(null, validation_email('@b.co'), 'missing local');
assert_eq(null, validation_email('a@.co'), 'empty domain');

echo "\nvalidation_password\n";
$r = validation_password('Short1');
assert_false($r['ok'], 'too short');
assert_true(strpos($r['error'] ?? '', '8') !== false, 'error mentions min');

$r = validation_password('nouppercase1');
assert_false($r['ok'], 'no upper');
$r = validation_password('NOLOWERCASE1');
assert_false($r['ok'], 'no lower');
$r = validation_password('NoDigitsHere');
assert_false($r['ok'], 'no digit');
$r = validation_password('ValidPass1');
assert_true($r['ok'], 'valid default');

$r = validation_password('symonly', ['require_symbol' => true, 'require_upper' => false, 'require_lower' => false, 'require_digit' => false]);
assert_false($r['ok'], 'symbol required but missing');
$r = validation_password('symonly!', ['require_symbol' => true, 'require_upper' => false, 'require_lower' => false, 'require_digit' => false]);
assert_true($r['ok'], 'valid with symbol when required');
$r = validation_password('Test1234');
assert_true($r['ok'], 'valid default no symbol');

$r = validation_password('a', ['min_length' => 1, 'require_upper' => false, 'require_lower' => false, 'require_digit' => false]);
assert_true($r['ok'], 'relaxed rules');

echo "\nvalidation_alpha_num\n";
assert_eq('abc123', validation_alpha_num('abc123'), 'valid');
assert_eq(null, validation_alpha_num('abc 123'), 'space invalid');
assert_eq(null, validation_alpha_num('abc-123'), 'dash invalid');

echo "\nvalidation_alpha_num_space\n";
assert_eq('abc 123', validation_alpha_num_space('abc 123'), 'valid with space');

echo "\nvalidation_num\n";
assert_eq('123', validation_num('123'), 'valid');
assert_eq(null, validation_num('12.3'), 'decimal invalid');

echo "\nvalidation_password_rules_for_client\n";
$rules = validation_password_rules_for_client(null);
assert_eq(8, $rules['min_length'], 'default min');
assert_eq(true, $rules['require_upper'], 'default require_upper');

echo "\nvalidation_path_under\n";
$sep = DIRECTORY_SEPARATOR;
assert_true(validation_path_under('/var/data' . $sep . 'releases/file.msi', '/var/data'), 'file under dir');
assert_true(validation_path_under('/var/data', '/var/data'), 'dir equals dir');
assert_false(validation_path_under('/var/data2' . $sep . 'releases/file.msi', '/var/data'), 'sibling dir rejected');
assert_false(validation_path_under('/var/dat' . $sep . 'releases/file.msi', '/var/data'), 'prefix rejected');

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
