<?php
declare(strict_types=1);
/**
 * Simulate fresh install startup. Run from licensing-php: php tests/fresh_boot_test.php
 */
$root = dirname(__DIR__);
$td = $root . DIRECTORY_SEPARATOR . 'lic-data-fresh-test-' . bin2hex(random_bytes(3));
@mkdir($td, 0755, true);

$cfgBackup = $root . DIRECTORY_SEPARATOR . 'config.php';
$hadConfig = is_file($cfgBackup);
$origCfg = $hadConfig ? file_get_contents($cfgBackup) : null;

$cfg = <<<'PHP'
<?php
return [
    'data_dir' => '__DATA_DIR__',
    'site_url' => 'https://bsafesoft.com',
    'storage' => null,
    'auth_secret' => '',
    'admin_secret' => null,
];
PHP;
$cfg = str_replace('__DATA_DIR__', str_replace('\\', '/', $td), $cfg);
file_put_contents($cfgBackup, $cfg);

$_SERVER['REQUEST_URI'] = '/login';
$_SERVER['SCRIPT_NAME'] = '/index.php';
$_SERVER['REQUEST_METHOD'] = 'GET';
$_SERVER['REMOTE_ADDR'] = '127.0.0.1';
$_SERVER['HTTP_HOST'] = 'bsafesoft.com';
$_SERVER['HTTPS'] = 'on';

try {
    ob_start();
    require $root . DIRECTORY_SEPARATOR . 'index.php';
    $out = ob_get_clean();
    echo "OK output_len=" . strlen($out) . "\n";
    echo is_file($td . '/initial_admin_credentials.txt') ? "CREDENTIALS=yes\n" : "CREDENTIALS=no\n";
    echo is_file($td . '/_index.json') ? "INDEX=yes\n" : "INDEX=no\n";
} catch (Throwable $e) {
    if (ob_get_level()) ob_end_clean();
    echo "FAIL: " . $e->getMessage() . "\n" . $e->getTraceAsString() . "\n";
    exit(1);
} finally {
    if ($hadConfig && $origCfg !== null) {
        file_put_contents($cfgBackup, $origCfg);
    } elseif (!$hadConfig && is_file($cfgBackup)) {
        @unlink($cfgBackup);
    }
    // leave $td for inspection on failure
}
