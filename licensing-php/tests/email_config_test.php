<?php
/**
 * Unit tests for get_email_cfg (store overrides, empty smtp_pass).
 * Run: php tests/email_config_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
require_once $root . '/includes/email_config.php';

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

class MockStore {
    private array $settings = [];
    public function getSiteSetting(string $key): ?string {
        return $this->settings[$key] ?? null;
    }
    public function setSiteSetting(string $key, string $value): void {
        $this->settings[$key] = $value;
    }
}

$cfg = [
    'site_name' => 'DefaultSite',
    'smtp_host' => 'smtp.default.com',
    'smtp_port' => 587,
    'smtp_user' => 'default@example.com',
    'smtp_pass' => 'secret',
    'smtp_from' => 'noreply@default.com',
];

echo "get_email_cfg store overrides config\n";
$store = new MockStore();
$store->setSiteSetting('site_name', 'StoreSite');
$store->setSiteSetting('smtp_host', 'smtp.store.com');
$ec = get_email_cfg($store, $cfg);
assert_eq('StoreSite', $ec['site_name'], 'site_name from store');
assert_eq('smtp.store.com', $ec['smtp_host'], 'smtp_host from store');
assert_eq('secret', $ec['smtp_pass'], 'smtp_pass from config when store has none');

echo "\nget_email_cfg empty smtp_pass\n";
$store2 = new MockStore();
$store2->setSiteSetting('smtp_pass', '');
$ec2 = get_email_cfg($store2, $cfg);
assert_eq('', $ec2['smtp_pass'], 'smtp_pass empty when store has empty');

echo "\n--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
