<?php
declare(strict_types=1);

require_once __DIR__ . '/../includes/storage_interface.php';
require_once __DIR__ . '/../storage_json.php';

$dataDir = sys_get_temp_dir() . DIRECTORY_SEPARATOR . 'bsafe_acct_test_' . bin2hex(random_bytes(4));
mkdir($dataDir, 0755, true);

$store = new JsonStore($dataDir, 1000);
$now = gmdate('Y-m-d\TH:i:s\Z');
$store->createUser('u1', 'test@example.com', 'hash', $now, 'Test', 'Co');

$data = json_decode((string) file_get_contents($dataDir . '/_index.json'), true);
$data['user_profiles'] = [];
file_put_contents($dataDir . '/_index.json', json_encode($data));

$overview = $store->getAccountOverview('u1');
$ok = is_array($overview)
    && ($overview['profile']['email'] ?? '') === 'test@example.com';

foreach (glob($dataDir . '/*') ?: [] as $f) {
    @unlink($f);
}
@rmdir($dataDir);

if (!$ok) {
    fwrite(STDERR, "account_overview_profile_test: FAIL\n");
    exit(1);
}

echo "account_overview_profile_test: OK\n";
