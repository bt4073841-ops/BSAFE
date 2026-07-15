<?php
/**
 * QR encoder sanity tests (otpauth provisioning URIs).
 * Run: php tests/qr_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
require_once $root . '/includes/totp.php';
require_once $root . '/includes/qr.php';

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

echo "QR matrix generation\n";
$uri = totp_build_uri('BSAFE', 'admin@example.com', totp_generate_secret());
$matrix = qr_encode_matrix($uri);
assert_true(is_array($matrix) && count($matrix) >= 21, 'matrix is square and non-trivial size');
if (is_array($matrix) && $matrix !== []) {
    $rows = count($matrix);
    assert_true($rows === count($matrix[0] ?? []), 'matrix is square');
}

$svg = qr_svg($uri, 5, 4);
assert_true(is_string($svg) && strpos($svg, '<svg') !== false && strpos($svg, '<rect') !== false, 'SVG output');

$longUri = totp_build_uri('BSAFE', 'someone.with.a.longer.address@company.example.com', totp_generate_secret());
$longMatrix = qr_encode_matrix($longUri);
assert_true(is_array($longMatrix) && count($longMatrix) > 0, 'longer URI encodes');

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
