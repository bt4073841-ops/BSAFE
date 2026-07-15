<?php
/**
 * Schema and migrations test: apply schema.sql to a fresh SQLite DB and verify tables.
 * Run: php tests/schema_migrations_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

if (!extension_loaded('pdo_sqlite')) {
    echo "SKIP: pdo_sqlite extension not loaded (enable in php.ini for this test)\n";
    exit(0);
}

$root = dirname(__DIR__);
$schemaPath = $root . DIRECTORY_SEPARATOR . 'schema.sql';
$migrationsHelper = $root . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'sqlite_migrations.php';
if (!is_file($schemaPath)) {
    echo "FAIL: schema.sql not found at $schemaPath\n";
    exit(1);
}
if (!is_file($migrationsHelper)) {
    echo "FAIL: sqlite_migrations.php not found\n";
    exit(1);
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

$dbPath = sys_get_temp_dir() . DIRECTORY_SEPARATOR . 'bsafe_schema_test_' . getmypid() . '.sqlite';
$pdo = new PDO('sqlite:' . $dbPath);
$pdo->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);

$sql = file_get_contents($schemaPath);
$pdo->exec($sql);

echo "schema.sql applied\n";
assert_true(true, 'exec schema');

require_once $migrationsHelper;
bsafe_sqlite_apply_pending_migrations($pdo, $root);
echo "pending migrations applied\n";

$stmt = $pdo->query("SELECT name FROM sqlite_master WHERE type='table' AND name='site_settings'");
assert_true($stmt !== false && $stmt->fetch() !== false, 'site_settings table exists');

$stmt = $pdo->query("SELECT name FROM sqlite_master WHERE type='table' AND name='schema_version'");
assert_true($stmt !== false && $stmt->fetch() !== false, 'schema_version table exists');

$stmt = $pdo->query('SELECT key, value FROM site_settings LIMIT 1');
assert_true($stmt !== false, 'site_settings readable');

$cols = $pdo->query('PRAGMA table_info(user_profiles)')->fetchAll(PDO::FETCH_ASSOC);
$colNames = array_column($cols, 'name');
assert_true(in_array('totp_enabled', $colNames, true), 'user_profiles.totp_enabled after migrations');
assert_true(in_array('totp_secret', $colNames, true), 'user_profiles.totp_secret after migrations');
assert_true(in_array('totp_backup_codes', $colNames, true), 'user_profiles.totp_backup_codes after migrations');

require_once $root . DIRECTORY_SEPARATOR . 'storage_pdo.php';
$store = new PdoStore($pdo);
$mfa = $store->getUserMfa('missing-user');
assert_true(is_array($mfa) && array_key_exists('totp_enabled', $mfa), 'PdoStore::getUserMfa returns shape');

@unlink($dbPath);

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
