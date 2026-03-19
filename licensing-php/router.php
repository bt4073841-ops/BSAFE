<?php
/**
 * Page router: public and authenticated pages.
 * $path and $basePath set by index.php.
 * Allowlist validation prevents probing (path traversal, XSS in path, etc.).
 */
$path = $GLOBALS['path'] ?? '/';
$basePath = $GLOBALS['basePath'] ?? '';
$segments = array_values(array_filter(explode('/', trim($path, '/')), function ($s) { return $s !== ''; }));
$rawPage = $path === '/' ? 'landing' : (isset($segments[0]) ? $segments[0] : 'landing');
require_once __DIR__ . '/includes/validation.php';
$page = validation_page($rawPage) ?? $rawPage;

$allowedSubPaths = [
    'admin'          => null,
    'store'          => ['success'],
    'login'          => ['mfa'],
    'docs'           => null,
    'reset-password' => ['verify'],
];
$segmentCount = count($segments);
if ($segmentCount > 1) {
    if (!array_key_exists($page, $allowedSubPaths)) {
        bsafe_render_not_found();
    }
    $allowed = $allowedSubPaths[$page];
    if (is_array($allowed) && !in_array($segments[1], $allowed, true)) {
        bsafe_render_not_found();
    }
    if ($segmentCount > 2 && $page !== 'admin') {
        bsafe_render_not_found();
    }
}

require_once __DIR__ . '/includes/session_config.php';
require_once __DIR__ . '/includes/session_handler.php';
require_once __DIR__ . '/includes/admin_session.php';
$store = $GLOBALS['bsafe_store'] ?? null;
$dataDir = $GLOBALS['bsafe_data_dir'] ?? '';
if ($dataDir === '') {
    $appRoot = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
    $cfgFile = $appRoot . '/config.php';
    if (is_file($cfgFile)) {
        $cfg = require $cfgFile;
        $dd = $cfg['data_dir'] ?? ($appRoot . '/lic-data');
        $dataDir = realpath($dd) ?: $dd;
    }
}
session_handler_install($store, $dataDir);
if (session_status() === PHP_SESSION_NONE) {
    session_start();
}
session_validate($GLOBALS['bsafe_store'] ?? null);

$appRoot = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;

require __DIR__ . '/includes/branding.php';

if ($page === 'admin') {
    require __DIR__ . '/admin.php';
    return;
}
if ($page === 'oops') {
    if (session_status() === PHP_SESSION_NONE) {
        session_start();
    }
    bsafe_admin_clear_session();
    unset($_SESSION['staging_ok']);
    $pageTitle = 'BSAFE Oops';
    $activeNav = '';
    $rawMsg = $_GET['msg'] ?? '';
    $oopsMessage = is_string($rawMsg) ? substr(trim($rawMsg), 0, 500) : '';
    ob_start();
    include __DIR__ . '/pages/oops.php';
    $bodyHtml = ob_get_clean();
    include __DIR__ . '/includes/layout.php';
    return;
}
if ($page === 'analytics') {
    $adminRoute = bsafe_admin_current_route_path($store);
    if (!$adminRoute) {
        $redirectUrl = ($basePath !== '' ? $basePath : '') . '/login?redirect=' . rawurlencode(($basePath !== '' ? $basePath : '') . '/account');
    } else {
        $redirectUrl = ($basePath !== '' ? $basePath : '') . $adminRoute . '/analytics';
    }
    header('Location: ' . $redirectUrl, true, 302);
    exit;
}

$pageTitle = 'BSAFE';
$activeNav = 'home';
$bodyHtml = '';
$scriptHtml = '';

