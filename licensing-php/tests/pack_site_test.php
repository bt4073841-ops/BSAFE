<?php
/**
 * Verify pack-site includes every runtime-required root file.
 * Usage: php tests/pack_site_test.php [path-to-extracted-zip-or-repo-root]
 */
declare(strict_types=1);

$root = isset($argv[1]) ? rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $argv[1]), DIRECTORY_SEPARATOR) : dirname(__DIR__);

$requiredRoot = [
    'index.php',
    'api.php',
    'router.php',
    'admin.php',
    'auth.php',
    'jwt.php',
    'storage_pdo.php',
    'storage_json.php',
    'schema.sql',
    '.htaccess',
];

$requiredDirs = ['includes', 'pages', 'public', 'migrations', 'legal'];

$requiredIncludes = [
    'includes/session_jwt.php',
    'includes/bootstrap_admin.php',
    'includes/startup_helpers.php',
    'includes/storage_mode.php',
    'includes/totp.php',
    'includes/qr.php',
];

$fail = false;
foreach ($requiredRoot as $f) {
    $path = $root . DIRECTORY_SEPARATOR . $f;
    if (!is_file($path)) {
        fwrite(STDERR, "MISSING root file: $f\n");
        $fail = true;
    }
}

foreach ($requiredDirs as $d) {
    $path = $root . DIRECTORY_SEPARATOR . $d;
    if (!is_dir($path)) {
        fwrite(STDERR, "MISSING directory: $d/\n");
        $fail = true;
    }
}

foreach ($requiredIncludes as $f) {
    $path = $root . DIRECTORY_SEPARATOR . str_replace('/', DIRECTORY_SEPARATOR, $f);
    if (!is_file($path)) {
        fwrite(STDERR, "MISSING include: $f\n");
        $fail = true;
    }
}

if ($fail) {
    exit(1);
}

echo "pack_site_test OK ($root)\n";
exit(0);
