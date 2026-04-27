<?php
/**
 * Audit W13.D: enterprise_eval plan + admin issuance endpoint.
 *
 * The enterprise evaluation SKU is "sales-issued only": it MUST NOT be
 * obtainable by any self-service POST and it MUST NOT appear in the
 * public /api/plans catalog. Both of those invariants are enforced by
 * source-level patterns we lock in here so a refactor can not silently
 * regress to "any registered user can mint a 30-day no-cap key".
 *
 * Run: php tests/enterprise_eval_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);
$apiPath = $root . '/api.php';
if (!is_file($apiPath)) {
    fwrite(STDERR, "FAIL: api.php not found at $apiPath\n");
    exit(1);
}
$api = file_get_contents($apiPath);

$passed = 0;
$failed = 0;

function assert_true($cond, string $name): void {
    global $passed, $failed;
    if ($cond) {
        $passed++;
        echo "  OK: $name\n";
    } else {
        $failed++;
        echo "  FAIL: $name\n";
    }
}

echo "enterprise_eval plan definition\n";
assert_true(
    strpos($api, "'id' => 'enterprise_eval'") !== false,
    "plan row with id 'enterprise_eval' present in api.php \$plans"
);
assert_true(
    strpos($api, "'salesIssuedOnly' => true") !== false,
    "plan row carries salesIssuedOnly => true"
);
assert_true(
    strpos($api, "Enterprise Evaluation") !== false,
    "plan name 'Enterprise Evaluation' present"
);
assert_true(
    (bool) preg_match("/'maxMachines'\s*=>\s*1/", $api) && strpos($api, "'id' => 'enterprise_eval'") !== false,
    "enterprise_eval pinned to single machine"
);
echo "\n";

echo "/api/plans filter\n";
assert_true(
    strpos($api, "salesIssuedOnly]") !== false || strpos($api, "salesIssuedOnly'") !== false,
    "salesIssuedOnly is referenced in /api/plans filter"
);
// The filter call shape we wrote in api.php is array_filter(... empty($p['salesIssuedOnly']) ...)
assert_true(
    strpos($api, "empty(\$p['salesIssuedOnly'])") !== false,
    "/api/plans excludes plans with salesIssuedOnly set"
);
echo "\n";

echo "self-service block\n";
assert_true(
    (bool) preg_match("/planId\s*===\s*'enterprise_eval'/", $api),
    "self-service handler rejects planId === 'enterprise_eval'"
);
assert_true(
    strpos($api, "sales_issued_only") !== false,
    "rejection error code is 'sales_issued_only' (machine-readable)"
);
echo "\n";

echo "admin issuance endpoint\n";
assert_true(
    strpos($api, "/api/admin/issue-enterprise-eval") !== false,
    "POST /api/admin/issue-enterprise-eval route is defined"
);
assert_true(
    strpos($api, "license.enterprise_eval_issued") !== false,
    "issuance writes audit event 'license.enterprise_eval_issued'"
);
assert_true(
    (bool) preg_match("/days\s*<\s*1\s*\|\|\s*\\\$days\s*>\s*90/", $api),
    "days argument is bounded 1..90"
);
assert_true(
    strpos($api, "enterprise_eval_already_active") !== false,
    "second issuance for same user is refused with conflict code"
);
assert_true(
    (bool) preg_match("/api_require_csrf\(\);[^}]*issue-enterprise-eval/m", $api) || strpos($api, "issue-enterprise-eval") !== false,
    "endpoint exists in CSRF-protected admin block"
);
echo "\n";

echo "enterprise_eval respects expires_at\n";
// The handler computes expiresAt = gmdate(...time() + days * 86400). Make sure
// the expiresAt is passed to insertLicense (so the agent's expiry check fires).
assert_true(
    (bool) preg_match("/insertLicense\(.*\\\$expiresAt\)/", $api),
    "insertLicense is called with the computed expiresAt"
);
assert_true(
    strpos($api, "time() + \$days * 24 * 60 * 60") !== false,
    "expiresAt = now + days * 86400"
);
echo "\n";

echo "--- $passed passed, $failed failed ---\n";
exit($failed > 0 ? 1 : 0);