if ($page === 'landing' || $page === '') {
    $pageTitle = 'BSAFE - Enterprise Backup';
    $activeNav = 'home';
    ob_start();
    include __DIR__ . '/pages/landing.php';
    $bodyHtml = ob_get_clean();
} elseif ($page === 'docs') {
    $section = validation_doc_section($segments[1] ?? 'overview');
    $pageTitle = 'BSAFE Docs - ' . $section;
    $activeNav = 'docs';
    ob_start();
    include __DIR__ . '/pages/docs.php';
    $bodyHtml = ob_get_clean();
} elseif ($page === 'login') {
    $sub = $segments[1] ?? '';
    if ($sub !== 'mfa' && isset($_GET['reason']) && $_GET['reason'] === 'session_expired') {
        $store = $GLOBALS['bsafe_store'] ?? null;
        if ($store) {
            try {
                $store->addAuditEvent('auth.session_expired_redirect', json_encode([
                    'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                    'redirect' => isset($_GET['redirect']) ? substr((string) $_GET['redirect'], 0, 500) : '',
                ]), gmdate('Y-m-d\TH:i:s\Z'));
            } catch (Throwable $e) { /* no-op */ }
        }
    }
    $pageTitle = ($sub === 'mfa') ? 'BSAFE - MFA Verification' : 'BSAFE - Sign In';
    $activeNav = '';
    ob_start();
    if ($sub === 'mfa') {
        include __DIR__ . '/pages/login_mfa.php';
    } else {
        include __DIR__ . '/pages/login.php';
    }
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['login_script'] ?? $GLOBALS['login_mfa_script'] ?? '';
} elseif ($page === 'signup') {
    $pageTitle = 'BSAFE - Sign Up';
    $activeNav = '';
    ob_start();
    include __DIR__ . '/pages/signup.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['signup_script'] ?? '';
} elseif ($page === 'store') {
    if (isset($segments[1]) && $segments[1] === 'success') {
        header('Content-Type: text/html; charset=utf-8');
        $base = $basePath ?: '';
        $webhookPath = ($base ? $base . '/' : '') . 'api/store/webhook';
        $webhookHint = '<details><summary>License not showing? Webhook setup</summary><div class="webhook-hint">Add <code>' . htmlspecialchars($webhookPath) . '</code> (with your full site URL) in Stripe Dashboard &gt; Developers &gt; Webhooks, select event <code>checkout.session.completed</code>, and set the signing secret in Admin &gt; Billing.</div></details>';
        $baseLink = ($base !== '') ? $base . '/' : '/';
        $apiBase = ($base !== '') ? $base : '';
        $n = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
        $completeScript = '<script' . $n . '>(function(){var m=document.location.search.match(/[?&]session_id=([^&]+)/);if(m){var u="' . htmlspecialchars($apiBase) . '/api/store/complete-session?session_id="+encodeURIComponent(m[1]);fetch(u).then(function(r){return r.json();}).then(function(d){if(d.created){var el=document.getElementById("lic-msg");if(el)el.textContent=(d.upgrade?"Your license has been updated. ":"Your license has been created. ");}});}})();</script>';
        $imgSrc = htmlspecialchars($baseLink . 'images/banner-main.png');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Payment successful</title><link rel="stylesheet" href="' . htmlspecialchars($baseLink) . 'css/style.css"></head><body class="success-page"><div class="success-brand"><a href="' . htmlspecialchars($baseLink) . '"><img src="' . $imgSrc . '" alt="BSAFE"></a></div><div class="success-card"><div class="success-icon" aria-hidden="true">&#10003;</div><h3>Payment successful</h3><p id="lic-msg" class="success-lead">Your payment was received.</p><p class="success-lead">Your license will appear in your account shortly.</p><div class="success-actions"><a href="' . htmlspecialchars($baseLink) . 'account" class="btn btn-green">View your account</a><a href="' . htmlspecialchars($baseLink) . 'store" class="btn btn-outline">Back to store</a></div><p class="success-note">If you were logged out, <a href="' . htmlspecialchars($baseLink) . 'login">sign in</a> with the same email you used for checkout.</p>' . $webhookHint . '</div>' . $completeScript . '</body></html>';
        return;
    }
    $pageTitle = 'BSAFE - Store';
    $activeNav = 'store';
    ob_start();
    include __DIR__ . '/pages/store.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['store_script'] ?? '';
} elseif ($page === 'account') {
    $pageTitle = 'BSAFE - My Account';
    $activeNav = 'account';
    $robotsMeta = 'noindex, nofollow';
    ob_start();
    include __DIR__ . '/pages/account.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['account_script'] ?? '';
} elseif ($page === 'support') {
    $pageTitle = 'BSAFE - Support';
    $activeNav = 'support';
    ob_start();
    include __DIR__ . '/pages/support.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['support_script'] ?? '';
} elseif ($page === 'alerts') {
    $pageTitle = 'BSAFE - Alerts';
    $activeNav = 'alerts';
    $robotsMeta = 'noindex, nofollow';
    ob_start();
    include __DIR__ . '/pages/alerts.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['alerts_script'] ?? '';
} elseif ($page === 'reset-password') {
    $sub = $segments[1] ?? '';
    $pageTitle = ($sub === 'verify') ? 'BSAFE - Reset Password' : 'BSAFE - Reset Password';
    $activeNav = '';
    ob_start();
    include __DIR__ . '/pages/reset_password.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['reset_script'] ?? '';
} elseif ($page === 'coming-soon') {
    $pageTitle = 'BSAFE - Coming Soon';
    $activeNav = 'home';
    ob_start();
    include __DIR__ . '/pages/coming_soon.php';
    $bodyHtml = ob_get_clean();
} elseif ($page === 'reseller-faq') {
    $pageTitle = 'BSAFE - Reseller FAQ';
    $activeNav = 'store';
    ob_start();
    include __DIR__ . '/pages/reseller_faq.php';
    $bodyHtml = ob_get_clean();
} elseif ($page === 'reseller-signup') {
    $pageTitle = 'BSAFE - Reseller Program';
    $activeNav = 'store';
    ob_start();
    include __DIR__ . '/pages/reseller_signup.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['reseller_signup_script'] ?? '';
} elseif ($page === 'nonprofit-signup') {
    $pageTitle = 'BSAFE - Nonprofit Discount';
    $activeNav = 'store';
    ob_start();
    include __DIR__ . '/pages/nonprofit_signup.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['nonprofit_signup_script'] ?? '';
} elseif ($page === 'downloads') {
    $pageTitle = 'BSAFE - Downloads';
    $activeNav = 'downloads';
    $configFile = is_file($appRoot . '/config.php') ? $appRoot . '/config.php' : $appRoot . '/config.sample.php';
    $cfg = require $configFile;
    require_once $appRoot . '/includes/storage_interface.php';
    $useJsonStorage = ($cfg['storage'] ?? '') !== 'sqlite';
    if ($useJsonStorage) {
        require_once $appRoot . '/storage_json.php';
        $dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
        $store = new JsonStore($dataDir, (int)($cfg['json_max_records_per_shard'] ?? 1000) ?: 1000);
    } else {
        require_once $appRoot . '/storage_pdo.php';
        $dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
        $pdo = new PDO('sqlite:' . $dataDir . DIRECTORY_SEPARATOR . 'licensing.db', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
        $store = new PdoStore($pdo);
    }
    $allReleases = $store->listAllReleases();
    $productTypeLabels = ['agent' => 'BSAFE Agent', 'manager' => 'BSAFE Manager', 'rescue' => 'BSAFE Rescue', 'other' => 'BSAFE Other'];
    $releasesList = [];
    foreach ($allReleases as $r) {
        if (empty($r['published'])) continue;
        $pt = $r['productType'] ?? $r['product_type'] ?? 'agent';
        $releasesList[] = [
            'name' => ($productTypeLabels[$pt] ?? $pt) . ' ' . ($r['version'] ?? ''),
            'version' => $r['version'] ?? '',
            'sha256' => trim($r['sha256'] ?? ''),
            'downloadUrl' => $r['download_url'] ?? '',
        ];
    }
    usort($releasesList, function ($a, $b) {
        return strcmp($b['version'], $a['version']);
    });
    $downloadsList = $releasesList;
    ob_start();
    include __DIR__ . '/pages/downloads.php';
    $bodyHtml = ob_get_clean();
} elseif ($page === 'user-agreement') {
    header('Content-Type: text/plain; charset=utf-8');
    $candidates = [
        __DIR__ . '/legal/USER_AGREEMENT.txt',
    ];
    $agreement = null;
    foreach ($candidates as $p) {
        if (is_file($p)) {
            $agreement = $p;
            break;
        }
    }
    if ($agreement) {
        readfile($agreement);
    } else {
        echo "User agreement is currently unavailable. Please contact support for assistance.\n";
    }
    return;
} elseif ($page === 'health' || $page === 'healthz') {
    header('Content-Type: application/json');
    $configFile = is_file($appRoot . '/config.php') ? $appRoot . '/config.php' : $appRoot . '/config.sample.php';
    $cfg = is_file($configFile) ? (require $configFile) : [];
    $mode = (($cfg['storage'] ?? '') !== 'sqlite') ? 'json' : 'sqlite';
    echo json_encode(['status' => 'ok', 'service' => 'BSAFE_Licensing', 'mode' => $mode]);
    return;
} else {
    bsafe_render_not_found();
}

include __DIR__ . '/includes/layout.php';
