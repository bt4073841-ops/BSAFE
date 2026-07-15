<?php
/**
 * Run all unit test files. Exit code 0 if all pass, 1 if any fail.
 * Run: php tests/run_all.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
$testsDir = $root . DIRECTORY_SEPARATOR . 'tests';
$files = [
    'validation_test.php',
    'auth_test.php',
    'email_config_test.php',
    'rate_limit_test.php',
    'schema_migrations_test.php',
    'email_canonical_test.php',
    'enterprise_eval_test.php',
    'legal_pages_test.php',
    'totp_test.php',
    'qr_test.php',
    'mfa_login_test.php',
];

$failed = 0;
foreach ($files as $file) {
    $path = $testsDir . DIRECTORY_SEPARATOR . $file;
    if (!is_file($path)) {
        echo "Skip (missing): $file\n";
        continue;
    }
    echo "\n=== $file ===\n";
    passthru('php ' . escapeshellarg($path), $code);
    if ($code !== 0) {
        $failed++;
    }
}

echo "\n" . ($failed > 0 ? "Some tests failed.\n" : "All tests passed.\n");
exit($failed > 0 ? 1 : 0);
