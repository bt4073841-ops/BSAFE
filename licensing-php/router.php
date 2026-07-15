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
    'downloads'      => ['sha256'],
    'reset-password' => ['verify'],
    'oauth'          => ['google', 'microsoft', 'facebook'],
    // Audit W14.A: /legal/dpa, /legal/sub-processors, /legal/security
    'legal'          => ['dpa', 'sub-processors', 'security'],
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
    if ($page === 'oauth') {
        if ($segmentCount !== 3 || !in_array($segments[2] ?? '', ['start', 'callback'], true)) {
            bsafe_render_not_found();
        }
    } elseif ($segmentCount > 2 && $page !== 'admin') {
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
    $redirectUrl = ($basePath !== '' ? $basePath : '') . '/admin/analytics';
    header('Location: ' . $redirectUrl, true, 302);
    exit;
}
if ($page === 'oauth') {
    $provider = strtolower(trim((string) ($segments[1] ?? '')));
    $oauthAction = strtolower(trim((string) ($segments[2] ?? '')));
    if (!in_array($provider, ['google', 'microsoft', 'facebook'], true) || !in_array($oauthAction, ['start', 'callback'], true)) {
        bsafe_render_not_found();
    }
    $cfgFile = is_file(__DIR__ . '/config.php') ? (__DIR__ . '/config.php') : (__DIR__ . '/config.sample.php');
    $cfg = require $cfgFile;
    $store = $GLOBALS['bsafe_store'] ?? null;
    if (!$store) {
        $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
        bsafe_standalone_page('Configuration required', 'Storage is not available yet. Finish server setup and try again.', $homeUrl, 'Continue', $basePath ?? '', 503);
        return;
    }
    require_once __DIR__ . '/auth.php';
    require_once __DIR__ . '/includes/session_jwt.php';
    require_once __DIR__ . '/includes/oauth_social.php';
    $conf = oauth_social_provider_config($store, $cfg, $provider, $basePath ?? '');
    $loginUrl = ($basePath !== '' ? $basePath : '') . '/login';
    $oauthDataDir = $GLOBALS['bsafe_data_dir'] ?? '';
    $oauthAuthSecret = bsafe_resolve_auth_secret($store);

    $redirectRaw = isset($_GET['redirect']) ? trim((string) $_GET['redirect']) : '';
    if ($redirectRaw !== '' && $basePath !== '' && strpos($redirectRaw, $basePath) === 0) {
        $redirectRaw = substr($redirectRaw, strlen($basePath));
        if ($redirectRaw === '') $redirectRaw = '/';
    }
    $redirectParam = validation_redirect_path($redirectRaw !== '' ? $redirectRaw : null);

    // Helper: redirect to login with error (uses query param, not session, so it survives cross-site hops).
    $oauthFail = static function (string $msg) use ($loginUrl): void {
        $sep = (strpos($loginUrl, '?') !== false) ? '&' : '?';
        header('Location: ' . $loginUrl . $sep . 'oauth_error=' . rawurlencode($msg), true, 302);
        exit;
    };

    if ($oauthAction === 'start') {
        oauth_social_log($oauthDataDir, "START provider=$provider method={$_SERVER['REQUEST_METHOD']}");
        if (!$conf['enabled']) {
            $oauthFail(ucfirst($provider) . ' sign-in is currently disabled.');
        }
        if ($conf['client_id'] === '' || $conf['client_secret'] === '' || $conf['callback_uri'] === '') {
            $oauthFail(ucfirst($provider) . ' sign-in is not configured correctly yet.');
        }
        $verifier = oauth_social_random_hex(48);
        $challenge = oauth_social_pkce_challenge($verifier);

        // Pack the PKCE verifier and metadata into the state parameter itself (HMAC-signed).
        // The IdP returns state verbatim in both GET and POST callbacks, so this approach needs
        // NO session and NO cookie on the callback - zero dependency on SameSite/Secure/IP binding.
        $statePayload = [
            'p' => $provider,
            't' => time(),
            'v' => $verifier,
            'r' => $redirectParam ?? '/account',
            'u' => $conf['callback_uri'],
        ];
        $state = oauth_social_pending_encode($oauthAuthSecret, $statePayload);

        oauth_social_log($oauthDataDir, "START state_len=" . strlen($state) . " callback_uri={$conf['callback_uri']}");

        // Use response_mode=form_post for Google and Microsoft (Facebook does not support it).
        // This sends code+state in a POST body instead of the URL query string,
        // which avoids ModSecurity blocking the long ?code= on GET (406 on many cPanel hosts).
        if ($provider === 'google') {
            $qs = http_build_query([
                'client_id' => $conf['client_id'],
                'redirect_uri' => $conf['callback_uri'],
                'response_type' => 'code',
                'response_mode' => 'form_post',
                'scope' => 'openid email profile',
                'state' => $state,
                'code_challenge' => $challenge,
                'code_challenge_method' => 'S256',
                'prompt' => 'select_account',
            ], '', '&', PHP_QUERY_RFC3986);
            header('Location: https://accounts.google.com/o/oauth2/v2/auth?' . $qs, true, 302);
            exit;
        }
        if ($provider === 'facebook') {
            $nonce = oauth_social_random_hex(16);
            $statePayload['n'] = $nonce;
            $state = oauth_social_pending_encode($oauthAuthSecret, $statePayload);
            $qs = http_build_query([
                'client_id' => $conf['client_id'],
                'redirect_uri' => $conf['callback_uri'],
                'response_type' => 'code',
                'scope' => 'openid email public_profile',
                'state' => $state,
                'code_challenge' => $challenge,
                'code_challenge_method' => 'S256',
                'nonce' => $nonce,
            ], '', '&', PHP_QUERY_RFC3986);
            header('Location: https://www.facebook.com/v21.0/dialog/oauth?' . $qs, true, 302);
            exit;
        }
        $msTenant = $conf['tenant'] ?: 'common';
        $qs = http_build_query([
            'client_id' => $conf['client_id'],
            'redirect_uri' => $conf['callback_uri'],
            'response_type' => 'code',
            'response_mode' => 'form_post',
            'scope' => 'openid email profile',
            'state' => $state,
            'code_challenge' => $challenge,
            'code_challenge_method' => 'S256',
            'prompt' => 'select_account',
        ], '', '&', PHP_QUERY_RFC3986);
        header('Location: https://login.microsoftonline.com/' . rawurlencode($msTenant) . '/oauth2/v2.0/authorize?' . $qs, true, 302);
        exit;
    }

    // ---- CALLBACK ----
    // With response_mode=form_post: IdP POSTs code+state in body (no long query string for ModSecurity to block).
    // If the IdP falls back to GET (e.g. Google ignoring form_post), we handle that too.
    $isPost = strtoupper((string) ($_SERVER['REQUEST_METHOD'] ?? 'GET')) === 'POST';
    $cb = $isPost ? $_POST : $_GET;
    $stateRaw = trim((string) ($cb['state'] ?? ''));
    $code = trim((string) ($cb['code'] ?? ''));
    $oauthErr = trim((string) ($cb['error'] ?? ''));

    oauth_social_log($oauthDataDir, "CALLBACK provider=$provider method=" . ($_SERVER['REQUEST_METHOD'] ?? '?')
        . " state_len=" . strlen($stateRaw) . " code_len=" . strlen($code)
        . " error=" . ($oauthErr ?: 'none'));

    if (!$conf['enabled']) {
        $oauthFail(ucfirst($provider) . ' sign-in is currently disabled.');
    }
    if ($oauthErr !== '') {
        oauth_social_log($oauthDataDir, "CALLBACK FAIL provider_error: $oauthErr");
        $oauthFail(ucfirst($provider) . ' sign-in failed: ' . substr($oauthErr, 0, 120));
    }

    // Decode the state parameter (HMAC-signed payload set during /start). No session or cookie needed.
    $pending = ($stateRaw !== '' && $oauthAuthSecret !== '')
        ? oauth_social_pending_decode($oauthAuthSecret, $stateRaw, 900)
        : null;

    if (!is_array($pending) || ($pending['p'] ?? '') !== $provider) {
        oauth_social_log($oauthDataDir, "CALLBACK FAIL state_invalid: decoded=" . ($pending !== null ? 'yes' : 'no')
            . " provider_match=" . (($pending['p'] ?? '') === $provider ? 'yes' : 'no')
            . " state_raw_len=" . strlen($stateRaw));
        $oauthFail('This sign-in request has expired or was tampered with. Please try again.');
    }

    if ($code === '' || $conf['client_id'] === '' || $conf['client_secret'] === '') {
        oauth_social_log($oauthDataDir, "CALLBACK FAIL incomplete: code_empty=" . ($code === '' ? 'yes' : 'no'));
        $oauthFail('OAuth callback is incomplete. Please try again.');
    }

    try {
        if ($provider === 'google') {
            $tokenUrl = 'https://oauth2.googleapis.com/token';
        } elseif ($provider === 'facebook') {
            $tokenUrl = 'https://graph.facebook.com/v21.0/oauth/access_token';
        } else {
            $tokenUrl = 'https://login.microsoftonline.com/' . rawurlencode((string) ($conf['tenant'] ?: 'common')) . '/oauth2/v2.0/token';
        }
        $tokenRedirectUri = trim((string) ($pending['u'] ?? ''));
        if ($tokenRedirectUri === '') {
            $tokenRedirectUri = $conf['callback_uri'];
        }
        oauth_social_log($oauthDataDir, "TOKEN_EXCHANGE url=$tokenUrl redirect_uri=$tokenRedirectUri");
        if ($provider === 'facebook') {
            $fbQuery = [
                'client_id' => $conf['client_id'],
                'redirect_uri' => $tokenRedirectUri,
                'client_secret' => $conf['client_secret'],
                'code' => $code,
            ];
            $cv = (string) ($pending['v'] ?? '');
            if ($cv !== '') {
                $fbQuery['code_verifier'] = $cv;
            }
            $tokenResp = oauth_social_facebook_token_exchange($tokenUrl, $fbQuery);
        } else {
            $tokenResp = oauth_social_http_post_form($tokenUrl, [
                'grant_type' => 'authorization_code',
                'code' => $code,
                'redirect_uri' => $tokenRedirectUri,
                'client_id' => $conf['client_id'],
                'client_secret' => $conf['client_secret'],
                'code_verifier' => (string) ($pending['v'] ?? ''),
            ]);
        }
        $tokenJson = json_decode((string) ($tokenResp['body'] ?? ''), true);
        $tokenHttpCode = (int) ($tokenResp['code'] ?? 0);
        oauth_social_log($oauthDataDir, "TOKEN_RESPONSE http=$tokenHttpCode has_access_token="
            . (isset($tokenJson['access_token']) ? 'yes' : 'no')
            . " error=" . (string) ($tokenJson['error'] ?? 'none'));
        if (!is_array($tokenJson) || $tokenHttpCode < 200 || $tokenHttpCode >= 300) {
            $hint = '';
            if (is_array($tokenJson) && isset($tokenJson['error'])) {
                if (is_string($tokenJson['error'])) {
                    $hint = ': ' . substr(trim($tokenJson['error']), 0, 100);
                    if (isset($tokenJson['error_description'])) {
                        $hint .= ' - ' . substr(trim((string) $tokenJson['error_description']), 0, 200);
                    }
                } elseif (is_array($tokenJson['error']) && isset($tokenJson['error']['message'])) {
                    $hint = ': ' . substr(trim((string) $tokenJson['error']['message']), 0, 200);
                }
            }
            oauth_social_log($oauthDataDir, "TOKEN_EXCHANGE FAIL$hint");
            $oauthFail(ucfirst($provider) . ' token exchange failed' . $hint);
        }
        $profile = oauth_social_extract_profile($provider, $tokenJson);
        $providerSub = trim((string) ($profile['sub'] ?? ''));
        $email = $profile['email'] ?? null;
        oauth_social_log($oauthDataDir, "PROFILE sub=$providerSub email=" . ($email ?? 'null')
            . " verified=" . ($profile['email_verified'] ? 'yes' : 'no'));
        if ($providerSub === '' || $email === null || $email === '') {
            $oauthFail('Could not read account identity from ' . ucfirst($provider) . '.');
        }
        $emailNorm = strtolower(trim((string) $email));
        $emailVerified = !empty($profile['email_verified']);
        $now = gmdate('Y-m-d\TH:i:s\Z');

        $identity = $store->findExternalIdentity($provider, $providerSub);
        $userId = is_array($identity) ? trim((string) ($identity['user_id'] ?? '')) : '';
        if ($userId === '') {
            $existing = $store->findUserByEmail($emailNorm);
            if ($existing && !empty($existing['id'])) {
                if ($emailVerified) {
                    // Auto-link is gated on the IdP having published a verified
                    // email. Microsoft consumer accounts and Azure tenants where
                    // email_verified is absent fall through to the manual-link
                    // path below. Audit the auto-link so we can review later.
                    $userId = (string) $existing['id'];
                    oauth_social_log($oauthDataDir, "LINKED existing user=$userId");
                    try {
                        $store->addAuditEvent('auth.oauth.auto_link', json_encode([
                            'userId' => $userId,
                            'email' => $emailNorm,
                            'provider' => $provider,
                            'providerSub' => substr($providerSub, 0, 64),
                            'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                        ]), $now);
                    } catch (Throwable $e) { /* no-op */ }
                } else {
                    try {
                        $store->addAuditEvent('auth.oauth.auto_link.refused', json_encode([
                            'email' => $emailNorm,
                            'provider' => $provider,
                            'providerSub' => substr($providerSub, 0, 64),
                            'reason' => 'email_not_verified_by_idp',
                            'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                        ]), $now);
                    } catch (Throwable $e) { /* no-op */ }
                    $oauthFail('An account with this email already exists. Sign in with your password first, then link ' . ucfirst($provider) . ' from your account page.');
                }
            } else {
                // Private-beta lockdown: refuse to mint a brand-new account
                // from an OAuth login while the staging gate is on. Existing
                // users with this email or with a previously-linked identity
                // are handled in the branches above and can still sign in.
                require_once __DIR__ . '/includes/site_lockdown.php';
                if (bsafe_lockdown_enabled($store)) {
                    try {
                        $store->addAuditEvent('auth.oauth.refused_lockdown', json_encode([
                            'email' => $emailNorm,
                            'provider' => $provider,
                            'providerSub' => substr($providerSub, 0, 64),
                            'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                        ]), $now);
                    } catch (Throwable $e) { /* ignore */ }
                    oauth_social_log($oauthDataDir, "REFUSED new user creation under lockdown email=$emailNorm provider=$provider");
                    $oauthFail('This site is not open to public signups. Contact the administrator for an invitation.');
                }
                $userId = 'usr-' . auth_generate_license_key();
                $oauthPw = auth_hash_password('oauth$' . oauth_social_random_hex(24));
                try {
                    $store->createUser($userId, $emailNorm, $oauthPw, $now, '', '', false);
                    oauth_social_log($oauthDataDir, "CREATED new user=$userId email=$emailNorm");
                } catch (Throwable $createEx) {
                    oauth_social_log($oauthDataDir, 'CREATE_USER_FAIL ' . $createEx->getMessage());
                    $oauthFail('Could not create your account. If you already have an account, sign in with email first.');
                }
            }
        }
        $user = $store->findUserById($userId);
        // Orphaned OAuth row: external_identities.user_id points at a missing users row (e.g. user deleted in admin).
        if (!$user && $userId !== '') {
            $byEmail = $store->findUserByEmail($emailNorm);
            if ($byEmail && !empty($byEmail['id'])) {
                $userId = (string) $byEmail['id'];
                $user = $store->findUserById($userId);
                oauth_social_log($oauthDataDir, "HEAL oauth identity had stale user_id; relinked $provider sub=" . substr($providerSub, 0, 24) . "... to user=$userId");
            } elseif (in_array($provider, ['microsoft', 'google', 'facebook'], true)) {
                // Same lockdown rule as the regular new-user path. Healing an
                // orphaned identity row by silently creating a fresh account
                // would otherwise be a back-door around the gate.
                require_once __DIR__ . '/includes/site_lockdown.php';
                if (bsafe_lockdown_enabled($store)) {
                    try {
                        $store->addAuditEvent('auth.oauth.refused_lockdown', json_encode([
                            'email' => $emailNorm,
                            'provider' => $provider,
                            'providerSub' => substr($providerSub, 0, 64),
                            'reason' => 'heal_orphan_blocked',
                            'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                        ]), $now);
                    } catch (Throwable $e) { /* ignore */ }
                    oauth_social_log($oauthDataDir, "REFUSED orphan heal under lockdown email=$emailNorm provider=$provider");
                    $oauthFail('This site is not open to public signups. Contact the administrator for an invitation.');
                }
                $userId = 'usr-' . auth_generate_license_key();
                $oauthPw = auth_hash_password('oauth$' . oauth_social_random_hex(24));
                try {
                    $store->createUser($userId, $emailNorm, $oauthPw, $now, '', '', false);
                    $user = $store->findUserById($userId);
                    oauth_social_log($oauthDataDir, "HEAL orphaned OAuth row: created user=$userId email=$emailNorm provider=$provider");
                } catch (Throwable $healEx) {
                    oauth_social_log($oauthDataDir, 'HEAL createUser failed: ' . $healEx->getMessage());
                }
            }
        }
        if (!$user) {
            oauth_social_log($oauthDataDir, 'FAIL findUserById after oauth userId=' . $userId . ' email=' . $emailNorm
                . ' has_identity=' . (is_array($identity) ? 'yes' : 'no'));
            $oauthFail('Could not load user account. Please try again. If this continues, ask support to check the server OAuth log.');
        }
        if (strtolower((string) ($user['account_status'] ?? 'active')) === 'hold') {
            // If the user has local_password_auth disabled, it was created by OAuth (not manually).
            // Reactivate it -- the hold was likely from a stale/orphaned OAuth-created record.
            if (empty($user['local_password_auth']) || (string) $user['local_password_auth'] === '0') {
                $store->setUserAccountStatus($userId, 'active');
                oauth_social_log($oauthDataDir, "REACTIVATED oauth-created user=$userId (was hold)");
                $user = $store->findUserById($userId);
                if (!$user) {
                    oauth_social_log($oauthDataDir, 'FAIL findUserById after reactivate userId=' . $userId);
                    $oauthFail('Could not load user account. Please try again.');
                }
            } else {
                $oauthFail('Account is on hold. Contact support.');
            }
        }
        $eid = 'ext-' . auth_generate_license_key();
        $store->upsertExternalIdentity($eid, $userId, $provider, $providerSub, $emailNorm, $now);
        try {
            $store->addAuditEvent('auth.login.success', json_encode([
                'email' => $emailNorm,
                'userId' => $userId,
                'method' => 'oauth_' . $provider,
                'email_verified' => $emailVerified,
                'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                'ua' => substr((string) ($_SERVER['HTTP_USER_AGENT'] ?? ''), 0, 300),
            ]), $now);
        } catch (Throwable $e) { /* no-op */ }
        $finalRedirect = validation_redirect_path((string) ($pending['r'] ?? '/account')) ?: '/account';
        // OAuth must not bypass the account's MFA: route through the same
        // session-bound /login/mfa verification as password login. An
        // authenticator (TOTP) sends no email; email MFA sends a code. The
        // ticket is bound to the session and never appears in the URL.
        require_once __DIR__ . '/includes/mfa_login.php';
        $oauthMfaMethod = bsafe_mfa_method_for_user($store, $userId);
        if ($oauthMfaMethod !== 'none') {
            $begin = bsafe_mfa_begin_challenge($store, $cfg, $userId, $emailNorm, $finalRedirect);
            if ($begin['ok']) {
                oauth_social_log($oauthDataDir, "MFA_REQUIRED user=$userId provider=$provider method={$begin['method']}");
                header('Location: ' . ($basePath !== '' ? $basePath : '') . '/login/mfa', true, 302);
                exit;
            }
            oauth_social_log($oauthDataDir, 'MFA challenge failed: ' . (string) ($begin['error'] ?? ''));
            $oauthFail('Could not send your verification code. Please try signing in again.');
        }
        if (session_status() === PHP_SESSION_ACTIVE) {
            @session_regenerate_id(true);
        }
        $token = bsafe_session_jwt_sign($oauthAuthSecret, $userId, $emailNorm);
        bsafe_auth_set_cookie($token, true);
        oauth_social_log($oauthDataDir, "SUCCESS user=$userId redirect=$finalRedirect");
        header('Location: ' . ($basePath !== '' ? $basePath : '') . $finalRedirect, true, 302);
        exit;
    } catch (Throwable $e) {
        oauth_social_log($oauthDataDir, "EXCEPTION " . $e->getMessage());
        $oauthFail(ucfirst($provider) . ' sign-in failed. Please try again.');
    }
}

$pageTitle = 'BSAFE';
$activeNav = 'home';
$bodyHtml = '';
$scriptHtml = '';

if ($page === 'landing' || $page === '') {
    $pageTitle = 'BSAFE - Affordable enterprise backup';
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
    // Must load before pages/login.php so the form includes _csrf on first GET (otherwise first POST always fails CSRF).
    require_once __DIR__ . '/includes/csrf.php';
    $dataDirLogin = $GLOBALS['bsafe_data_dir'] ?? '';
    if ($dataDirLogin !== '') {
        require_once __DIR__ . '/includes/admin_password_reset_file.php';
        $resetNotice = bsafe_admin_password_reset_consume_notice($dataDirLogin);
        if ($resetNotice !== null && ($GLOBALS['login_form_message'] ?? '') === '') {
            $GLOBALS['login_form_message'] = $resetNotice['message'];
            $GLOBALS['login_form_message_type'] = $resetNotice['type'] ?? (($resetNotice['email'] ?? '') !== '' ? 'success' : 'error');
            if (($resetNotice['email'] ?? '') !== '') {
                $GLOBALS['login_prefill_email'] = $resetNotice['email'];
            }
        }
    }
    $sub = $segments[1] ?? '';
    $oauthGoogleHref = '';
    $oauthMicrosoftHref = '';
    $oauthFacebookHref = '';
    if ($sub !== 'mfa') {
        $reqRedirectRaw = isset($_GET['redirect']) ? trim((string) $_GET['redirect']) : '';
        if ($reqRedirectRaw !== '' && $basePath !== '' && strpos($reqRedirectRaw, $basePath) === 0) {
            $reqRedirectRaw = substr($reqRedirectRaw, strlen($basePath));
            if ($reqRedirectRaw === '') $reqRedirectRaw = '/';
        }
        $reqRedirect = validation_redirect_path($reqRedirectRaw !== '' ? $reqRedirectRaw : null);
        $reqSuffix = $reqRedirect !== null ? ('?redirect=' . rawurlencode($reqRedirect)) : '';
        $store = $GLOBALS['bsafe_store'] ?? null;
        if ($store) {
            $cfgFile = is_file(__DIR__ . '/config.php') ? (__DIR__ . '/config.php') : (__DIR__ . '/config.sample.php');
            $cfg = require $cfgFile;
            require_once __DIR__ . '/includes/oauth_social.php';
            $g = oauth_social_provider_config($store, $cfg, 'google', $basePath ?? '');
            $m = oauth_social_provider_config($store, $cfg, 'microsoft', $basePath ?? '');
            $f = oauth_social_provider_config($store, $cfg, 'facebook', $basePath ?? '');
            if ($g['enabled'] && $g['client_id'] !== '' && $g['client_secret'] !== '' && $g['callback_uri'] !== '') {
                $oauthGoogleHref = ($basePath !== '' ? $basePath : '') . '/oauth/google/start' . $reqSuffix;
            }
            if ($m['enabled'] && $m['client_id'] !== '' && $m['client_secret'] !== '' && $m['callback_uri'] !== '') {
                $oauthMicrosoftHref = ($basePath !== '' ? $basePath : '') . '/oauth/microsoft/start' . $reqSuffix;
            }
            if ($f['enabled'] && $f['client_id'] !== '' && $f['client_secret'] !== '' && $f['callback_uri'] !== '') {
                $oauthFacebookHref = ($basePath !== '' ? $basePath : '') . '/oauth/facebook/start' . $reqSuffix;
            }
        }
        if (($_SERVER['REQUEST_METHOD'] ?? 'GET') === 'GET') {
            $storePortal = $GLOBALS['bsafe_store'] ?? null;
            if ($storePortal) {
                require_once __DIR__ . '/includes/session_jwt.php';
                $portalSecret = bsafe_resolve_auth_secret($storePortal);
                $portalUid = bsafe_portal_user_id_from_request($storePortal, $portalSecret);
                if ($portalUid !== null && $portalUid !== '') {
                    $targetPath = $reqRedirect ?? '/account';
                    header('Location: ' . ($basePath !== '' ? $basePath : '') . $targetPath, true, 302);
                    exit;
                }
            }
        }
    }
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
        if (($GLOBALS['login_form_message'] ?? '') === '') {
            $GLOBALS['login_form_message'] = 'Your sign-in did not stick (session cookie missing or expired). Try again. If this repeats, use /recovery/admin-password and ensure you use the same host name every time (e.g. always www or always non-www).';
            $GLOBALS['login_form_message_type'] = 'warning';
        }
    }
    if ($sub !== 'mfa' && ($_SERVER['REQUEST_METHOD'] ?? 'GET') === 'POST') {
        $GLOBALS['login_prefill_email'] = trim((string) ($_POST['email'] ?? ''));
        $GLOBALS['login_form_message'] = '';
        $GLOBALS['login_form_message_type'] = 'error';
        $store = $GLOBALS['bsafe_store'] ?? null;
        if (!$store) {
            $GLOBALS['login_form_message'] = 'Storage is not available yet. Please try again shortly.';
        } else {
            require_once __DIR__ . '/includes/csrf.php';
            if (!csrf_validate()) {
                $GLOBALS['login_form_message'] = 'Invalid request. Refresh the page and try again.';
            } else {
                require_once __DIR__ . '/auth.php';
                require_once __DIR__ . '/includes/session_jwt.php';
                require_once __DIR__ . '/includes/blocklist.php';
                require_once __DIR__ . '/includes/rate_limit.php';
                $cfgFile = is_file(__DIR__ . '/config.php') ? (__DIR__ . '/config.php') : (__DIR__ . '/config.sample.php');
                $cfg = require $cfgFile;
                $authSecret = bsafe_resolve_auth_secret($store);
                $email = validation_email($_POST['email'] ?? null);
                $password = (string) ($_POST['password'] ?? '');
                $postedRedirectRaw = isset($_POST['redirect']) ? trim((string) $_POST['redirect']) : '';
                if ($postedRedirectRaw !== '' && $basePath !== '' && strpos($postedRedirectRaw, $basePath) === 0) {
                    $postedRedirectRaw = substr($postedRedirectRaw, strlen($basePath));
                    if ($postedRedirectRaw === '') $postedRedirectRaw = '/';
                }
                $requestedRedirect = validation_redirect_path($postedRedirectRaw !== '' ? $postedRedirectRaw : null);
                if ($email === null || $password === '' || strlen($password) > 256) {
                    $GLOBALS['login_form_message'] = 'Invalid credentials.';
                } elseif (blocklist_is_email_blocked($dataDir, $email) !== null) {
                    $GLOBALS['login_form_message'] = 'Access denied.';
                } else {
                    $user = $store->findUserByEmail($email);
                    $pwHash = $user['password_hash'] ?? $user['passwordHash'] ?? '';
                    if (!$user || !is_string($pwHash) || $pwHash === '' || !auth_verify_password($password, $pwHash)) {
                        [$loginIpWindow, $loginIpMax] = rate_limit_config($store, 'login_ip');
                        if (!rate_limit('login_ip', $dataDir, $loginIpWindow, $loginIpMax)) {
                            $GLOBALS['login_form_message'] = 'Too many failed attempts from your IP. Try again later.';
                        } else {
                            if (!function_exists('rate_limit_by_id')) {
                                function rate_limit_by_id(string $baseKey, string $identifier, string $dataDir, int $window, int $max): bool {
                                    $id = hash('sha256', $identifier, true);
                                    $idHex = bin2hex($id);
                                    $file = $dataDir . DIRECTORY_SEPARATOR . 'rate_' . preg_replace('/[^a-z0-9_]/', '', $baseKey) . '.json';
                                    $now = time();
                                    $fp = @fopen($file, 'c+');
                                    if (!$fp) return false;
                                    if (!flock($fp, LOCK_EX)) { fclose($fp); return false; }
                                    $raw = stream_get_contents($fp);
                                    $data = $raw ? json_decode($raw, true) : [];
                                    if (!is_array($data)) $data = [];
                                    foreach ($data as $k => $v) {
                                        if (is_array($v) && isset($v['t']) && $now - (int) $v['t'] > $window) unset($data[$k]);
                                    }
                                    $data[$idHex] = $data[$idHex] ?? ['c' => 0, 't' => $now];
                                    if ($now - (int) $data[$idHex]['t'] > $window) $data[$idHex] = ['c' => 0, 't' => $now];
                                    $data[$idHex]['c'] = ((int) ($data[$idHex]['c'] ?? 0)) + 1;
                                    if ($data[$idHex]['c'] > $max) { flock($fp, LOCK_UN); fclose($fp); return false; }
                                    ftruncate($fp, 0);
                                    rewind($fp);
                                    fwrite($fp, json_encode($data));
                                    flock($fp, LOCK_UN);
                                    fclose($fp);
                                    return true;
                                }
                            }
                            [$loginEmailWindow, $loginEmailMax] = rate_limit_config($store, 'login_email');
                            if (!rate_limit_by_id('login_email', $email, $dataDir, $loginEmailWindow, $loginEmailMax)) {
                                $GLOBALS['login_form_message'] = 'Too many login attempts for this account. Try again tomorrow.';
                            } else {
                                $GLOBALS['login_form_message'] = 'Invalid credentials.';
                            }
                        }
                    } elseif (($user['account_status'] ?? 'active') !== 'active') {
                        $GLOBALS['login_form_message'] = 'Account is on hold. Contact support.';
                    } else {
                        $userId = (string) ($user['id'] ?? '');
                        $userEmail = (string) ($user['email'] ?? $email);
                        if (method_exists($store, 'getUserMustChangePassword') && $store->getUserMustChangePassword($userId)) {
                            $GLOBALS['login_form_message'] = bsafe_login_must_change_password_message();
                        } else {
                            require_once __DIR__ . '/includes/mfa_login.php';
                            try {
                                $mfaMethod = bsafe_mfa_method_for_user($store, $userId);
                                if ($mfaMethod !== 'none') {
                                    // Begin the challenge (authenticator = no email) and route through
                                    // the same session-bound /login/mfa page; the ticket never enters the URL.
                                    $begin = bsafe_mfa_begin_challenge($store, $cfg, $userId, $userEmail, $requestedRedirect);
                                    if ($begin['ok']) {
                                        header('Location: ' . ($basePath !== '' ? $basePath : '') . '/login/mfa', true, 302);
                                        exit;
                                    }
                                    if (function_exists('app_log_error')) {
                                        app_log_error('login_mfa_begin', (string) ($begin['error'] ?? 'unknown'), ['userId' => $userId, 'method' => $begin['method'] ?? '']);
                                    }
                                    $GLOBALS['login_form_message'] = ($begin['method'] ?? '') === 'totp'
                                        ? 'Could not start authenticator verification. Please try again or contact support.'
                                        : 'Could not send verification code. Please try again or contact support.';
                                } else {
                                    // Defense against session fixation: rotate the pre-auth
                                    // session id (created by the CSRF check) before issuing the
                                    // authenticated token, mirroring the JSON login path.
                                    if (session_status() === PHP_SESSION_ACTIVE) {
                                        @session_regenerate_id(true);
                                    }
                                    $token = bsafe_session_jwt_sign($authSecret, $userId, $userEmail);
                                    bsafe_auth_set_cookie($token, false);
                                    if (headers_sent($hsFile, $hsLine)) {
                                        error_log("[BSAFE] login: auth cookie may not have been set (headers already sent at {$hsFile}:{$hsLine})");
                                    }
                                    $finalRedirect = ($basePath !== '' ? $basePath : '') . ($requestedRedirect ?? '/account');
                                    header('Location: ' . $finalRedirect, true, 302);
                                    exit;
                                }
                            } catch (Throwable $e) {
                                if (function_exists('app_log_error')) {
                                    app_log_error('login_mfa_exception', $e->getMessage(), ['userId' => $userId]);
                                } else {
                                    error_log('[BSAFE] login MFA exception: ' . $e->getMessage());
                                }
                                $GLOBALS['login_form_message'] = 'Could not complete sign-in. Please try again or contact support.';
                            }
                        }
                    }
                }
            }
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
    $reqRedirectRaw = isset($_GET['redirect']) ? trim((string) $_GET['redirect']) : '';
    if ($reqRedirectRaw !== '' && $basePath !== '' && strpos($reqRedirectRaw, $basePath) === 0) {
        $reqRedirectRaw = substr($reqRedirectRaw, strlen($basePath));
        if ($reqRedirectRaw === '') {
            $reqRedirectRaw = '/';
        }
    }
    $GLOBALS['signup_redirect_after'] = validation_redirect_path($reqRedirectRaw !== '' ? $reqRedirectRaw : null);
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
        $successCssVer = (string) (@filemtime(__DIR__ . DIRECTORY_SEPARATOR . 'public' . DIRECTORY_SEPARATOR . 'css' . DIRECTORY_SEPARATOR . 'style.css') ?: time());
        $n = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
        $completeScript = '<script' . $n . '>(function(){var m=document.location.search.match(/[?&]session_id=([^&]+)/);if(!m)return;var u="' . htmlspecialchars($apiBase, ENT_QUOTES, 'UTF-8') . '/api/store/complete-session?session_id="+encodeURIComponent(m[1]);fetch(u,{credentials:"same-origin"}).then(function(r){return r.json().then(function(d){return{r:r,d:d};}).catch(function(){return{r:r,d:{}};});}).then(function(x){var el=document.getElementById("lic-msg");if(!el)return;if(x.r.status===401||x.r.status===403){el.textContent="Sign in with the same account you used for checkout, then refresh this page. Your license appears in Account when ready.";return;}if(x.d&&x.d.created){el.textContent=x.d.upgrade?"Your license has been updated. ":"Your license has been created. ";}}).catch(function(){});})();</script>';
        $imgSrc = htmlspecialchars($baseLink . 'images/banner-main.png');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Payment successful</title><link rel="stylesheet" href="' . htmlspecialchars($baseLink) . 'css/style.css?v=' . htmlspecialchars($successCssVer, ENT_QUOTES, 'UTF-8') . '"></head><body class="success-page"><div class="success-brand"><a href="' . htmlspecialchars($baseLink) . '"><img src="' . $imgSrc . '" alt="BSAFE"></a></div><div class="success-card"><div class="success-icon" aria-hidden="true">&#10003;</div><h3>Payment successful</h3><p id="lic-msg" class="success-lead">Your payment was received.</p><p class="success-lead">Your license will appear in your account shortly.</p><div class="success-actions"><a href="' . htmlspecialchars($baseLink) . 'account" class="btn btn-green">View your account</a><a href="' . htmlspecialchars($baseLink) . 'store" class="btn btn-outline">Back to store</a></div><p class="success-note">If you were logged out, <a href="' . htmlspecialchars($baseLink) . 'login">sign in</a> with the same email you used for checkout.</p>' . $webhookHint . '</div>' . $completeScript . '</body></html>';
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
    $acctVer = (string) (@filemtime(__DIR__ . '/public/js/account.js') ?: time());
    $scriptHtml = '<script src="' . htmlspecialchars(($basePath ?? '') . '/js/account.js?v=' . rawurlencode($acctVer), ENT_QUOTES, 'UTF-8') . '"></script>';
} elseif ($page === 'support') {
    $pageTitle = 'BSAFE - Support';
    $activeNav = 'support';
    ob_start();
    include __DIR__ . '/pages/support.php';
    $bodyHtml = ob_get_clean();
    $scriptHtml = $GLOBALS['support_script'] ?? '';
} elseif ($page === 'privacy') {
    $pageTitle = 'Privacy Policy - ' . ($BRANDING['companyName'] ?? 'BSAFE');
    $activeNav = '';
    $robotsMeta = 'index, follow';
    ob_start();
    include __DIR__ . '/pages/privacy.php';
    $bodyHtml = ob_get_clean();
} elseif ($page === 'terms') {
    $pageTitle = 'Terms of Service - ' . ($BRANDING['companyName'] ?? 'BSAFE');
    $activeNav = '';
    $robotsMeta = 'index, follow';
    ob_start();
    include __DIR__ . '/pages/terms.php';
    $bodyHtml = ob_get_clean();
} elseif ($page === 'legal') {
    // Audit W14.A: public legal pages mirroring /SECURITY.md, /DPA_TEMPLATE.md
    // and the sub-processor list. The first sub-segment was already validated
    // against ['dpa','sub-processors','security'] above.
    $sub = $segments[1] ?? '';
    $robotsMeta = 'index, follow';
    $activeNav = '';
    if ($sub === 'dpa') {
        $pageTitle = 'Data Processing Agreement - ' . ($BRANDING['companyName'] ?? 'BSAFE');
        ob_start();
        include __DIR__ . '/pages/dpa.php';
        $bodyHtml = ob_get_clean();
        $scriptHtml = $GLOBALS['dpa_script'] ?? '';
    } elseif ($sub === 'sub-processors') {
        $pageTitle = 'Sub-processors - ' . ($BRANDING['companyName'] ?? 'BSAFE');
        ob_start();
        include __DIR__ . '/pages/sub_processors.php';
        $bodyHtml = ob_get_clean();
    } elseif ($sub === 'security') {
        $pageTitle = 'Security & Disclosure Policy - ' . ($BRANDING['companyName'] ?? 'BSAFE');
        ob_start();
        include __DIR__ . '/pages/security.php';
        $bodyHtml = ob_get_clean();
    } else {
        bsafe_render_not_found();
    }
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
    require_once $appRoot . '/includes/downloads_helper.php';
    $dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
    require_once $appRoot . '/includes/storage_mode.php';
    $useJsonStorage = !bsafe_storage_use_sqlite($cfg, $dataDir);
    if ($useJsonStorage) {
        require_once $appRoot . '/storage_json.php';
        $store = new JsonStore($dataDir, (int)($cfg['json_max_records_per_shard'] ?? 1000) ?: 1000);
    } else {
        require_once $appRoot . '/storage_pdo.php';
        $pdo = new PDO('sqlite:' . $dataDir . DIRECTORY_SEPARATOR . 'licensing.db', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
        $store = new PdoStore($pdo);
    }

    if (($segments[1] ?? '') === 'sha256') {
        $releaseId = trim((string) ($_GET['id'] ?? ''));
        if (!preg_match('/^rel-[a-zA-Z0-9._-]{4,200}$/', $releaseId)) {
            bsafe_render_not_found();
            return;
        }
        $match = null;
        foreach ($store->listAllReleases() as $r) {
            if (empty($r['published'])) {
                continue;
            }
            if (downloads_release_row_id($r) === $releaseId) {
                $match = $r;
                break;
            }
        }
        if ($match === null) {
            bsafe_render_not_found();
            return;
        }
        $sha256 = downloads_normalize_sha256((string) ($match['sha256'] ?? ''));
        if ($sha256 === '') {
            bsafe_render_not_found();
            return;
        }
        $pt = strtolower((string) ($match['productType'] ?? $match['product_type'] ?? 'agent'));
        $ver = preg_replace('/[^a-zA-Z0-9._-]+/', '-', (string) ($match['version'] ?? 'release'));
        $fname = 'BSAFE-' . $pt . '-' . $ver . '-SHA256.txt';
        header('Content-Type: text/plain; charset=utf-8');
        header('X-Content-Type-Options: nosniff');
        header('Content-Disposition: inline; filename="' . $fname . '"');
        echo $sha256 . "\n";
        return;
    }

    $allReleases = $store->listAllReleases();
    $productTypeLabels = ['agent' => 'BSAFE Agent', 'manager' => 'BSAFE Manager', 'rescue' => 'BSAFE Rescue', 'other' => 'BSAFE Other'];
    $releasesList = [];
    foreach ($allReleases as $r) {
        if (empty($r['published'])) continue;
        $pt = $r['productType'] ?? $r['product_type'] ?? 'agent';
        $releasesList[] = [
            'name' => ($productTypeLabels[$pt] ?? $pt),
            'version' => $r['version'] ?? '',
            'releaseId' => downloads_release_row_id($r),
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
} elseif ($page === 'refund-policy-text') {
    header('Content-Type: text/plain; charset=utf-8');
    $candidates = [
        __DIR__ . '/legal/REFUND_POLICY.txt',
    ];
    $policy = null;
    foreach ($candidates as $p) {
        if (is_file($p)) {
            $policy = $p;
            break;
        }
    }
    if ($policy) {
        readfile($policy);
    } else {
        echo "Refund policy is currently unavailable. Please contact licensing@bsafesoft.com for assistance.\n";
    }
    return;
} elseif ($page === 'refund-policy') {
    $pageTitle = 'BSAFE - Refund Policy';
    $activeNav = 'store';
    ob_start();
    include __DIR__ . '/pages/refund_policy.php';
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
    // Health probes from monitors / load balancers want JSON; humans clicking
    // in from a status page want a tiny readable confirmation. Same data,
    // different framing depending on the Accept header.
    $configFile = is_file($appRoot . '/config.php') ? $appRoot . '/config.php' : $appRoot . '/config.sample.php';
    $cfg = is_file($configFile) ? (require $configFile) : [];
    $dataDirHealth = is_array($cfg) ? ($cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data')) : ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
    require_once $appRoot . '/includes/storage_mode.php';
    $mode = bsafe_storage_mode_name(is_array($cfg) ? $cfg : [], $dataDirHealth);
    require_once $appRoot . '/includes/error_handler.php';
    if (function_exists('bsafe_request_prefers_html') && bsafe_request_prefers_html()) {
        $base = $GLOBALS['basePath'] ?? '';
        bsafe_standalone_page(
            'Service is healthy',
            'BSAFE Licensing is up and running.',
            ($base !== '' ? rtrim($base, '/') : '') . '/',
            'Go home',
            $base,
            200
        );
        return;
    }
    header('Content-Type: application/json; charset=utf-8');
    echo json_encode(['status' => 'ok', 'service' => 'BSAFE_Licensing', 'mode' => $mode]);
    return;
} else {
    bsafe_render_not_found();
}

// Per-page descriptions and canonical URLs for search and social previews (when you share links).
if (!isset($layoutMetaDescription)) {
    if ($page === 'landing' || $page === '') {
        $layoutMetaDescription = 'BSAFE: affordable enterprise-style backup for Windows. Encrypted incremental backups, bare-metal recovery, and fleet management. Compare plans and pricing on the site.';
    } elseif ($page === 'store') {
        $layoutMetaDescription = 'BSAFE plans and one-time per-seat pricing on the public store. Browse without an account; sign in at checkout. Monthly subscription optional if enabled by the site admin.';
    } elseif ($page === 'downloads') {
        $layoutMetaDescription = 'Download BSAFE Manager and Windows agents. SHA256 checksums included.';
    } elseif ($page === 'docs' && isset($section) && $section !== '') {
        $layoutMetaDescription = 'BSAFE documentation (' . $section . '): install, backup, restore, licensing, and operations.';
    }
}
if (!isset($layoutCanonicalPath)) {
    if ($page === 'landing' || $page === '') {
        $layoutCanonicalPath = '/';
    } elseif ($page === 'store') {
        $layoutCanonicalPath = '/store';
    } elseif ($page === 'downloads') {
        $layoutCanonicalPath = '/downloads';
    } elseif ($page === 'docs' && isset($section) && $section !== '') {
        $layoutCanonicalPath = '/docs/' . $section;
    }
}

include __DIR__ . '/includes/layout.php';
