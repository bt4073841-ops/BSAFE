<?php
/**
 * Unit tests for rate_limit (max N per window).
 * Run: php tests/rate_limit_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
require_once $root . '/includes/rate_limit.php';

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

function assert_false(bool $v, string $name): void {
    assert_true(!$v, $name);
}

$testDir = sys_get_temp_dir() . DIRECTORY_SEPARATOR . 'bsafe_rate_limit_test_' . getmypid();
if (!is_dir($testDir)) {
    mkdir($testDir, 0755, true);
}

$key = 'test_' . time();
$window = 60;
$max = 3;

echo "rate_limit allow up to max\n";
assert_true(rate_limit($key, $testDir, $window, $max), '1st allowed');
assert_true(rate_limit($key, $testDir, $window, $max), '2nd allowed');
assert_true(rate_limit($key, $testDir, $window, $max), '3rd allowed');
assert_false(rate_limit($key, $testDir, $window, $max), '4th denied');

@unlink($testDir . DIRECTORY_SEPARATOR . 'rate_' . $key . '.json');
@rmdir($testDir);

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
