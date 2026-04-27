<?php
/**
 * Audit W14.A/B/C: public legal pages, DPA request endpoint, admin
 * enterprise_eval UI.
 *
 * These are static checks that lock in:
 *   - /legal/{dpa,sub-processors,security} are routable and rendered.
 *   - /api/legal/request-dpa exists, requires CSRF and a signed-in user,
 *     rate-limits to 1 / 24h per user, and writes a `legal.dpa_requested`
 *     audit event.
 *   - The admin enterprise-eval subtab is wired up.
 *
 * Run: php tests/legal_pages_test.php
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    http_response_code(403);
    exit('Run from CLI only.');
}

$root = dirname(__DIR__);

$passed = 0;
$failed = 0;

function lp_assert($cond, string $name): void {
    global $passed, $failed;
    if ($cond) {
        $passed++;
        echo "  OK: $name\n";
    } else {
        $failed++;
        echo "  FAIL: $name\n";
    }
}

function lp_read(string $path): string {
    if (!is_file($path)) {
        fwrite(STDERR, "FAIL: missing file $path\n");
        return '';
    }
    return (string) file_get_contents($path);
}

$dpaPage = lp_read($root . '/pages/dpa.php');
$subPage = lp_read($root . '/pages/sub_processors.php');
$secPage = lp_read($root . '/pages/security.php');
$router = lp_read($root . '/router.php');
$layout = lp_read($root . '/includes/layout.php');
$validation = lp_read($root . '/includes/validation.php');
$api = lp_read($root . '/api.php');
$adminPhp = lp_read($root . '/admin.php');
$adminViews = lp_read($root . '/includes/admin_views.php');

echo "Legal page files exist and have meaningful content\n";
lp_assert(strlen($dpaPage) > 1500, 'pages/dpa.php is non-trivial');
lp_assert(strlen($subPage) > 800, 'pages/sub_processors.php is non-trivial');
lp_assert(strlen($secPage) > 800, 'pages/security.php is non-trivial');
echo "\n";

echo "DPA page references the GDPR Article 28 + sub-processor + security cross-links\n";
lp_assert(stripos($dpaPage, 'Article 28') !== false, 'DPA page mentions GDPR Article 28');
lp_assert(strpos($dpaPage, '/legal/sub-processors') !== false, 'DPA page links to sub-processors');
lp_assert(strpos($dpaPage, '/legal/security') !== false, 'DPA page links to security');
lp_assert(strpos($dpaPage, 'dpa-request-form') !== false, 'DPA page renders the request form');
lp_assert(strpos($dpaPage, '/api/legal/request-dpa') !== false, 'DPA form posts to /api/legal/request-dpa');
echo "\n";

echo "Router: /legal/* sub-paths are validated and dispatched\n";
lp_assert(
    strpos($router, "'legal'") !== false && strpos($router, "['dpa', 'sub-processors', 'security']") !== false,
    'router declares allowedSubPaths legal => [dpa, sub-processors, security]'
);
lp_assert(strpos($router, "elseif (\$page === 'legal')") !== false, "router has elseif (page === 'legal') branch");
lp_assert(strpos($router, "include __DIR__ . '/pages/dpa.php'") !== false, 'router includes pages/dpa.php');
lp_assert(strpos($router, "include __DIR__ . '/pages/sub_processors.php'") !== false, 'router includes pages/sub_processors.php');
lp_assert(strpos($router, "include __DIR__ . '/pages/security.php'") !== false, 'router includes pages/security.php');
echo "\n";

echo "Validation allowlists 'legal' as a top-level page\n";
lp_assert(
    strpos($validation, "'legal'") !== false && strpos($validation, 'VALID_PAGES') !== false,
    "VALID_PAGES contains 'legal'"
);
lp_assert(
    strpos($validation, 'ALLOWED_REDIRECT_FIRST_SEGMENTS') !== false
        && substr_count($validation, "'legal'") >= 2,
    "ALLOWED_REDIRECT_FIRST_SEGMENTS also contains 'legal'"
);
echo "\n";

echo "Footer links to the new legal pages\n";
lp_assert(strpos($layout, '/legal/dpa') !== false, 'footer links DPA');
lp_assert(strpos($layout, '/legal/sub-processors') !== false, 'footer links sub-processors');
lp_assert(strpos($layout, '/legal/security') !== false, 'footer links security');
echo "\n";

echo "POST /api/legal/request-dpa: existence and shape\n";
lp_assert(
    strpos($api, "'/api/legal/request-dpa'") !== false,
    "api.php contains route literal '/api/legal/request-dpa'"
);
// CSRF + auth + rate limit + audit event are required invariants.
$dpaApiBlock = '';
if (preg_match('/(if \(\$method === \'POST\' && \$path === \'\\/api\\/legal\\/request-dpa\'\)\s*\{[\s\S]+?\n\}\s*\n)/', $api, $m)) {
    $dpaApiBlock = $m[1];
}
lp_assert($dpaApiBlock !== '', 'request-dpa handler is a complete if-block');
lp_assert(strpos($dpaApiBlock, 'api_require_csrf()') !== false, 'request-dpa requires CSRF');
lp_assert(strpos($dpaApiBlock, 'api_get_user_id') !== false, 'request-dpa resolves user via api_get_user_id');
lp_assert(strpos($dpaApiBlock, 'unauthorized') !== false, 'request-dpa returns unauthorized when not signed in');
lp_assert(strpos($dpaApiBlock, "rate_limit_by_id('dpa_request'") !== false, 'request-dpa uses dpa_request rate limit bucket');
lp_assert(strpos($dpaApiBlock, "24 * 3600, 1)") !== false, 'request-dpa rate limit is 1 per 24h');
lp_assert(strpos($dpaApiBlock, "addAuditEvent('legal.dpa_requested'") !== false, "request-dpa writes legal.dpa_requested audit event");
lp_assert(strpos($dpaApiBlock, "'requestId' =>") !== false, 'request-dpa records a stable requestId');
lp_assert(strpos($dpaApiBlock, "'entity'") !== false && strpos($dpaApiBlock, "'contact'") !== false, 'request-dpa requires entity + contact');
lp_assert(strpos($dpaApiBlock, "http_response_code(429)") !== false, 'request-dpa returns 429 when rate-limited');
echo "\n";

echo "Admin enterprise-eval subtab is registered + UI calls the W13.D admin API\n";
lp_assert(
    strpos($adminPhp, "'enterprise-eval' => 'Enterprise eval'") !== false,
    'admin.php registers enterprise-eval subtab under licenses'
);
lp_assert(
    strpos($adminViews, "'enterprise-eval'") !== false,
    'admin_views.php has enterprise-eval branch'
);
lp_assert(
    strpos($adminViews, "/api/admin/issue-enterprise-eval") !== false,
    'admin enterprise-eval form posts to /api/admin/issue-enterprise-eval'
);
lp_assert(
    strpos($adminViews, 'ent-eval-form') !== false,
    'admin enterprise-eval form id is present'
);
echo "\n";

echo "Summary: passed=$passed failed=$failed\n";
exit($failed > 0 ? 1 : 0);
