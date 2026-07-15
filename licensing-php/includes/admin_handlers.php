<?php
/**
 * Admin web handlers: POST actions and redirects.
 * Included by admin.php after auth. Expects: $store, $cfg, $dataDir, $adminBaseUrl, $action, $message, $plans.
 * All handlers redirect and exit; control only returns if no handler matched.
 */
declare(strict_types=1);

require_once __DIR__ . '/admin_resolve.php';
require_once __DIR__ . '/csrf.php';
require_once __DIR__ . '/secret_store.php';

if (!function_exists('bsafe_admin_require_reauth')) {
    /**
     * Sensitive admin actions (download secrets, full site backup, regenerate
     * keys) require a fresh password re-entry on top of the existing admin
     * session, even though the admin is already signed in. This blocks two
     * realistic attack paths:
     *   1. CSRF + session-fixation chain that survives the CSRF token check.
     *   2. A logged-in admin who walks away from their desk; an opportunist
     *      cannot exfiltrate secrets without knowing the password.
     *
     * Returns true on success. On failure, sets a session message, redirects
     * to $redirectTo, and exits. Callers should also bsafe_audit_admin_action
     * on success so we have a permanent record of who pulled what when.
     */
    function bsafe_admin_require_reauth(LicensingStorageInterface $store, string $redirectTo): bool {
        $reauth = (string) ($_POST['_admin_reauth_password'] ?? '');
        $userId = (string) ($_SESSION[BSAFE_ADMIN_USER_KEY] ?? '');
        if ($userId === '' || $reauth === '') {
            $_SESSION['admin_message'] = 'Re-enter your admin password to confirm this sensitive action.';
            header('Location: ' . $redirectTo);
            exit;
        }
        // Lockout: throttle password re-entry so a stolen admin session cannot
        // brute-force the account password against this prompt. Bound to the
        // session (which is what carries the admin auth in the first place).
        $now = time();
        $rl = $_SESSION['admin_reauth_rl'] ?? ['fails' => 0, 'first' => $now, 'lock_until' => 0];
        if (!is_array($rl)) { $rl = ['fails' => 0, 'first' => $now, 'lock_until' => 0]; }
        if ((int) ($rl['lock_until'] ?? 0) > $now) {
            $wait = (int) ceil(((int) $rl['lock_until'] - $now) / 60);
            $_SESSION['admin_message'] = 'Too many failed re-authentication attempts. Try again in about ' . max(1, $wait) . ' minute(s).';
            header('Location: ' . $redirectTo);
            exit;
        }
        // Reset the counter window after 15 minutes of no failures.
        if ($now - (int) ($rl['first'] ?? $now) > 900) {
            $rl = ['fails' => 0, 'first' => $now, 'lock_until' => 0];
        }
        $user = method_exists($store, 'findUserById') ? $store->findUserById($userId) : null;
        $hash = '';
        if (is_array($user)) {
            $hash = (string) ($user['password_hash'] ?? $user['passwordHash'] ?? '');
        }
        $ok = ($hash !== '' && function_exists('auth_verify_password') && auth_verify_password($reauth, $hash));
        if (!$ok) {
            $rl['fails'] = (int) ($rl['fails'] ?? 0) + 1;
            if ($rl['fails'] >= 5) {
                $rl['lock_until'] = $now + 900;
            }
            $_SESSION['admin_reauth_rl'] = $rl;
            // Audit the failed attempt; an attacker probing a stolen session
            // will leave a trail.
            if (method_exists($store, 'addAuditEvent')) {
                try {
                    $store->addAuditEvent('admin.reauth_fail', json_encode([
                        'actorId' => $userId,
                        'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                        'path' => $_SERVER['REQUEST_URI'] ?? '?',
                    ]), iso_utc());
                } catch (Throwable $e) { /* swallow */ }
            }
            $_SESSION['admin_message'] = 'Re-authentication failed. Sensitive action cancelled.';
            header('Location: ' . $redirectTo);
            exit;
        }
        unset($_SESSION['admin_reauth_rl']);
        return true;
    }
}

if (!function_exists('bsafe_audit_admin_action')) {
    /**
     * Append an audit-log entry for sensitive admin actions. Best-effort: a
     * storage failure must never block the action itself (we'd rather keep
     * the action functional than fail closed and lock out an admin).
     */
    function bsafe_audit_admin_action(LicensingStorageInterface $store, string $kind, array $extra = []): void {
        if (!method_exists($store, 'addAuditEvent')) {
            return;
        }
        try {
            $payload = array_merge([
                'actorId' => $_SESSION[BSAFE_ADMIN_USER_KEY] ?? null,
                'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                'ua' => substr((string) ($_SERVER['HTTP_USER_AGENT'] ?? ''), 0, 200),
                'path' => $_SERVER['REQUEST_URI'] ?? '?',
            ], $extra);
            $store->addAuditEvent($kind, json_encode($payload), iso_utc());
        } catch (Throwable $e) {
            error_log('BSAFE audit (' . $kind . '): ' . $e->getMessage());
        }
    }
}

if (!function_exists('bsafe_clean_header_text')) {
    /**
     * Strip control chars (incl. CR/LF) from text that will end up in mail
     * headers (smtp_from, sender display name, template subjects, etc.). This
     * blocks classic header-injection where an attacker pastes "Foo\r\nBcc:
     * x@evil" into a setting and turns the licensing host into a relay or
     * leaks bcc copies of password-reset emails. Also caps length so a giant
     * paste cannot break a Subject: line.
     */
    function bsafe_clean_header_text(mixed $v, int $maxLen = 200): string {
        if ($v === null || !is_string($v)) {
            return '';
        }
        // Drop ASCII C0 (incl. \r \n \t) and DEL.
        $v = preg_replace('/[\x00-\x1f\x7f]/u', '', $v);
        // Drop unicode line separators which can also break header folding.
        $v = preg_replace('/[\x{2028}\x{2029}]/u', '', (string) $v);
        return substr(trim((string) $v), 0, $maxLen);
    }
}

$_bsafe_ajax_actions = ['test-smtp', 'send-test-email'];
$_bsafe_is_xhr = !empty($_SERVER['HTTP_X_REQUESTED_WITH']) && strtolower($_SERVER['HTTP_X_REQUESTED_WITH']) === 'xmlhttprequest';

if ($_SERVER['REQUEST_METHOD'] === 'POST' && in_array($action, $_bsafe_ajax_actions, true)) {
    error_log('[BSAFE] AJAX handler entry: action=' . $action . ', POST[action]=' . ($_POST['action'] ?? '(unset)') . ', content_type=' . ($_SERVER['CONTENT_TYPE'] ?? '(unset)'));
}

// Detect post_max_size exceeded BEFORE CSRF (when exceeded, $_POST is empty so _csrf is missing).
if ($_SERVER['REQUEST_METHOD'] === 'POST' && empty($_POST) && isset($_SERVER['CONTENT_LENGTH']) && (int) $_SERVER['CONTENT_LENGTH'] > 0) {
    $postMax = ini_get('post_max_size');
    $errMsg = 'Request too large (post_max_size: ' . ($postMax ?: 'unknown') . '). Increase post_max_size and upload_max_filesize in php.ini.';
    $_SESSION['admin_message'] = $errMsg;
    if ($_bsafe_is_xhr) {
        header('Content-Type: application/json; charset=utf-8');
        echo json_encode(['ok' => false, 'message' => $errMsg, 'redirect' => $adminBaseUrl . '/products?sub=releases']);
        exit;
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=releases');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && !csrf_validate()) {
    $csrfMsg = 'Invalid or expired security token. Please refresh the page and try again.';
    if (in_array($action, $_bsafe_ajax_actions, true) || $_bsafe_is_xhr) {
        header('Content-Type: application/json; charset=utf-8');
        http_response_code(403);
        echo json_encode(['ok' => false, 'error' => 'csrf', 'message' => $csrfMsg, 'redirect' => $adminBaseUrl . '/' . ($adminSection ?? 'products')]);
        exit;
    }
    $_SESSION['admin_message'] = $csrfMsg;
    header('Location: ' . $adminBaseUrl . '/' . ($adminSection ?? 'products'));
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'create-user') {
    require_once __DIR__ . '/validation.php';
    $email = validation_email($_POST['email'] ?? null);
    $password = (string) ($_POST['password'] ?? '');
    $pwCheck = validation_password($password, $cfg['password_rules'] ?? null);
    if ($email !== null && $pwCheck['ok']) {
        if (!$store->findUserByEmail($email)) {
            $uid = 'usr-' . auth_generate_license_key();
            $hash = auth_hash_password($password);
            $now = iso_utc();
            $store->createUser($uid, $email, $hash, $now, '', '');
            $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
            $store->addActivityLog('account_created', $ip, '/admin', json_encode(['email' => $email, 'userId' => $uid, 'source' => 'admin']), $now);
            $message = 'User created: ' . htmlspecialchars($email);
        } else {
            $message = 'User already exists for this email.';
        }
        unset($_SESSION['admin_form_create_user']);
        $redirectSub = '';
    } else {
        $message = $email === null ? 'Invalid email.' : ($pwCheck['error'] ?? 'Invalid password.');
        if ($email !== null) {
            $_SESSION['admin_form_create_user'] = ['email' => $email];  // $email already validated, max 254
        }
        $redirectSub = '?sub=create-user';
    }
    $_SESSION['admin_message'] = $message;
    header('Location: ' . $adminBaseUrl . '/users' . $redirectSub);
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'update-reseller-pricing') {
    require_once __DIR__ . '/reseller.php';
    $accountId = trim((string) ($_POST['account_id'] ?? ''));
    if ($accountId === '') {
        $_SESSION['admin_message'] = 'Account ID required.';
        header('Location: ' . $adminBaseUrl . '/resellers');
        exit;
    }
    $priceCentsOverride = isset($_POST['price_cents_override']) && $_POST['price_cents_override'] !== '' ? (int) $_POST['price_cents_override'] : null;
    $priceOverridesRaw = $_POST['price_overrides'] ?? [];
    $priceOverrides = [];
    if (is_array($priceOverridesRaw)) {
        foreach ($priceOverridesRaw as $k => $v) {
            if (is_string($k) && $v !== null && $v !== '' && is_numeric($v)) {
                $priceOverrides[$k] = (int) $v;
            }
        }
    }
    $opts = ['priceCentsOverride' => $priceCentsOverride, 'priceOverrides' => $priceOverrides ?: null];
    $result = reseller_update_pricing($dataDir, $accountId, $opts);
    if (isset($result['error'])) {
        $_SESSION['admin_message'] = $result['error'];
    } else {
        $_SESSION['admin_message'] = 'Pricing updated.';
    }
    header('Location: ' . $adminBaseUrl . '/resellers');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'regenerate-reseller-key') {
    require_once __DIR__ . '/reseller.php';
    $accountId = trim((string) ($_POST['account_id'] ?? ''));
    if ($accountId === '') {
        $_SESSION['admin_message'] = 'Account ID required.';
        header('Location: ' . $adminBaseUrl . '/resellers');
        exit;
    }
    $result = reseller_regenerate_api_key($dataDir, $accountId);
    if (isset($result['error'])) {
        $_SESSION['admin_message'] = $result['error'];
    } else {
        $_SESSION['admin_message'] = 'New API key generated. Copy it now; it will not be shown again: ' . ($result['apiKey'] ?? '');
    }
    header('Location: ' . $adminBaseUrl . '/resellers');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'create-reseller-account') {
    require_once __DIR__ . '/validation.php';
    require_once __DIR__ . '/reseller.php';
    $email = validation_email($_POST['email'] ?? null);
    $applicationId = trim($_POST['application_id'] ?? '');
    $companyName = trim($_POST['company_name'] ?? '');
    $priceCentsOverride = isset($_POST['price_cents_override']) && $_POST['price_cents_override'] !== '' ? (int) $_POST['price_cents_override'] : null;
    if ($email === null) {
        $_SESSION['admin_message'] = 'Valid email required.';
        $_SESSION['admin_form_create_reseller'] = ['email' => substr(trim($_POST['email'] ?? ''), 0, 254), 'company_name' => substr($companyName, 0, 200)];
    } else {
        unset($_SESSION['admin_form_create_reseller']);
        $result = reseller_create_account($dataDir, [
            'applicationId' => $applicationId ?: null,
            'email' => $email,
            'companyName' => $companyName,
            'priceCentsOverride' => $priceCentsOverride,
        ]);
        if (isset($result['error'])) {
            $_SESSION['admin_message'] = $result['error'];
            $_SESSION['admin_form_create_reseller'] = ['email' => $email, 'company_name' => substr($companyName, 0, 200)];
        } else {
            $user = $store->findUserByEmail($email);
            if (!$user) {
                $uid = 'usr-' . auth_generate_license_key();
                $hash = auth_hash_password(bin2hex(random_bytes(24)));
                $now = iso_utc();
                $store->createUser($uid, $email, $hash, $now, '', $companyName);
                $store->setUserType($uid, 'reseller');
                $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
                $store->addActivityLog('account_created', $ip, '/admin', json_encode(['email' => $email, 'userId' => $uid, 'source' => 'reseller']), $now);
            } else {
                $uid = (string) ($user['id'] ?? '');
                if ($uid !== '') $store->setUserType($uid, 'reseller');
            }
            $_SESSION['admin_message'] = 'Reseller account created. API key (copy now, not shown again): ' . ($result['apiKey'] ?? '');
        }
    }
    $redirectSection = ($_POST['redirect_section'] ?? '') === 'users' ? 'users' : 'resellers';
    header('Location: ' . $adminBaseUrl . '/' . $redirectSection . ($redirectSection === 'users' ? '?sub=create-reseller' : ''));
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'approve-nonprofit') {
    require_once __DIR__ . '/validation.php';
    $email = validation_email($_POST['email'] ?? null);
    $orgName = trim($_POST['org_name'] ?? '');
    if ($email === null) {
        $_SESSION['admin_message'] = 'Valid email required.';
        $_SESSION['admin_form_approve_nonprofit'] = ['email' => substr(trim($_POST['email'] ?? ''), 0, 254), 'org_name' => substr($orgName, 0, 200)];
    } else {
        unset($_SESSION['admin_form_approve_nonprofit']);
        $user = $store->findUserByEmail($email);
        if (!$user) {
            $uid = 'usr-' . auth_generate_license_key();
            $hash = auth_hash_password(bin2hex(random_bytes(24)));
            $now = iso_utc();
            $store->createUser($uid, $email, $hash, $now, '', $orgName);
            $store->setUserType($uid, 'nonprofit');
            $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
            $store->addActivityLog('account_created', $ip, '/admin', json_encode(['email' => $email, 'userId' => $uid, 'source' => 'nonprofit']), $now);
            $_SESSION['admin_message'] = 'Nonprofit approved. User created. They can reset password at /reset-password to sign in.';
        } else {
            $uid = (string) ($user['id'] ?? '');
            if ($uid !== '') {
                $store->setUserType($uid, 'nonprofit');
                $_SESSION['admin_message'] = 'Nonprofit approved. User will see 50% off pricing when they sign in.';
            } else {
                $_SESSION['admin_message'] = 'Could not find user.';
            }
        }
    }
    $redirectSection = ($_POST['redirect_section'] ?? '') === 'users' ? 'users' : 'resellers';
    header('Location: ' . $adminBaseUrl . '/' . $redirectSection . ($redirectSection === 'users' ? '?sub=create-nonprofit' : '?sub=nonprofit-apps'));
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'create-admin') {
    require_once __DIR__ . '/validation.php';
    $email = validation_email($_POST['email'] ?? null) ?? 'admin@localhost';
    $password = (string) ($_POST['password'] ?? '');
    $generated = false;
    $pwCheck = validation_password($password, $cfg['password_rules'] ?? null);
    if (!$pwCheck['ok']) {
        $password = bin2hex(random_bytes(12));
        $generated = true;
    }
    $hash = auth_hash_password($password);
    $now = iso_utc();
    $user = $store->findUserByEmail($email);
    if (!$user) {
        $uid = 'usr-' . auth_generate_license_key();
        $store->createUser($uid, $email, $hash, $now, 'Admin', 'BSAFE');
        $created = true;
    } else {
        $uid = (string) ($user['id'] ?? '');
        if ($uid !== '') {
            $store->updateUserPassword($uid, $hash);
        }
        $created = false;
    }
    $store->grantAdmin($uid, $now);
    // Audit-log the grant (do NOT log the password). Admin should distribute the
    // credential out-of-band (or the operator pasted it themselves and already knows).
    if (method_exists($store, 'addAuditEvent')) {
        try {
            $actorId = $_SESSION['bsafe_admin_user_id'] ?? null;
            $store->addAuditEvent('admin.create_admin', json_encode([
                'targetUserId' => $uid,
                'targetEmail' => $email,
                'actorId' => $actorId,
                'created' => $created,
                'passwordGenerated' => $generated,
            ]), $now);
        } catch (Throwable $e) {
            error_log('BSAFE audit: ' . $e->getMessage());
        }
    }
    if ($generated) {
        // Surface the generated password ONCE, on a dedicated success view, never
        // echoed back into a flash on a normal admin page. Stash it into a short-lived
        // one-shot session slot keyed by a token so the view URL itself does not leak it.
        $oneShot = bin2hex(random_bytes(16));
        $_SESSION['admin_create_admin_oneshot'] = [
            'token' => $oneShot,
            'email' => $email,
            'password' => $password,
            'expires_at' => time() + 120,
        ];
        $_SESSION['admin_message'] = 'Admin created/updated: ' . htmlspecialchars($email) . '. A temporary password was generated. Open the one-time view to copy it.';
        header('Location: ' . $adminBaseUrl . '/users?sub=create-admin&oneshot=' . urlencode($oneShot));
    } else {
        $_SESSION['admin_message'] = 'Admin created/updated: ' . htmlspecialchars($email) . '.';
        header('Location: ' . $adminBaseUrl . '/users?sub=create-admin');
    }
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'revoke-admin') {
    $userId = trim((string) ($_POST['user_id'] ?? ''));
    $adminIds = $store->listAdminUserIds();
    if (count($adminIds) <= 1) {
        $_SESSION['admin_message'] = 'Cannot revoke the last admin.';
    } elseif ($userId !== '' && in_array($userId, $adminIds, true)) {
        $store->revokeAdmin($userId);
        $_SESSION['admin_message'] = 'Admin rights revoked.';
    } else {
        $_SESSION['admin_message'] = 'Invalid user or user is not an admin.';
    }
    header('Location: ' . $adminBaseUrl . '/users?sub=list');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'delete-admin-user') {
    $userId = trim((string) ($_POST['user_id'] ?? ''));
    $adminIds = $store->listAdminUserIds();
    if (count($adminIds) <= 1 && in_array($userId, $adminIds, true)) {
        $_SESSION['admin_message'] = 'Cannot delete the last admin.';
    } elseif ($userId !== '') {
        $user = $store->findUserById($userId);
        $email = (string) ($user['email'] ?? '');
        $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
        $now = iso_utc();
        $store->addActivityLog('account_deleted', $ip, '/admin', json_encode(['email' => $email, 'userId' => $userId, 'source' => 'admin']), $now);
        $store->revokeAdmin($userId);
        $store->deleteUserCascade($userId);
        $_SESSION['admin_message'] = 'User and account deleted.';
    } else {
        $_SESSION['admin_message'] = 'Invalid user.';
    }
    header('Location: ' . $adminBaseUrl . '/users?sub=list');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'reset-password') {
    require_once __DIR__ . '/validation.php';
    $userId = trim((string) ($_POST['user_id'] ?? ''));
    $newPassword = (string) ($_POST['new_password'] ?? '');
    $confirmPassword = (string) ($_POST['confirm_password'] ?? '');
    if ($userId !== '' && $store->findUserById($userId)) {
        $pwCheck = validation_password($newPassword, $cfg['password_rules'] ?? null);
        if (!$pwCheck['ok']) {
            $_SESSION['admin_message'] = $pwCheck['error'];
        } elseif ($newPassword !== $confirmPassword) {
            $_SESSION['admin_message'] = 'Passwords do not match.';
        } else {
            $store->updateUserPassword($userId, auth_hash_password($newPassword));
            if (method_exists($store, 'setUserMustChangePassword')) {
                $store->setUserMustChangePassword($userId, false, iso_utc());
            }
            // Audit W7.6: if an admin used this panel to reset the
            // bootstrap admin's password, the on-disk credentials file
            // is now stale. Clean it up.
            if (function_exists('bsafe_cleanup_initial_admin_credentials_file')) {
                bsafe_cleanup_initial_admin_credentials_file($store, $userId, $dataDir);
            }
            $_SESSION['admin_message'] = 'Password reset.';
        }
    } else {
        $_SESSION['admin_message'] = 'User not found.';
    }
    header('Location: ' . $adminBaseUrl . '/users' . ($userId ? '?user=' . rawurlencode($userId) : ''));
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'update-user') {
    $userId = trim((string) ($_POST['user_id'] ?? ''));
    $fullName = trim((string) ($_POST['full_name'] ?? ''));
    $companyName = trim((string) ($_POST['company_name'] ?? ''));
    $userType = in_array($_POST['user_type'] ?? '', ['user', 'reseller', 'nonprofit'], true) ? $_POST['user_type'] : 'user';
    $accountStatus = in_array($_POST['account_status'] ?? '', ['active', 'hold'], true) ? $_POST['account_status'] : 'active';
    if ($userId !== '' && $store->findUserById($userId)) {
        $store->upsertUserProfile($userId, $fullName, $companyName, iso_utc());
        $store->setUserType($userId, $userType);
        $store->setUserAccountStatus($userId, $accountStatus);
        $_SESSION['admin_message'] = 'User updated.';
    } else {
        $_SESSION['admin_message'] = 'User not found.';
    }
    header('Location: ' . $adminBaseUrl . '/users' . ($userId ? '?user=' . rawurlencode($userId) : ''));
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'delete-user') {
    $userId = trim((string) ($_POST['user_id'] ?? ''));
    $adminIds = $store->listAdminUserIds();
    if ($userId !== '' && in_array($userId, $adminIds, true) && count($adminIds) <= 1) {
        $_SESSION['admin_message'] = 'Cannot delete the last admin.';
    } elseif ($userId !== '' && $store->findUserById($userId)) {
        $user = $store->findUserById($userId);
        $email = (string) ($user['email'] ?? '');
        $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
        $now = iso_utc();
        $store->addActivityLog('account_deleted', $ip, '/admin', json_encode(['email' => $email, 'userId' => $userId, 'source' => 'admin']), $now);
        $store->revokeAdmin($userId);
        $store->deleteUserCascade($userId);
        $_SESSION['admin_message'] = 'User deleted.';
    } else {
        $_SESSION['admin_message'] = 'User not found.';
    }
    header('Location: ' . $adminBaseUrl . '/users');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'add-release') {
    $addReleaseSuccess = false;
    $version = trim($_POST['version'] ?? '');
    $channel = trim($_POST['channel'] ?? 'stable');
    $productType = validation_product_type($_POST['product_type'] ?? null);
    $downloadUrl = trim($_POST['download_url'] ?? '');
    $sha256 = trim($_POST['sha256'] ?? '');
    $notes = trim($_POST['notes'] ?? '');
    if ($version !== '' && preg_match('/^[\d.]+$/', $version) && strlen($version) <= 32) {
        $baseUrl = (isset($_SERVER['HTTPS']) && $_SERVER['HTTPS'] === 'on' ? 'https' : 'http') . '://' . ($_SERVER['HTTP_HOST'] ?? '');
        $releasesDir = rtrim($dataDir, DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'releases';
        if (!is_dir($releasesDir)) {
            @mkdir($releasesDir, 0755, true);
        }
        $prefix = ['agent' => 'BSAFE_Installer', 'manager' => 'BSAFE_Manager', 'rescue' => 'BSAFE_Rescue', 'other' => 'BSAFE_Other'][$productType] ?? 'BSAFE_Installer';
        $uploadError = null;
        $msiFile = $_FILES['msi_file'] ?? null;
        if ($msiFile && is_array($msiFile) && ($msiFile['name'] ?? '') !== '' && $msiFile['error'] !== UPLOAD_ERR_OK) {
            require_once __DIR__ . '/validation.php';
            $uploadCheck = validation_release_upload($msiFile);
            $uploadError = $uploadCheck['error'] ?? 'Upload failed.';
        } elseif ($msiFile && $msiFile['error'] === UPLOAD_ERR_OK && $msiFile['size'] > 0) {
            require_once __DIR__ . '/validation.php';
            $uploadCheck = validation_release_upload($msiFile);
            if (!$uploadCheck['ok']) {
                $uploadError = $uploadCheck['error'] ?? 'Invalid upload.';
            } else {
            $versionDir = $releasesDir . DIRECTORY_SEPARATOR . $version;
            if (!is_dir($versionDir)) {
                @mkdir($versionDir, 0755, true);
            }
            $ext = strtolower(pathinfo($msiFile['name'], PATHINFO_EXTENSION) ?: 'msi');
            if (!in_array($ext, VALID_EXTENSIONS, true)) $ext = 'msi';
            $destName = $prefix . '_' . $version . '.' . $ext;
            $destPath = $versionDir . DIRECTORY_SEPARATOR . $destName;
            if (move_uploaded_file($msiFile['tmp_name'], $destPath)) {
                $downloadUrl = ($productType === 'agent' && strtolower($ext) === 'msi')
                    ? rtrim($baseUrl, '/') . '/api/updates/download/' . $version
                    : rtrim($baseUrl, '/') . '/api/updates/download/' . $version . '?productType=' . urlencode($productType) . '&ext=' . urlencode(strtolower($ext));
                if ($sha256 === '' && is_file($destPath) && function_exists('hash_file')) {
                    $sha256 = hash_file('sha256', $destPath);
                }
            } else {
                $message = 'Release saved but MSI upload failed (check releases dir is writable).';
            }
            }
        }
        if ($uploadError !== null) {
            $message = $uploadError;
        } elseif ($downloadUrl === '') {
            $downloadUrl = rtrim($baseUrl, '/') . '/api/updates/download/' . $version;
        } else {
            $dl = trim($downloadUrl);
            $dlLower = strtolower($dl);
            $fallbackDownloadUrl = rtrim($baseUrl, '/') . '/api/updates/download/' . $version;
            if (strpos($dlLower, 'javascript:') === 0 || strpos($dlLower, 'data:') === 0 || strpos($dlLower, 'vbscript:') === 0) {
                $message = 'Download URL must be http/https or a relative path.';
                $downloadUrl = $fallbackDownloadUrl;
            } elseif (!preg_match('#^(https?://|/)#', $dl)) {
                $message = 'Download URL must start with http://, https://, or /.';
                $downloadUrl = $fallbackDownloadUrl;
            } elseif (strpos($dl, '/') === 0 && strpos($dl, '//') !== 0) {
                // Relative path on this site: always allowed.
            } else {
                // Absolute http(s) URL: the host must be allowlisted (this site's
                // own host, or a CDN host explicitly listed in config), so a
                // compromised or mistyped admin value can't point users off-site.
                $urlHost = strtolower((string) parse_url($dl, PHP_URL_HOST));
                $allowedHosts = [];
                $siteHost = strtolower((string) parse_url(rtrim($baseUrl, '/'), PHP_URL_HOST));
                if ($siteHost !== '') {
                    $allowedHosts[] = $siteHost;
                    $allowedHosts[] = (strpos($siteHost, 'www.') === 0) ? substr($siteHost, 4) : ('www.' . $siteHost);
                }
                foreach ((array) ($cfg['downloads_url_allowed_hosts'] ?? []) as $allowedHost) {
                    $allowedHost = strtolower(trim((string) $allowedHost));
                    if ($allowedHost !== '') { $allowedHosts[] = $allowedHost; }
                }
                if ($urlHost === '' || !in_array($urlHost, $allowedHosts, true)) {
                    $message = 'Download URL host "' . $urlHost . '" is not allowed. Use a relative /path, your own site domain, or add the host to downloads_url_allowed_hosts in config.php.';
                    $downloadUrl = $fallbackDownloadUrl;
                }
            }
        }
        if ($uploadError === null) {
        require_once __DIR__ . '/downloads_helper.php';
        if ($sha256 !== '') {
            $shaNorm = downloads_normalize_sha256($sha256);
            if ($shaNorm !== '') {
                $sha256 = $shaNorm;
            }
        }
        $now = iso_utc();
        $id = 'rel-' . preg_replace('/[^a-z0-9.]/i', '-', $version) . '-' . preg_replace('/[^a-z0-9]/i', '-', $channel) . '-' . $productType;
        try {
            $store->upsertRelease($id, $version, $channel, $downloadUrl, $sha256, $notes, $now, false, $productType);
            $addReleaseSuccess = true;
            $message = $message ?: ('Release added (hidden). Use the Publish checkbox in the list to make it visible in downloads and update checks.');
        } catch (Throwable $e) {
            error_log('[BSAFE] add-release failed: ' . $e->getMessage());
            $message = 'Failed to save release. Check server logs for details.';
        }
        }
    } else {
        $message = 'Invalid version (use digits and dots only).';
    }
    $_SESSION['admin_message'] = $message;
    $isXhr = !empty($_SERVER['HTTP_X_REQUESTED_WITH']) && strtolower($_SERVER['HTTP_X_REQUESTED_WITH']) === 'xmlhttprequest';
    if ($isXhr) {
        header('Content-Type: application/json; charset=utf-8');
        $redirectUrl = $adminBaseUrl . '/products?sub=releases';
        echo json_encode(['ok' => $addReleaseSuccess, 'message' => $message, 'redirect' => $redirectUrl]);
        exit;
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=releases');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'set-release-published') {
    $version = trim((string) ($_POST['version'] ?? ''));
    $channel = trim((string) ($_POST['channel'] ?? '')) ?: 'stable';
    $productType = validation_product_type($_POST['product_type'] ?? null);
    $pubRaw = isset($_POST['published']) ? trim((string) $_POST['published']) : '';
    $published = ($pubRaw === '1');
    if ($version !== '' && preg_match('/^[\d.]+$/', $version) && strlen($version) <= 32) {
        try {
            $store->setReleasePublished($version, $channel, $productType, $published);
            $message = $published ? ('Release published: ' . htmlspecialchars($version) . '.') : ('Release hidden: ' . htmlspecialchars($version) . '.');
        } catch (Throwable $e) {
            error_log('[BSAFE] set-release-published failed: ' . $e->getMessage());
            $message = 'Failed to update release. Check server logs for details.';
        }
    } else {
        $message = 'Invalid version.';
    }
    $_SESSION['admin_message'] = $message;
    header('Location: ' . $adminBaseUrl . '/products?sub=releases');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'delete-release') {
    $version = trim($_POST['version'] ?? '');
    $channel = trim($_POST['channel'] ?? 'stable');
    $productType = validation_product_type($_POST['product_type'] ?? null);
    if ($version !== '' && preg_match('/^[\d.]+$/', $version) && strlen($version) <= 32) {
        $current = $store->getPublishedRelease($channel, $productType);
        if ($current && ($current['version'] ?? '') === $version) {
            $message = 'Cannot delete the published release. Publish another version first.';
        } else {
            $store->deleteRelease($version, $channel, $productType);
            $releasesDir = rtrim($dataDir, DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'releases';
            $deleteFile = !empty($_POST['delete_file']);
            if ($deleteFile && is_dir($releasesDir)) {
                $prefix = ['agent' => 'BSAFE_Installer', 'manager' => 'BSAFE_Manager', 'rescue' => 'BSAFE_Rescue', 'other' => 'BSAFE_Other'][$productType] ?? 'BSAFE_Installer';
                $exts = $productType === 'agent' ? ['msi'] : ['msi', 'exe', 'iso', 'img', 'zip'];
                $versionDir = $releasesDir . DIRECTORY_SEPARATOR . $version;
                $realReleases = realpath($releasesDir);
                $deleted = false;
                foreach ($exts as $e) {
                    $fp = $versionDir . DIRECTORY_SEPARATOR . $prefix . '_' . $version . '.' . $e;
                    if (is_file($fp) && $realReleases !== false && realpath($fp) !== false && validation_path_under(realpath($fp), $realReleases)) {
                        @unlink($fp);
                        $deleted = true;
                        break;
                    }
                }
                if (!$deleted) {
                    foreach ($exts as $e) {
                        $fp = $releasesDir . DIRECTORY_SEPARATOR . $prefix . '_' . $version . '.' . $e;
                        if (is_file($fp) && $realReleases !== false && realpath($fp) !== false && validation_path_under(realpath($fp), $realReleases)) {
                            @unlink($fp);
                            break;
                        }
                    }
                }
                if (is_dir($versionDir) && count(scandir($versionDir)) <= 2) {
                    @rmdir($versionDir);
                }
            }
            $message = 'Release deleted: ' . htmlspecialchars($version) . ' (' . htmlspecialchars($channel) . ').';
        }
    } else {
        $message = 'Invalid version.';
    }
    $_SESSION['admin_message'] = $message;
    header('Location: ' . $adminBaseUrl . '/products?sub=releases');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'regenerate-admin-secret') {
    bsafe_admin_require_reauth($store, $adminBaseUrl . '/site?sub=admin-secret');
    $newSecret = base64_encode(random_bytes(32));
    $now = iso_utc();
    $store->upsertSiteSetting('admin_secret', $newSecret, $now);
    bsafe_audit_admin_action($store, 'admin.secret_rotate', ['target' => 'admin_secret']);
    $_SESSION['admin_message'] = 'Admin secret generated/regenerated. Update cron jobs or scripts that use it.';
    header('Location: ' . $adminBaseUrl . '/site');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'regenerate-auth-secret') {
    bsafe_admin_require_reauth($store, $adminBaseUrl . '/site?sub=auth-secret');
    $newSecret = base64_encode(random_bytes(32));
    $now = iso_utc();
    $store->upsertSiteSetting('auth_secret', $newSecret, $now);
    bsafe_audit_admin_action($store, 'admin.secret_rotate', ['target' => 'auth_secret']);
    $_SESSION['admin_message'] = 'Auth secret regenerated. All users have been logged out.';
    header('Location: ' . $adminBaseUrl . '/site');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-site-settings') {
    $now = iso_utc();
    $siteName = substr(trim((string) ($_POST['site_name'] ?? '')), 0, 120);
    $siteUrl = substr(trim((string) ($_POST['site_url'] ?? '')), 0, 300);
    $supportEmail = substr(trim((string) ($_POST['support_email'] ?? '')), 0, 255);
    if ($siteName !== '') $store->upsertSiteSetting('site_name', $siteName, $now);
    if ($siteUrl !== '' || $store->getSiteSetting('site_url') !== null) $store->upsertSiteSetting('site_url', $siteUrl, $now);
    if ($supportEmail !== '' || $store->getSiteSetting('support_email') !== null) $store->upsertSiteSetting('support_email', $supportEmail, $now);
    $_SESSION['admin_message'] = 'Site settings saved.';
    header('Location: ' . $adminBaseUrl . '/site');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'ensure-secret-store-key') {
    if (secret_store_get_configured_key_bytes($store, $cfg ?? []) !== '') {
        $_SESSION['admin_message'] = 'Secret store key is already configured.';
    } else {
        secret_store_resolve_key_bytes($store, $cfg ?? []);
        $_SESSION['admin_message'] = 'Secret store key generated and saved to site settings.';
    }
    header('Location: ' . $adminBaseUrl . '/site?sub=site-settings');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'download-site-secrets-backup') {
    require_once __DIR__ . '/admin_site_secrets_backup.php';
    if (empty($_POST['confirm_secrets_backup'])) {
        $_SESSION['admin_message'] = 'Confirm the warning checkbox to download the secrets backup.';
        header('Location: ' . $adminBaseUrl . '/site?sub=secrets-backup');
        exit;
    }
    bsafe_admin_require_reauth($store, $adminBaseUrl . '/site?sub=secrets-backup');
    bsafe_audit_admin_action($store, 'admin.secrets_backup_download');
    $body = bsafe_format_site_secrets_backup($store, $cfg ?? []);
    $fn = 'bsafe-site-secrets-' . gmdate('Ymd-His') . 'Z.txt';
    header('Content-Type: text/plain; charset=utf-8');
    header('Content-Disposition: attachment; filename="' . $fn . '"');
    header('Content-Length: ' . (string) strlen($body));
    header('Cache-Control: no-store, no-cache, must-revalidate');
    header('Pragma: no-cache');
    header('X-Content-Type-Options: nosniff');
    echo $body;
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'download-site-full-backup') {
    require_once __DIR__ . '/admin_site_full_backup.php';
    if (empty($_POST['confirm_full_site_backup'])) {
        $_SESSION['admin_message'] = 'Confirm the checkbox to download the full site backup.';
        header('Location: ' . $adminBaseUrl . '/site?sub=site-archive');
        exit;
    }
    bsafe_admin_require_reauth($store, $adminBaseUrl . '/site?sub=site-archive');
    bsafe_audit_admin_action($store, 'admin.full_backup_download', ['includeConfig' => !empty($_POST['include_config_php'])]);
    if (!class_exists(ZipArchive::class)) {
        $_SESSION['admin_message'] = 'PHP zip extension (ZipArchive) is not enabled. Ask your host to enable it.';
        header('Location: ' . $adminBaseUrl . '/site?sub=site-archive');
        exit;
    }
    @set_time_limit(600);
    require_once __DIR__ . '/storage_mode.php';
    $useJson = !bsafe_storage_use_sqlite($cfg, $dataDir);
    $pdo = $GLOBALS['bsafe_admin_pdo'] ?? null;
    if (!$useJson && !($pdo instanceof PDO) && isset($store) && method_exists($store, 'getPdo')) {
        $pdo = $store->getPdo();
    }
    if (!$useJson && !($pdo instanceof PDO)) {
        $_SESSION['admin_message'] = 'SQLite connection is not available for backup.';
        header('Location: ' . $adminBaseUrl . '/site?sub=site-archive');
        exit;
    }
    $includeConfig = !empty($_POST['include_config_php']);
    $result = bsafe_create_site_full_backup_zip($dataDir, $cfg ?? [], $useJson, $useJson ? null : $pdo, $includeConfig);
    if (!$result['ok']) {
        $_SESSION['admin_message'] = $result['error'] ?? 'Backup failed.';
        header('Location: ' . $adminBaseUrl . '/site?sub=site-archive');
        exit;
    }
    $zipPath = $result['path'];
    $fn = 'bsafe-site-backup-' . gmdate('Ymd-His') . 'Z.zip';
    $size = @filesize($zipPath);
    header('Content-Type: application/zip');
    header('Content-Disposition: attachment; filename="' . $fn . '"');
    if ($size !== false) {
        header('Content-Length: ' . (string) $size);
    }
    header('Cache-Control: no-store, no-cache, must-revalidate');
    header('Pragma: no-cache');
    header('X-Content-Type-Options: nosniff');
    readfile($zipPath);
    @unlink($zipPath);
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-oauth-social-login') {
    $now = iso_utc();
    $siteUrl = trim((string) ($store->getSiteSetting('site_url') ?: ($cfg['site_url'] ?? '')));
    $googleEnabled = !empty($_POST['oauth_google_enabled']);
    $microsoftEnabled = !empty($_POST['oauth_microsoft_enabled']);
    $facebookEnabled = !empty($_POST['oauth_facebook_enabled']);
    $gId = substr(trim((string) ($_POST['oauth_google_client_id'] ?? '')), 0, 512);
    $gSec = (string) ($_POST['oauth_google_client_secret'] ?? '');
    $clearGSec = !empty($_POST['oauth_google_clear_secret']);
    $curGStored = (string) ($store->getSiteSetting('oauth_google_client_secret') ?: '');
    try {
        $curGPlain = secret_store_decrypt_value($curGStored, $store, $cfg ?? []);
    } catch (Throwable $e) {
        $curGPlain = '';
    }

    $mId = substr(trim((string) ($_POST['oauth_microsoft_client_id'] ?? '')), 0, 512);
    $mSec = (string) ($_POST['oauth_microsoft_client_secret'] ?? '');
    $clearMSec = !empty($_POST['oauth_microsoft_clear_secret']);
    $curMStored = (string) ($store->getSiteSetting('oauth_microsoft_client_secret') ?: '');
    try {
        $curMPlain = secret_store_decrypt_value($curMStored, $store, $cfg ?? []);
    } catch (Throwable $e) {
        $curMPlain = '';
    }
    $mTenant = strtolower(trim((string) ($_POST['oauth_microsoft_tenant'] ?? 'common')));
    if ($mTenant === '' || !preg_match('/^[a-z0-9._-]+$/i', $mTenant)) {
        $mTenant = 'common';
    }
    if (strlen($mTenant) > 64) {
        $mTenant = 'common';
    }

    $fId = substr(trim((string) ($_POST['oauth_facebook_client_id'] ?? '')), 0, 512);
    $fSec = (string) ($_POST['oauth_facebook_client_secret'] ?? '');
    $clearFSec = !empty($_POST['oauth_facebook_clear_secret']);
    $curFStored = (string) ($store->getSiteSetting('oauth_facebook_client_secret') ?: '');
    try {
        $curFPlain = secret_store_decrypt_value($curFStored, $store, $cfg ?? []);
    } catch (Throwable $e) {
        $curFPlain = '';
    }

    if (($googleEnabled || $microsoftEnabled || $facebookEnabled) && $siteUrl === '') {
        $_SESSION['admin_message'] = 'Set Site URL first (Admin > Site > Site settings) before enabling social login.';
        header('Location: ' . $adminBaseUrl . '/site?sub=social-login');
        exit;
    }
    // Any non-empty secret must be encrypted before storing.
    $wantsGoogleSecret = ($gSec !== '') || ($curGPlain !== '' && !$clearGSec);
    $wantsMicrosoftSecret = ($mSec !== '') || ($curMPlain !== '' && !$clearMSec);
    $wantsFacebookSecret = ($fSec !== '') || ($curFPlain !== '' && !$clearFSec);
    if (($wantsGoogleSecret || $wantsMicrosoftSecret || $wantsFacebookSecret) && !secret_store_has_key($store, $cfg ?? [])) {
        $_SESSION['admin_message'] = 'Secret store key is not available (storage required).';
        header('Location: ' . $adminBaseUrl . '/site?sub=social-login');
        exit;
    }

    $nextGPlain = $gSec !== '' ? substr($gSec, 0, 512) : ($clearGSec ? '' : $curGPlain);
    $nextMSPlain = $mSec !== '' ? substr($mSec, 0, 512) : ($clearMSec ? '' : $curMPlain);
    $nextFPlain = $fSec !== '' ? substr($fSec, 0, 512) : ($clearFSec ? '' : $curFPlain);
    if ($googleEnabled && ($gId === '' || $nextGPlain === '')) {
        $_SESSION['admin_message'] = 'Google sign-in is enabled but Client ID or Client secret is missing.';
        header('Location: ' . $adminBaseUrl . '/site?sub=social-login');
        exit;
    }
    if ($microsoftEnabled && ($mId === '' || $nextMSPlain === '')) {
        $_SESSION['admin_message'] = 'Microsoft sign-in is enabled but Client ID or Client secret is missing.';
        header('Location: ' . $adminBaseUrl . '/site?sub=social-login');
        exit;
    }
    if ($facebookEnabled && ($fId === '' || $nextFPlain === '')) {
        $_SESSION['admin_message'] = 'Facebook sign-in is enabled but App ID or App secret is missing.';
        header('Location: ' . $adminBaseUrl . '/site?sub=social-login');
        exit;
    }

    $nextGStored = '';
    $nextMStored = '';
    $nextFStored = '';
    try {
        $nextGStored = $nextGPlain !== '' ? secret_store_encrypt_value($nextGPlain, $store, $cfg ?? []) : '';
        $nextMStored = $nextMSPlain !== '' ? secret_store_encrypt_value($nextMSPlain, $store, $cfg ?? []) : '';
        $nextFStored = $nextFPlain !== '' ? secret_store_encrypt_value($nextFPlain, $store, $cfg ?? []) : '';
    } catch (Throwable $e) {
        $_SESSION['admin_message'] = 'Could not encrypt OAuth secret values. Check OpenSSL and secret store key.';
        header('Location: ' . $adminBaseUrl . '/site?sub=social-login');
        exit;
    }

    $store->upsertSiteSetting('oauth_google_enabled', $googleEnabled ? '1' : '0', $now);
    $store->upsertSiteSetting('oauth_google_client_id', $gId, $now);
    $store->upsertSiteSetting('oauth_google_client_secret', $nextGStored, $now);
    $store->upsertSiteSetting('oauth_microsoft_enabled', $microsoftEnabled ? '1' : '0', $now);
    $store->upsertSiteSetting('oauth_microsoft_client_id', $mId, $now);
    $store->upsertSiteSetting('oauth_microsoft_client_secret', $nextMStored, $now);
    $store->upsertSiteSetting('oauth_microsoft_tenant', $mTenant, $now);
    $store->upsertSiteSetting('oauth_facebook_enabled', $facebookEnabled ? '1' : '0', $now);
    $store->upsertSiteSetting('oauth_facebook_client_id', $fId, $now);
    $store->upsertSiteSetting('oauth_facebook_client_secret', $nextFStored, $now);
    $_SESSION['admin_message'] = 'Social login settings saved. OAuth secrets are stored encrypted at rest.';
    header('Location: ' . $adminBaseUrl . '/site?sub=social-login');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-site-access') {
    $enabled = !empty($_POST['staging_gate_enabled']);
    $maintenance = !empty($_POST['maintenance_mode_enabled']);
    $timeout = (int) ($_POST['session_timeout_minutes'] ?? 60);
    if ($timeout < 1) $timeout = 60;
    if ($timeout > 1440) $timeout = 1440;
    $now = iso_utc();
    $store->upsertSiteSetting('staging_gate_enabled', $enabled ? '1' : '0', $now);
    $maintFile = $dataDir . DIRECTORY_SEPARATOR . 'maintenance.on';
    if ($maintenance) {
        @file_put_contents($maintFile, '');
    } else {
        @unlink($maintFile);
    }
    $store->upsertSiteSetting('session_timeout_minutes', (string) $timeout, $now);
    $_SESSION['admin_message'] = 'Site access settings saved.';
    header('Location: ' . $adminBaseUrl . '/site');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'purge-expired-sessions') {
    require_once __DIR__ . '/session_handler.php';
    $deleted = bsafe_session_gc_proactive($store, $dataDir, true);
    $_SESSION['admin_message'] = 'Purged ' . $deleted . ' expired session(s).';
    header('Location: ' . $adminBaseUrl . '/site?sub=site-access');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'purge-all-sessions') {
    if (empty($_POST['confirm_purge_all_sessions'])) {
        $_SESSION['admin_message'] = 'Confirm the checkbox to purge all sessions.';
        header('Location: ' . $adminBaseUrl . '/site?sub=site-access');
        exit;
    }
    require_once __DIR__ . '/session_handler.php';
    require_once __DIR__ . '/admin_session.php';
    bsafe_session_purge_all($store, $dataDir);
    bsafe_admin_clear_session();
    $basePath = $GLOBALS['basePath'] ?? '';
    $adminTarget = ($basePath !== '' ? $basePath : '') . '/admin';
    $loginUrl = ($basePath !== '' ? $basePath : '') . '/login?redirect=' . rawurlencode($adminTarget) . '&reason=session_expired';
    header('Location: ' . $loginUrl);
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'test-smtp') {
    @set_time_limit(20);
    @ini_set('default_socket_timeout', '10');
    if (function_exists('opcache_reset')) { @opcache_reset(); }
    while (ob_get_level()) @ob_end_clean();
    header('Content-Type: application/json; charset=utf-8');
    $GLOBALS['_bsafe_smtp_test_started'] = true;
    register_shutdown_function(function () {
        if (!empty($GLOBALS['_bsafe_smtp_test_started']) && !isset($GLOBALS['_bsafe_smtp_test_done'])) {
            echo json_encode(['ok' => false, 'message' => 'Connection timed out. The SMTP server may be unreachable or port 587 is blocked by the server firewall.']);
        }
    });
    try {
        require_once __DIR__ . '/../includes/email.php';
        $host = trim((string) ($_POST['smtp_host'] ?? ''));
        $port = max(1, min(65535, (int) ($_POST['smtp_port'] ?? 587)));
        $encryption = (string) ($_POST['smtp_encryption'] ?? 'starttls');
        if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
        $user = trim((string) ($_POST['smtp_user'] ?? ''));
        $pass = (string) ($_POST['smtp_pass'] ?? '');
        if ($pass === '' && $user !== '') {
            $pass = (string) ($store->getSiteSetting('smtp_pass') ?? '');
        }
        $from = trim((string) ($_POST['smtp_from'] ?? ''));
        $emailCfg = array_merge($cfg ?? [], ['smtp_encryption' => $encryption, 'smtp_ssl_verify' => false]);
        $result = bsafe_smtp_test_connection($host, $port, $encryption, $user, $pass, $from, $emailCfg);
        $GLOBALS['_bsafe_smtp_test_done'] = true;
        echo json_encode($result);
    } catch (Throwable $e) {
        $GLOBALS['_bsafe_smtp_test_done'] = true;
        error_log('[BSAFE] test-smtp error: ' . $e->getMessage());
        echo json_encode(['ok' => false, 'message' => 'SMTP connection test failed. Check server logs for details.']);
    }
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'send-test-email') {
    require_once __DIR__ . '/validation.php';
    require_once __DIR__ . '/../includes/email.php';
    require_once __DIR__ . '/email_config.php';
    $testTo = validation_email($_POST['smtp_test_to'] ?? null);
    if ($testTo === null) {
        header('Content-Type: application/json; charset=utf-8');
        echo json_encode(['ok' => false, 'message' => 'Enter a valid email in "Test email to". Use a different address than From (many providers filter self-sent emails).']);
        exit;
    }
    $emailCfg = get_email_cfg($store, $cfg ?? []);
    $host = bsafe_clean_header_text($_POST['smtp_host'] ?? '', 255);
    $port = max(1, min(65535, (int) ($_POST['smtp_port'] ?? 587)));
    $encryption = (string) ($_POST['smtp_encryption'] ?? 'starttls');
    if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
    $user = bsafe_clean_header_text($_POST['smtp_user'] ?? '', 255);
    $passFromForm = (string) ($_POST['smtp_pass'] ?? '');
    $from = bsafe_clean_header_text($_POST['smtp_from'] ?? '', 255);
    if ($host !== '') $emailCfg['smtp_host'] = $host;
    if ($port > 0) $emailCfg['smtp_port'] = $port;
    $emailCfg['smtp_encryption'] = $encryption;
    if ($user !== '') $emailCfg['smtp_user'] = $user;
    if ($passFromForm !== '') $emailCfg['smtp_pass'] = $passFromForm;
    if ($from !== '') $emailCfg['smtp_from'] = $from;
    if ($passFromForm !== '') {
        $now = iso_utc();
        $store->upsertSiteSetting('smtp_host', $host, $now);
        $store->upsertSiteSetting('smtp_port', (string) $port, $now);
        $store->upsertSiteSetting('smtp_encryption', $encryption, $now);
        $store->upsertSiteSetting('smtp_user', $user, $now);
        $store->upsertSiteSetting('smtp_pass', $passFromForm, $now);
        $store->upsertSiteSetting('smtp_from', $from, $now);
    }
    if (trim((string) ($emailCfg['smtp_host'] ?? '')) === '' || trim((string) ($emailCfg['smtp_user'] ?? '')) === '' || trim((string) ($emailCfg['smtp_from'] ?? '')) === '') {
        header('Content-Type: application/json; charset=utf-8');
        echo json_encode(['ok' => false, 'message' => 'Fill in SMTP host, username, and From address (and password).']);
        exit;
    }
    if (($emailCfg['smtp_pass'] ?? '') === '') {
        header('Content-Type: application/json; charset=utf-8');
        echo json_encode(['ok' => false, 'message' => 'Enter SMTP password in the form and send test again. Signup uses the saved password; saving it now will fix signup.']);
        exit;
    }
    header('Content-Type: application/json; charset=utf-8');
    try {
        bsafe_send_email($testTo, 'signup', '123456', $emailCfg);
        $note = ' If it does not arrive, check spam.';
        if ($passFromForm !== '') {
            $note .= ' SMTP settings (including password) were saved so signup will work.';
        }
        echo json_encode(['ok' => true, 'message' => 'Test email sent to ' . $testTo . '.' . $note]);
    } catch (Throwable $e) {
        error_log('[BSAFE] send-test-email failed: ' . $e->getMessage());
        echo json_encode(['ok' => false, 'message' => 'Failed to send test email. Check server logs for details.']);
    }
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'send-analytics-report') {
    require_once __DIR__ . '/validation.php';
    require_once __DIR__ . '/email_config.php';
    require_once __DIR__ . '/../includes/email.php';
    $reportTo = validation_email($_POST['report_email'] ?? null);
    if ($reportTo === null) {
        $_SESSION['admin_message'] = 'Enter a valid email address for the report.';
        header('Location: ' . $adminBaseUrl . '/analytics');
        exit;
    }
    $daysRaw = (string) ($_POST['report_range_days'] ?? '30');
    $days = in_array($daysRaw, ['7', '30', '90'], true) ? (int) $daysRaw : 30;
    $hoursBack = min(2160, max(24, $days * 24));
    $summary = $store->getActivitySummary($hoursBack);
    $errRes = $store->listActivityLog(['eventType' => 'error', 'limit' => 25, 'offset' => 0]);
    $atkRes = $store->listActivityLog(['eventType' => 'attack', 'limit' => 20, 'offset' => 0]);
    $errRows = $errRes['rows'] ?? [];
    $atkRows = $atkRes['rows'] ?? [];
    $emailCfg = get_email_cfg($store, $cfg ?? []);
    $smtpHost = trim((string) ($emailCfg['smtp_host'] ?? ''));
    $smtpPort = (int) ($emailCfg['smtp_port'] ?? 587);
    $smtpUser = trim((string) ($emailCfg['smtp_user'] ?? ''));
    $smtpPass = (string) ($emailCfg['smtp_pass'] ?? '');
    $smtpFrom = trim((string) ($emailCfg['smtp_from'] ?? ''));
    if ($smtpHost === '' || $smtpUser === '' || $smtpFrom === '' || $smtpPass === '') {
        $_SESSION['admin_message'] = 'Configure SMTP in Admin > Email before sending activity reports.';
        header('Location: ' . $adminBaseUrl . '/analytics');
        exit;
    }
    $siteName = (string) ($emailCfg['site_name'] ?? 'BSAFE');
    $req = (int) ($summary['requests'] ?? 0);
    $atk = (int) ($summary['attacks'] ?? 0);
    $dwn = (int) ($summary['downloads'] ?? 0);
    $err = (int) ($summary['errors'] ?? 0);
    $subject = $siteName . ' - Activity summary (last ' . $days . ' days)';
    $lines = [
        'BSAFE licensing portal activity (hourly rollups).',
        '',
        'Period: last ' . $days . ' days (UTC window).',
        'Page views (GET HTML portal pages): ' . $req,
        'Blocked attempts / attacks: ' . $atk,
        'Downloads: ' . $dwn,
        'Logged errors: ' . $err,
        '',
        'Recent errors (up to 25, newest first):',
    ];
    if ($errRows === []) {
        $lines[] = '  (none)';
    } else {
        foreach ($errRows as $row) {
            $lines[] = '  ' . ($row['createdAt'] ?? '') . '  ' . ($row['ip'] ?? '') . '  ' . ($row['path'] ?? '');
        }
    }
    $lines[] = '';
    $lines[] = 'Recent blocked attempts (up to 20, newest first):';
    if ($atkRows === []) {
        $lines[] = '  (none)';
    } else {
        foreach ($atkRows as $row) {
            $lines[] = '  ' . ($row['createdAt'] ?? '') . '  ' . ($row['ip'] ?? '') . '  ' . ($row['path'] ?? '');
        }
    }
    $lines[] = '';
    $lines[] = 'For the full event log, open Admin > Logs in the licensing portal.';
    $text = implode("\n", $lines);
    $esc = static function (string $s): string {
        return htmlspecialchars($s, ENT_QUOTES, 'UTF-8');
    };
    $htmlTable = static function (array $rows) use ($esc): string {
        if ($rows === []) {
            return '<p style="color:#6b7280">(none)</p>';
        }
        $h = '<table style="border-collapse:collapse;width:100%;font-size:.85rem">';
        foreach ($rows as $row) {
            $h .= '<tr><td style="padding:.2rem .5rem 0 0;vertical-align:top;color:#9ca3af;white-space:nowrap">' . $esc((string) ($row['createdAt'] ?? '')) . '</td>'
                . '<td style="padding:.2rem .5rem 0 0;vertical-align:top">' . $esc((string) ($row['ip'] ?? '')) . '</td>'
                . '<td style="padding:.2rem 0 0;vertical-align:top;word-break:break-all"><code>' . $esc((string) ($row['path'] ?? '')) . '</code></td></tr>';
        }
        $h .= '</table>';
        return $h;
    };
    $html = '<div style="font-family:sans-serif;max-width:640px;margin:0 auto;padding:2rem">'
        . '<h2 style="margin-top:0">' . $esc($siteName) . ' activity</h2>'
        . '<p style="color:#4b5563">Hourly rollups for the last ' . $days . ' days (UTC). Page views count GET requests that render the portal HTML layout.</p>'
        . '<table style="border-collapse:collapse;font-size:.95rem;margin:1rem 0">'
        . '<tr><td style="padding:.25rem 1rem .25rem 0"><strong>Page views</strong></td><td>' . $req . '</td></tr>'
        . '<tr><td style="padding:.25rem 1rem .25rem 0"><strong>Blocked attempts</strong></td><td>' . $atk . '</td></tr>'
        . '<tr><td style="padding:.25rem 1rem .25rem 0"><strong>Downloads</strong></td><td>' . $dwn . '</td></tr>'
        . '<tr><td style="padding:.25rem 1rem .25rem 0"><strong>Logged errors</strong></td><td>' . $err . '</td></tr>'
        . '</table>'
        . '<h3 style="font-size:1rem;margin:1.25rem 0 .5rem">Recent errors</h3>' . $htmlTable($errRows)
        . '<h3 style="font-size:1rem;margin:1.25rem 0 .5rem">Recent blocked attempts</h3>' . $htmlTable($atkRows)
        . '<p style="color:#6b7280;font-size:.9rem;margin-top:1.5rem">Open Admin &gt; Logs for the full event log.</p>'
        . '</div>';
    try {
        $sent = bsafe_smtp_send($smtpHost, $smtpPort, $smtpUser, $smtpPass, $smtpFrom, $reportTo, $subject, $text, $html, $emailCfg);
    } catch (Throwable $e) {
        error_log('[BSAFE] send-analytics-report failed: ' . $e->getMessage());
        $sent = false;
    }
    $_SESSION['admin_message'] = $sent
        ? ('Activity report sent to ' . $reportTo . '.')
        : 'Failed to send report. Check SMTP settings and server logs.';
    header('Location: ' . $adminBaseUrl . '/analytics');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-smtp') {
    $now = iso_utc();
    $host = bsafe_clean_header_text($_POST['smtp_host'] ?? '', 255);
    $port = max(1, min(65535, (int) ($_POST['smtp_port'] ?? 587)));
    $encryption = (string) ($_POST['smtp_encryption'] ?? 'starttls');
    if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
    $user = bsafe_clean_header_text($_POST['smtp_user'] ?? '', 255);
    $pass = (string) ($_POST['smtp_pass'] ?? '');
    $from = bsafe_clean_header_text($_POST['smtp_from'] ?? '', 255);
    $store->upsertSiteSetting('smtp_host', $host, $now);
    $store->upsertSiteSetting('smtp_port', (string) $port, $now);
    $store->upsertSiteSetting('smtp_encryption', $encryption, $now);
    $store->upsertSiteSetting('smtp_user', $user, $now);
    $store->upsertSiteSetting('smtp_from', $from, $now);
    if ($pass !== '') $store->upsertSiteSetting('smtp_pass', $pass, $now);
    $_SESSION['admin_message'] = 'SMTP settings saved.';
    header('Location: ' . $adminBaseUrl . '/email');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-email-templates') {
    $now = iso_utc();
    $templates = [];
    $pairs = [
        'signup' => ['et_signup_subject', 'et_signup_body'],
        'login_mfa' => ['et_mfa_subject', 'et_mfa_body'],
        'password_reset' => ['et_reset_subject', 'et_reset_body'],
    ];
    foreach ($pairs as $purpose => $keys) {
        $subjKey = $keys[0];
        $bodyKey = $keys[1];
        // Subject must NEVER contain CR/LF or it can be used to inject extra
        // headers (Bcc:, From: spoofing). Body intentionally allows newlines
        // because templates are multi-line, but strip other control chars
        // (NUL, etc.) to keep the rendered email well-formed.
        $subj = bsafe_clean_header_text($_POST[$subjKey] ?? '', 200);
        $rawBody = (string) ($_POST[$bodyKey] ?? '');
        $rawBody = preg_replace('/[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]/u', '', $rawBody);
        $body = substr(trim((string) $rawBody), 0, 4000);
        if ($subj !== '' || $body !== '') {
            $templates[$purpose] = [];
            if ($subj !== '') $templates[$purpose]['subject'] = $subj;
            if ($body !== '') $templates[$purpose]['body_text'] = $body;
        }
    }
    $store->upsertSiteSetting('email_templates', json_encode($templates), $now);
    $_SESSION['admin_message'] = 'Email templates saved.';
    header('Location: ' . $adminBaseUrl . '/email');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-log-settings') {
    $now = iso_utc();
    $emails = substr(trim((string) ($_POST['log_notify_emails'] ?? '')), 0, 500);
    $attacks = max(1, min(10000, (int) ($_POST['log_notify_attacks'] ?? 50)));
    $errors = max(1, min(1000, (int) ($_POST['log_notify_errors'] ?? 10)));
    $store->upsertSiteSetting('log_notify_emails', $emails, $now);
    $store->upsertSiteSetting('log_notify_attacks_per_hour', (string) $attacks, $now);
    $store->upsertSiteSetting('log_notify_errors_per_hour', (string) $errors, $now);
    $_SESSION['admin_message'] = 'Alert settings saved.';
    header('Location: ' . $adminBaseUrl . '/email');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'export-activity-csv') {
    $result = $store->listActivityLog(['limit' => 10000, 'offset' => 0]);
    $rows = $result['rows'] ?? [];
    while (ob_get_level()) {
        ob_end_clean();
    }
    header('Content-Type: text/csv; charset=utf-8');
    header('Content-Disposition: attachment; filename="bsafe-activity-log.csv"');
    echo "\xEF\xBB\xBF";
    $out = fopen('php://output', 'w');
    fputcsv($out, ['id', 'createdAt', 'eventType', 'ip', 'path', 'detail']);
    foreach ($rows as $row) {
        fputcsv($out, [
            (string) ($row['id'] ?? ''),
            (string) ($row['createdAt'] ?? ''),
            (string) ($row['eventType'] ?? ''),
            (string) ($row['ip'] ?? ''),
            (string) ($row['path'] ?? ''),
            (string) ($row['detail'] ?? ''),
        ]);
    }
    fclose($out);
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'export-security-audit-csv') {
    $raw = $store->listSecurityAuditEvents(10000);
    while (ob_get_level()) {
        ob_end_clean();
    }
    header('Content-Type: text/csv; charset=utf-8');
    header('Content-Disposition: attachment; filename="bsafe-security-audit.csv"');
    echo "\xEF\xBB\xBF";
    $out = fopen('php://output', 'w');
    fputcsv($out, ['id', 'createdAt', 'eventType', 'detail']);
    foreach ($raw as $r) {
        fputcsv($out, [
            (string) ($r['id'] ?? ''),
            (string) ($r['createdAt'] ?? ''),
            (string) ($r['eventType'] ?? ''),
            (string) ($r['detail'] ?? ''),
        ]);
    }
    fclose($out);
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'purge-old-logs') {
    $days = max(1, min(3650, (int) ($_POST['purge_days'] ?? 90)));
    if (($_POST['purge_confirm'] ?? '') !== '1') {
        $_SESSION['admin_message'] = 'Check the confirmation box to purge old log rows.';
        header('Location: ' . $adminBaseUrl . '/logs');
        exit;
    }
    $cut = gmdate('Y-m-d\TH:i:s\Z', time() - $days * 86400);
    $nAct = $store->deleteActivityLogOlderThan($cut);
    $nAud = $store->deleteSecurityAuditOlderThan($cut);
    try {
        $store->addAuditEvent('admin.logs_purge', json_encode([
            'days' => $days,
            'cutoff' => $cut,
            'activityRemoved' => $nAct,
            'securityAuditRemoved' => $nAud,
            'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
        ]), iso_utc());
    } catch (Throwable $e) {
    }
    $_SESSION['admin_message'] = 'Purged ' . $nAct . ' activity log row(s) and ' . $nAud . ' security audit row(s) older than ' . $days . ' days (cutoff ' . $cut . ').';
    header('Location: ' . $adminBaseUrl . '/logs');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-license-settings') {
    $h = (int)($_POST['check_interval_hours'] ?? 24);
    if ($h < 1) $h = 24;
    if ($h > 168) $h = 168;
    $now = iso_utc();
    $store->upsertSiteSetting('check_interval_hours', (string)$h, $now);
    $_SESSION['admin_message'] = 'License settings saved.';
    header('Location: ' . $adminBaseUrl . '/licenses');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'post-maintenance-alert') {
    $title = substr(trim((string) ($_POST['alert_title'] ?? '')), 0, 200);
    $message = substr(trim((string) ($_POST['alert_message'] ?? '')), 0, 2000);
    $severity = strtolower(trim((string) ($_POST['alert_severity'] ?? 'info')));
    if (!in_array($severity, ['info', 'warning', 'error', 'critical'], true)) $severity = 'info';
    $expiresAt = trim((string) ($_POST['alert_expires'] ?? ''));
    $expiresAt = $expiresAt !== '' ? $expiresAt : null;
    if ($title !== '') {
        $id = 'alt-' . bin2hex(random_bytes(16));
        $now = iso_utc();
        $store->createAlert($id, null, 'site', 'maintenance', $severity, $title, $message, '{}', $now, $expiresAt);
        $_SESSION['admin_message'] = 'Maintenance alert posted.';
    } else {
        $_SESSION['admin_message'] = 'Title is required for maintenance alert.';
    }
    header('Location: ' . $adminBaseUrl . '/site');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'unblock-rate-limit') {
    require_once __DIR__ . '/validation.php';
    require_once __DIR__ . '/rate_limit_unblock.php';
    $unblockType = strtolower(trim((string) ($_POST['unblock_type'] ?? '')));
    $unblockValue = trim((string) ($_POST['unblock_value'] ?? ''));
    $redirectSection = ($_POST['redirect_section'] ?? '') === 'intrusion' ? 'intrusion' : (($_POST['redirect_section'] ?? '') === 'users' ? 'users' : 'site');
    $count = 0;
    $unblockEmail = validation_email($unblockValue);
    if ($unblockType === 'email' && $unblockEmail !== null) {
        $count = rate_limit_unblock_by_email($dataDir, $store, $unblockEmail);
    } elseif ($unblockType === 'ip' && $unblockValue !== '' && strlen($unblockValue) <= 45 && !preg_match('/[\s\r\n]/', $unblockValue)) {
        $count = rate_limit_unblock_by_ip($dataDir, $unblockValue);
        require_once __DIR__ . '/blocklist.php';
        blocklist_warning_clear_ip($dataDir, $unblockValue);
    } else {
        $_SESSION['admin_message'] = 'Invalid type or value. Use email or IP address.';
        header('Location: ' . $adminBaseUrl . '/' . $redirectSection);
        exit;
    }
    $_SESSION['admin_message'] = $count > 0
        ? 'Cleared ' . $count . ' rate limit(s) for ' . ($unblockEmail ?? $unblockValue) . '.'
        : 'No rate limits found for ' . ($unblockEmail ?? $unblockValue) . '. If the user cannot log in, set Account status to Active and Save.';
    header('Location: ' . $adminBaseUrl . '/' . $redirectSection);
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'add-block') {
    require_once __DIR__ . '/validation.php';
    require_once __DIR__ . '/blocklist.php';
    $blockType = strtolower(trim((string) ($_POST['block_type'] ?? '')));
    $blockValue = trim((string) ($_POST['block_value'] ?? ''));
    $reason = substr(trim((string) ($_POST['block_reason'] ?? '')), 0, 200);
    $duration = trim((string) ($_POST['block_duration'] ?? ''));
    $durationSeconds = 0;
    if ($duration === '15min') $durationSeconds = 900;
    elseif ($duration === '1h') $durationSeconds = 3600;
    elseif ($duration === '24h') $durationSeconds = 86400;
    elseif ($duration === '7d') $durationSeconds = 604800;
    $blockEmail = validation_email($blockValue);
    if ($blockType === 'ip' && $blockValue !== '' && strlen($blockValue) <= 45 && !preg_match('/[\s\r\n]/', $blockValue)) {
        blocklist_add_ip($dataDir, $blockValue, $reason ?: 'Manual block', $durationSeconds);
        $_SESSION['admin_message'] = 'IP ' . htmlspecialchars($blockValue) . ' added to blocklist.';
    } elseif ($blockType === 'email' && $blockEmail !== null) {
        blocklist_add_email($dataDir, $blockEmail, $reason ?: 'Manual block', $durationSeconds);
        $_SESSION['admin_message'] = 'Email ' . htmlspecialchars($blockEmail) . ' added to blocklist.';
    } else {
        $_SESSION['admin_message'] = 'Invalid type or value. Use a valid IP or email.';
    }
    header('Location: ' . $adminBaseUrl . '/intrusion');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'clear-block-warning') {
    require_once __DIR__ . '/blocklist.php';
    $ip = trim((string) ($_POST['warning_ip'] ?? ''));
    if ($ip !== '' && strlen($ip) <= 45 && !preg_match('/[\s\r\n]/', $ip)) {
        blocklist_warning_clear_ip($dataDir, $ip);
        $_SESSION['admin_message'] = 'Warning cleared for ' . htmlspecialchars($ip) . '.';
    }
    header('Location: ' . $adminBaseUrl . '/intrusion');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'remove-block') {
    require_once __DIR__ . '/validation.php';
    require_once __DIR__ . '/blocklist.php';
    $blockType = strtolower(trim((string) ($_POST['block_type'] ?? '')));
    $blockValue = trim((string) ($_POST['block_value'] ?? ''));
    $removed = false;
    $blockEmail = validation_email($blockValue);
    if ($blockType === 'ip' && $blockValue !== '') {
        $removed = blocklist_remove_ip($dataDir, $blockValue);
        if ($removed) blocklist_warning_clear_ip($dataDir, $blockValue);
    } elseif ($blockType === 'email' && $blockEmail !== null) {
        $removed = blocklist_remove_email($dataDir, $blockEmail);
    }
    $_SESSION['admin_message'] = $removed ? 'Block removed.' : 'Block not found or already expired.';
    header('Location: ' . $adminBaseUrl . '/intrusion');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-rate-limit-settings') {
    require_once __DIR__ . '/rate_limit_unblock.php';
    $now = iso_utc();
    $warningResetHours = isset($_POST['block_warning_reset_hours']) ? max(1, min(168, (int) $_POST['block_warning_reset_hours'])) : null;
    if ($warningResetHours !== null) {
        $store->upsertSiteSetting('block_warning_reset_hours', (string) $warningResetHours, $now);
    }
    $keys = ['login_ip', 'login_email', 'admin_access_ip', 'unsafe_url', 'pw_reset_ip', 'pw_reset_email', 'signup_ip', 'signup_email', 'support_ip', 'support_user', 'checkout', 'reseller_apply', 'nonprofit_apply', 'account_pw_change'];
    foreach ($keys as $k) {
        $max = isset($_POST["rate_limit_{$k}_max"]) ? max(0, min(1000, (int) $_POST["rate_limit_{$k}_max"])) : null;
        $window = null;
        if (!empty($_POST["rate_limit_{$k}_forever"])) {
            $window = 999999999;
        } elseif (isset($_POST["rate_limit_{$k}_val"]) && isset($_POST["rate_limit_{$k}_unit"])) {
            $window = rate_limit_display_to_seconds((int) $_POST["rate_limit_{$k}_val"], (string) $_POST["rate_limit_{$k}_unit"]);
        }
        if ($max !== null) $store->upsertSiteSetting("rate_limit_{$k}_max", (string) $max, $now);
        if ($window !== null) $store->upsertSiteSetting("rate_limit_{$k}_window", (string) $window, $now);
    }
    $_SESSION['admin_message'] = 'Rate limit settings saved.';
    header('Location: ' . $adminBaseUrl . '/intrusion');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-billing-secret') {
    $secretField = trim((string) ($_POST['secret_field'] ?? ''));
    $allowed = ['stripe_secret_key', 'stripe_webhook_secret', 'paypal_client_secret'];
    if (in_array($secretField, $allowed, true)) {
        $value = trim((string) ($_POST[$secretField] ?? ''));
        if ($value !== '') {
            $store->upsertSiteSetting($secretField, $value, iso_utc());
            $_SESSION['admin_message'] = 'Secret updated.';
        } else {
            $_SESSION['admin_message'] = 'Enter a value to update. Leave blank to keep current.';
        }
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-billing') {
    $now = iso_utc();
    $siteUrl = trim((string) ($_POST['site_url'] ?? ''));
    $stripeSecret = trim((string) ($_POST['stripe_secret_key'] ?? ''));
    $stripeWebhook = trim((string) ($_POST['stripe_webhook_secret'] ?? ''));
    $stripeLogoUrl = trim((string) ($_POST['stripe_logo_url'] ?? ''));
    $stripeDisplayName = trim((string) ($_POST['stripe_display_name'] ?? ''));
    $stripeBgColor = preg_match('/^#[0-9a-fA-F]{6}$/', trim((string) ($_POST['stripe_background_color'] ?? ''))) ? trim($_POST['stripe_background_color']) : '#0b0f19';
    $stripeBtnColor = preg_match('/^#[0-9a-fA-F]{6}$/', trim((string) ($_POST['stripe_button_color'] ?? ''))) ? trim($_POST['stripe_button_color']) : '#2563eb';
    $stripeFont = in_array(trim((string) ($_POST['stripe_font_family'] ?? '')), ['source_sans_pro', 'open_sans', 'roboto', 'raleway', 'nunito', 'pt_sans', 'roboto_slab'], true) ? trim($_POST['stripe_font_family']) : 'source_sans_pro';
    $stripeBorder = in_array(trim((string) ($_POST['stripe_border_style'] ?? '')), ['rounded', 'sharp'], true) ? trim($_POST['stripe_border_style']) : 'rounded';
    $paypalBrandName = substr(trim((string) ($_POST['paypal_brand_name'] ?? '')), 0, 127);
    $paypalClientId = trim((string) ($_POST['paypal_client_id'] ?? ''));
    $paypalSecret = trim((string) ($_POST['paypal_client_secret'] ?? ''));
    $paypalMode = in_array($_POST['paypal_mode'] ?? '', ['sandbox', 'live'], true) ? $_POST['paypal_mode'] : 'sandbox';
    $stripePriceMapRaw = trim((string) ($_POST['stripe_price_map'] ?? ''));
    if ($stripePriceMapRaw !== '') {
        $decoded = json_decode($stripePriceMapRaw, true);
        if (json_last_error() !== JSON_ERROR_NONE) {
            $_SESSION['admin_message'] = 'Stripe price map: invalid JSON. Fix or clear the field.';
            header('Location: ' . $adminBaseUrl . '/products?sub=billing');
            exit;
        }
        if (!is_array($decoded)) {
            $_SESSION['admin_message'] = 'Stripe price map: must be a JSON object (e.g. {"home":{"subscription":"price_..."}}).';
            header('Location: ' . $adminBaseUrl . '/products?sub=billing');
            exit;
        }
        // Reject JSON arrays like [{"subscription":"price_..."}] (PHP gives 0,1,... keys).
        if (count($decoded) > 0 && array_keys($decoded) === range(0, count($decoded) - 1)) {
            $_SESSION['admin_message'] = 'Stripe price map: must be an object keyed by plan id, not a JSON array.';
            header('Location: ' . $adminBaseUrl . '/products?sub=billing');
            exit;
        }
        foreach ($decoded as $planKey => $row) {
            if (!is_string($planKey) || !preg_match('/^[a-z0-9_]{1,64}$/', $planKey)) {
                $_SESSION['admin_message'] = 'Stripe price map: invalid plan key. Use ids like home, small_business, enterprise.';
                header('Location: ' . $adminBaseUrl . '/products?sub=billing');
                exit;
            }
            if (!is_array($row)) {
                $_SESSION['admin_message'] = 'Stripe price map: each plan must be an object with optional subscription and perpetual price ids.';
                header('Location: ' . $adminBaseUrl . '/products?sub=billing');
                exit;
            }
            foreach (['subscription', 'perpetual'] as $pt) {
                if (!array_key_exists($pt, $row)) {
                    continue;
                }
                $pid = trim((string) $row[$pt]);
                if ($pid === '') {
                    continue;
                }
                if (!preg_match('/^price_[a-zA-Z0-9]+$/', $pid)) {
                    $_SESSION['admin_message'] = 'Stripe price map: ' . $planKey . '.' . $pt . ' must be empty or a Stripe Price id (price_...).';
                    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
                    exit;
                }
            }
        }
        $stripePriceMapRaw = json_encode($decoded, JSON_UNESCAPED_SLASHES);
    }
    $store->upsertSiteSetting('site_url', $siteUrl, $now);
    $store->upsertSiteSetting('paypal_client_id', $paypalClientId, $now);
    $store->upsertSiteSetting('paypal_mode', $paypalMode, $now);
    $store->upsertSiteSetting('stripe_logo_url', $stripeLogoUrl, $now);
    $store->upsertSiteSetting('stripe_display_name', $stripeDisplayName, $now);
    $store->upsertSiteSetting('stripe_background_color', $stripeBgColor, $now);
    $store->upsertSiteSetting('stripe_button_color', $stripeBtnColor, $now);
    $store->upsertSiteSetting('stripe_font_family', $stripeFont, $now);
    $store->upsertSiteSetting('stripe_border_style', $stripeBorder, $now);
    $store->upsertSiteSetting('paypal_brand_name', $paypalBrandName, $now);
    $store->upsertSiteSetting('stripe_price_map', $stripePriceMapRaw, $now);
    if ($stripeSecret !== '') $store->upsertSiteSetting('stripe_secret_key', $stripeSecret, $now);
    if ($stripeWebhook !== '') $store->upsertSiteSetting('stripe_webhook_secret', $stripeWebhook, $now);
    if ($paypalSecret !== '') $store->upsertSiteSetting('paypal_client_secret', $paypalSecret, $now);
    $message = 'Billing settings saved.';
    $_SESSION['admin_message'] = $message;
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-catalog-fetch') {
    require_once __DIR__ . '/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    if (($billingCfg['stripe_secret_key'] ?? '') === '') {
        $_SESSION['admin_message'] = 'Configure your Stripe secret key first.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    try {
        $catalog = stripe_admin_fetch_catalog($billingCfg);
        $_SESSION['stripe_catalog_cache'] = ['at' => time(), 'products' => $catalog];
        $_SESSION['admin_message'] = 'Loaded ' . count($catalog) . ' Stripe product(s). Use the map below to connect prices to store plans.';
    } catch (Throwable $e) {
        error_log('[BSAFE] stripe-catalog-fetch: ' . $e->getMessage());
        $_SESSION['admin_message'] = 'Stripe catalog failed: ' . $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-catalog-clear') {
    unset($_SESSION['stripe_catalog_cache']);
    $_SESSION['admin_message'] = 'Catalog cache cleared.';
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-save-price-map') {
    require_once __DIR__ . '/billing.php';
    $planIds = ['home', 'small_business', 'enterprise'];
    $existing = stripe_parse_price_map_json($store->getSiteSetting('stripe_price_map') ?: '');
    foreach ($planIds as $pid) {
        if (!isset($existing[$pid]) || !is_array($existing[$pid])) {
            $existing[$pid] = [];
        }
        $sub = trim((string) ($_POST['map_' . $pid . '_subscription'] ?? ''));
        $per = trim((string) ($_POST['map_' . $pid . '_perpetual'] ?? ''));
        if ($sub === '') {
            unset($existing[$pid]['subscription']);
        } else {
            if (!preg_match('/^price_[a-zA-Z0-9]+$/', $sub)) {
                $_SESSION['admin_message'] = 'Invalid subscription price id for ' . $pid . '.';
                header('Location: ' . $adminBaseUrl . '/products?sub=billing');
                exit;
            }
            $existing[$pid]['subscription'] = $sub;
        }
        if ($per === '') {
            unset($existing[$pid]['perpetual']);
        } else {
            if (!preg_match('/^price_[a-zA-Z0-9]+$/', $per)) {
                $_SESSION['admin_message'] = 'Invalid perpetual price id for ' . $pid . '.';
                header('Location: ' . $adminBaseUrl . '/products?sub=billing');
                exit;
            }
            $existing[$pid]['perpetual'] = $per;
        }
        if ($existing[$pid] === []) {
            unset($existing[$pid]);
        }
    }
    $store->upsertSiteSetting('stripe_price_map', json_encode($existing, JSON_UNESCAPED_SLASHES), iso_utc());
    $_SESSION['admin_message'] = 'Stripe price map saved. It stays in sync with Products and pricing cents when amounts match (see billing docs).';
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-create-product') {
    require_once __DIR__ . '/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    if (($billingCfg['stripe_secret_key'] ?? '') === '') {
        $_SESSION['admin_message'] = 'Stripe not configured.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    $name = trim((string) ($_POST['new_product_name'] ?? ''));
    $desc = trim((string) ($_POST['new_product_description'] ?? ''));
    $planMeta = trim((string) ($_POST['new_product_plan_id'] ?? ''));
    if ($name === '') {
        $_SESSION['admin_message'] = 'Product name is required.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    $metadata = [];
    if ($planMeta !== '' && in_array($planMeta, ['home', 'small_business', 'enterprise'], true)) {
        $metadata['bsafe_plan_id'] = $planMeta;
    }
    try {
        stripe_create_product_api($billingCfg, $name, $desc, $metadata);
        $_SESSION['admin_message'] = 'Stripe product created. Load catalog again to see it.';
    } catch (Throwable $e) {
        error_log('[BSAFE] stripe-create-product: ' . $e->getMessage());
        $_SESSION['admin_message'] = 'Create product failed: ' . $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-create-price') {
    require_once __DIR__ . '/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    if (($billingCfg['stripe_secret_key'] ?? '') === '') {
        $_SESSION['admin_message'] = 'Stripe not configured.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    $prodId = trim((string) ($_POST['stripe_price_product_id'] ?? ''));
    $kind = trim((string) ($_POST['stripe_price_kind'] ?? 'subscription'));
    $cents = isset($_POST['stripe_price_unit_cents']) ? (int) $_POST['stripe_price_unit_cents'] : 0;
    if (!preg_match('/^prod_[a-zA-Z0-9]+$/', $prodId)) {
        $_SESSION['admin_message'] = 'Enter a valid Stripe product id (prod_...).';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    try {
        if ($kind === 'one_time') {
            stripe_create_onetime_price($billingCfg, $prodId, max(1, $cents));
            $_SESSION['admin_message'] = 'Created one-time (perpetual) price in Stripe.';
        } else {
            stripe_create_recurring_price($billingCfg, $prodId, max(1, $cents));
            $_SESSION['admin_message'] = 'Created monthly recurring subscription price in Stripe.';
        }
    } catch (Throwable $e) {
        error_log('[BSAFE] stripe-create-price: ' . $e->getMessage());
        $_SESSION['admin_message'] = 'Create price failed: ' . $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-archive-price') {
    require_once __DIR__ . '/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    $priceId = trim((string) ($_POST['stripe_archive_price_id'] ?? ''));
    if (!preg_match('/^price_[a-zA-Z0-9]+$/', $priceId)) {
        $_SESSION['admin_message'] = 'Invalid price id.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    try {
        stripe_set_price_active($billingCfg, $priceId, false);
        $_SESSION['admin_message'] = 'Price archived (deactivated) in Stripe. Existing subscriptions keep their price.';
    } catch (Throwable $e) {
        error_log('[BSAFE] stripe-archive-price: ' . $e->getMessage());
        $_SESSION['admin_message'] = 'Archive price failed: ' . $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-archive-product') {
    require_once __DIR__ . '/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    $productId = trim((string) ($_POST['stripe_archive_product_id'] ?? ''));
    if (!preg_match('/^prod_[a-zA-Z0-9]+$/', $productId)) {
        $_SESSION['admin_message'] = 'Invalid product id.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    try {
        stripe_set_product_active($billingCfg, $productId, false);
        $_SESSION['admin_message'] = 'Product archived in Stripe.';
    } catch (Throwable $e) {
        error_log('[BSAFE] stripe-archive-product: ' . $e->getMessage());
        $_SESSION['admin_message'] = 'Archive product failed: ' . $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-rename-product') {
    require_once __DIR__ . '/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    $productId = trim((string) ($_POST['stripe_rename_product_id'] ?? ''));
    $newName = trim((string) ($_POST['stripe_rename_product_name'] ?? ''));
    if (!preg_match('/^prod_[a-zA-Z0-9]+$/', $productId) || $newName === '') {
        $_SESSION['admin_message'] = 'Valid product id and name required.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    try {
        stripe_update_product_name($billingCfg, $productId, $newName);
        $_SESSION['admin_message'] = 'Product name updated in Stripe.';
    } catch (Throwable $e) {
        error_log('[BSAFE] stripe-rename-product: ' . $e->getMessage());
        $_SESSION['admin_message'] = 'Rename failed: ' . $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'stripe-push-plans-to-stripe') {
    require_once __DIR__ . '/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    if (($billingCfg['stripe_secret_key'] ?? '') === '') {
        $_SESSION['admin_message'] = 'Stripe not configured.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    $selected = $_POST['push_plan'] ?? [];
    if (!is_array($selected)) {
        $selected = [];
    }
    $valid = ['home', 'small_business', 'enterprise'];
    $selected = array_values(array_intersect($valid, $selected));
    if ($selected === []) {
        $_SESSION['admin_message'] = 'Select at least one plan to push.';
        header('Location: ' . $adminBaseUrl . '/products?sub=billing');
        exit;
    }
    $productPricingRaw = $store->getSiteSetting('product_pricing') ?: '';
    $productPricing = [];
    if ($productPricingRaw !== '') {
        $d = json_decode($productPricingRaw, true);
        if (is_array($d)) {
            $productPricing = $d;
        }
    }
    $productPlans = [
        'home' => ['name' => 'Home', 'description' => 'Small setup. Full features.', 'priceCents' => 799, 'priceCentsPerpetual' => 48000],
        'small_business' => ['name' => 'Small Business', 'description' => 'Higher seat limits for growing teams.', 'priceCents' => 699, 'priceCentsPerpetual' => 42000],
        'enterprise' => ['name' => 'Enterprise', 'description' => 'High volume. Full features.', 'priceCents' => 599, 'priceCentsPerpetual' => 36000],
    ];
    foreach ($productPlans as $id => $defaults) {
        $ov = $productPricing[$id] ?? [];
        $productPlans[$id]['description'] = isset($ov['description']) && $ov['description'] !== '' ? (string) $ov['description'] : $defaults['description'];
        $productPlans[$id]['priceCents'] = isset($ov['priceCents']) && is_numeric($ov['priceCents']) ? (int) $ov['priceCents'] : $defaults['priceCents'];
        $productPlans[$id]['priceCentsPerpetual'] = isset($ov['priceCentsPerpetual']) && is_numeric($ov['priceCentsPerpetual']) ? (int) $ov['priceCentsPerpetual'] : $defaults['priceCentsPerpetual'];
    }
    $map = stripe_parse_price_map_json($store->getSiteSetting('stripe_price_map') ?: '');
    $now = iso_utc();
    try {
        foreach ($selected as $planId) {
            $info = $productPlans[$planId];
            $subCents = max(1, (int) $info['priceCents']);
            $permCents = max(1, (int) $info['priceCentsPerpetual']);
            $oldSub = stripe_lookup_price_id_from_map($map, $planId, 'subscription');
            $oldPerm = stripe_lookup_price_id_from_map($map, $planId, 'perpetual');
            foreach ([$oldSub, $oldPerm] as $op) {
                if ($op !== null && $op !== '') {
                    try {
                        stripe_set_price_active($billingCfg, $op, false);
                    } catch (Throwable $e) {
                        /* continue; old price may already be inactive */
                    }
                }
            }
            $prodId = stripe_find_product_id_by_plan_metadata($billingCfg, $planId);
            if ($prodId === null) {
                $prodId = stripe_create_product_api(
                    $billingCfg,
                    'BSAFE ' . $info['name'],
                    $info['description'],
                    ['bsafe_plan_id' => $planId]
                );
            }
            $newSub = stripe_create_recurring_price($billingCfg, $prodId, $subCents);
            $newPerm = stripe_create_onetime_price($billingCfg, $prodId, $permCents);
            if (!isset($map[$planId]) || !is_array($map[$planId])) {
                $map[$planId] = [];
            }
            $map[$planId]['subscription'] = $newSub;
            $map[$planId]['perpetual'] = $newPerm;
        }
        $store->upsertSiteSetting('stripe_price_map', json_encode($map, JSON_UNESCAPED_SLASHES), $now);
        $catalog = stripe_admin_fetch_catalog($billingCfg);
        $_SESSION['stripe_catalog_cache'] = ['at' => time(), 'products' => $catalog];
        $_SESSION['admin_message'] = 'Created or updated Stripe prices from portal pricing and refreshed the catalog. Previous mapped prices for selected plans were archived in Stripe.';
    } catch (Throwable $e) {
        error_log('[BSAFE] stripe-push-plans: ' . $e->getMessage());
        $_SESSION['admin_message'] = 'Push to Stripe failed: ' . $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/products?sub=billing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-store-offer-subscriptions') {
    $offer = !empty($_POST['store_offer_subscriptions']);
    $now = iso_utc();
    $store->upsertSiteSetting('store_offer_subscriptions', $offer ? '1' : '0', $now);
    $_SESSION['admin_message'] = $offer
        ? 'Public store will show monthly subscription and one-time purchase options.'
        : 'Public store shows one-time (perpetual) purchase only. Subscription prices remain in Admin for later use.';
    header('Location: ' . $adminBaseUrl . '/products?sub=pricing');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'save-product-pricing') {
    $planIds = ['home', 'small_business', 'enterprise'];
    $productPricing = [];
    foreach ($planIds as $planId) {
        $desc = trim((string) ($_POST["product_{$planId}_description"] ?? ''));
        $priceCents = isset($_POST["product_{$planId}_price_cents"]) && $_POST["product_{$planId}_price_cents"] !== '' ? (int) $_POST["product_{$planId}_price_cents"] : null;
        $pricePerpetual = isset($_POST["product_{$planId}_price_perpetual_cents"]) && $_POST["product_{$planId}_price_perpetual_cents"] !== '' ? (int) $_POST["product_{$planId}_price_perpetual_cents"] : null;
        $productPricing[$planId] = [
            'description' => $desc,
            'priceCents' => $priceCents !== null ? $priceCents : 0,
            'priceCentsPerpetual' => $pricePerpetual !== null ? $pricePerpetual : 0,
        ];
    }
    $store->upsertSiteSetting('product_pricing', json_encode($productPricing), iso_utc());
    $_SESSION['admin_message'] = 'Product pricing saved.';
    header('Location: ' . $adminBaseUrl . '/products');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'create-license') {
    require_once __DIR__ . '/validation.php';
    $email = validation_email($_POST['email'] ?? null);
    $planId = $_POST['plan_id'] ?? 'home';
    $seats = max(1, min(5000, (int) ($_POST['seats'] ?? 1)));
    $sendEmail = !empty($_POST['send_email']);
    $licenseType = strtolower(trim((string) ($_POST['license_type'] ?? 'perpetual')));
    $expiresAt = '';
    if ($licenseType === 'subscription') {
        $preset = (int) ($_POST['expiry_preset'] ?? 0);
        $dateInput = trim((string) ($_POST['expires_at'] ?? ''));
        if ($preset > 0) {
            $expiresAt = gmdate('Y-m-d\TH:i:s\Z', strtotime('+' . $preset . ' days'));
        } elseif (preg_match('/^\d{4}-\d{2}-\d{2}$/', $dateInput)) {
            $expiresAt = $dateInput . 'T23:59:59Z';
        } else {
            $expiresAt = gmdate('Y-m-d\TH:i:s\Z', strtotime('+30 days'));
        }
    }
    $planOk = false;
    $planName = '';
    foreach ($plans as $p) {
        if ($p['id'] === $planId) {
            $planOk = true;
            $planName = (string) ($p['name'] ?? $planId);
            break;
        }
    }
    if ($email !== null && $planOk) {
        $user = $store->findUserByEmail($email);
        $userCreated = false;
        $tempPassword = '';
        if (!$user) {
            $securePassword = bin2hex(random_bytes(16));
            $uid = 'usr-' . auth_generate_license_key();
            $hash = auth_hash_password($securePassword);
            $now = iso_utc();
            $store->createUser($uid, $email, $hash, $now, '', '');
            if (method_exists($store, 'setUserMustChangePassword')) {
                $store->setUserMustChangePassword($uid, true, $now);
            }
            $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
            $store->addActivityLog('account_created', $ip, '/admin', json_encode(['email' => $email, 'userId' => $uid, 'source' => 'create-license']), $now);
            $user = $store->findUserByEmail($email);
            $userCreated = true;
        }
        $uid = (string) ($user['id'] ?? '');
        if ($uid === '') {
            $message = 'User record invalid (no id).';
        } else {
            $licenseId = 'lic-' . bin2hex(random_bytes(16));
            $key = auth_generate_license_key();
            $now = iso_utc();
            $store->insertLicense($licenseId, $key, $uid, $planId, $seats, $now, $expiresAt);
            // Admin-issued (comp) licenses don't go through the billing webhook
            // and bypass the payments table, so they need an explicit audit so
            // we can later reconcile/inventory them. The actor is the admin user
            // currently signed in.
            if (method_exists($store, 'addAuditEvent')) {
                try {
                    $store->addAuditEvent('admin.license_grant', json_encode([
                        'actorId' => $_SESSION['bsafe_admin_user_id'] ?? null,
                        'targetUserId' => $uid,
                        'targetEmail' => $email,
                        'licenseId' => $licenseId,
                        'licenseKey' => $key,
                        'planId' => $planId,
                        'seats' => $seats,
                        'expiresAt' => $expiresAt,
                        'userCreated' => $userCreated,
                        'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                    ]), $now);
                } catch (Throwable $e) {
                    error_log('BSAFE audit: ' . $e->getMessage());
                }
            }
            $typeLabel = $expiresAt === '' ? 'perpetual' : 'subscription';
            $message = 'License created: ' . htmlspecialchars($key) . ' (plan=' . htmlspecialchars($planId) . ', seats=' . $seats . ', ' . $typeLabel . ($expiresAt !== '' ? ', expires ' . substr($expiresAt, 0, 10) : '') . ').';
            if ($userCreated) {
                $message .= ' User created with secure password.';
                if ($sendEmail) {
                    $resetCode = str_pad((string) random_int(0, 999999), 6, '0', STR_PAD_LEFT);
                    require_once __DIR__ . '/email_config.php';
                    require_once __DIR__ . '/email.php';
                    $ticket = bin2hex(random_bytes(24));
                    $codeHash = auth_hash_password($resetCode);
                    $ecId = 'ec-' . auth_generate_license_key();
                    $store->insertEmailChallenge($ecId, $ticket, 'password_reset', $email, $uid, $codeHash, time() + 900, $now);
                    $siteUrl = rtrim((string) ($store->getSiteSetting('site_url') ?: ($cfg['site_url'] ?? '') ?: getenv('BSAFE_SITE_URL') ?: ''), '/');
                    $resetUrl = $siteUrl !== '' ? $siteUrl . '/reset-password/verify?ticket=' . rawurlencode($ticket) : '';
                    $emailCfg = get_email_cfg($store, $cfg);
                    $smtpHost = trim((string) ($emailCfg['smtp_host'] ?? ''));
                    $smtpUser = trim((string) ($emailCfg['smtp_user'] ?? ''));
                    $smtpFrom = trim((string) ($emailCfg['smtp_from'] ?? ''));
                    if ($smtpHost === '' || $smtpUser === '' || $smtpFrom === '') {
                        $message .= ' Welcome email not sent: SMTP not configured. Go to Admin > Email, enter host, username, and From address, then click Save SMTP. User can use /reset-password to set their password.';
                    } else {
                        $expiresAtForEmail = $expiresAt !== '' ? substr($expiresAt, 0, 10) : '';
                        if (bsafe_send_license_created_email($email, $key, $planName, $seats, $expiresAtForEmail, $resetCode, $resetUrl, $emailCfg)) {
                            $message .= ' Welcome email sent.';
                        } else {
                            $message .= ' Welcome email failed (SMTP error). Check Admin > Email settings and server error log. User can use /reset-password to set their password.';
                        }
                    }
                } else {
                    $message .= ' User can use /reset-password to set their password.';
                }
            } else {
                $message .= ' Give this key to the user.';
            }
        }
    } else {
        $message = 'Invalid email or plan.';
    }
    $_SESSION['admin_message'] = $message;
    header('Location: ' . $adminBaseUrl . '/licenses');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'update-license-seats') {
    $licenseId = trim((string) ($_POST['license_id'] ?? ''));
    $seats = max(1, min(5000, (int) ($_POST['seats'] ?? 1)));
    if ($licenseId === '') {
        $message = 'Invalid license.';
    } else {
        $lic = $store->getLicenseById($licenseId);
        if (!$lic) {
            $message = 'License not found.';
        } else {
            $activationCount = $store->countActivationsForLicense($licenseId);
            if ($seats < $activationCount) {
                $message = 'Cannot reduce seats to ' . $seats . ': license has ' . $activationCount . ' active machine(s). Revoke activations first (Admin > Intrusion or user account).';
            } else {
                $store->updateLicenseSeats($licenseId, $seats);
                $store->addAuditEvent('license.seats_updated', json_encode(['licenseId' => $licenseId, 'seats' => $seats, 'ip' => $_SERVER['REMOTE_ADDR'] ?? '?']), iso_utc());
                $message = 'License seats updated to ' . $seats . '.';
            }
        }
    }
    $_SESSION['admin_message'] = $message;
    header('Location: ' . $adminBaseUrl . '/licenses');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'change-license-plan') {
    $licenseId = trim((string) ($_POST['license_id'] ?? ''));
    $newPlanId = trim((string) ($_POST['new_plan_id'] ?? ''));
    $newType = strtolower(trim((string) ($_POST['new_type'] ?? 'perpetual')));
    if ($newType !== 'subscription') $newType = 'perpetual';
    if ($licenseId === '' || $newPlanId === '') {
        $_SESSION['admin_message'] = 'Invalid license or plan.';
        header('Location: ' . $adminBaseUrl . '/licenses');
        exit;
    }
    $planOk = false;
    foreach ($plans as $p) {
        if (($p['id'] ?? '') === $newPlanId) { $planOk = true; break; }
    }
    if (!$planOk) {
        $_SESSION['admin_message'] = 'Invalid plan.';
        header('Location: ' . $adminBaseUrl . '/licenses');
        exit;
    }
    $lic = $store->getLicenseById($licenseId);
    if (!$lic) {
        $_SESSION['admin_message'] = 'License not found.';
        header('Location: ' . $adminBaseUrl . '/licenses');
        exit;
    }
    $currentExpires = trim((string) ($lic['expiresAt'] ?? ''));
    $expiresAt = '';
    if ($newType === 'subscription') {
        if ($currentExpires === '') {
            $_SESSION['admin_message'] = 'Cannot change perpetual license to subscription. Once a customer pays for permanent, it cannot be taken away.';
            header('Location: ' . $adminBaseUrl . '/licenses');
            exit;
        }
        $preset = (int) ($_POST['expiry_preset'] ?? 0);
        $dateInput = trim((string) ($_POST['expires_at'] ?? ''));
        if ($preset > 0) {
            $expiresAt = gmdate('Y-m-d\TH:i:s\Z', strtotime('+' . $preset . ' days'));
        } elseif (preg_match('/^\d{4}-\d{2}-\d{2}$/', $dateInput)) {
            $expiresAt = $dateInput . 'T23:59:59Z';
        } else {
            $expiresAt = $currentExpires !== '' ? $currentExpires : gmdate('Y-m-d\TH:i:s\Z', strtotime('+30 days'));
        }
    }
    try {
        $store->updateLicensePlanAndExpiry($licenseId, $newPlanId, $expiresAt, iso_utc());
        $store->addAuditEvent('license.plan_changed', json_encode(['licenseId' => $licenseId, 'newPlanId' => $newPlanId, 'newType' => $newType, 'ip' => $_SERVER['REMOTE_ADDR'] ?? '?']), iso_utc());
        $_SESSION['admin_message'] = 'License updated: plan=' . htmlspecialchars($newPlanId) . ', type=' . $newType . '.';
    } catch (InvalidArgumentException $e) {
        $_SESSION['admin_message'] = $e->getMessage();
    }
    header('Location: ' . $adminBaseUrl . '/licenses');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && $action === 'delete-license') {
    $licenseId = trim((string) ($_POST['license_id'] ?? ''));
    if ($licenseId === '') {
        $_SESSION['admin_message'] = 'Invalid license.';
        header('Location: ' . $adminBaseUrl . '/licenses');
        exit;
    }
    $lic = $store->getLicenseById($licenseId);
    if (!$lic) {
        $_SESSION['admin_message'] = 'License not found.';
        header('Location: ' . $adminBaseUrl . '/licenses');
        exit;
    }
    $store->deleteLicense($licenseId);
    $store->addAuditEvent('license.deleted', json_encode(['licenseId' => $licenseId, 'ip' => $_SERVER['REMOTE_ADDR'] ?? '?']), iso_utc());
    $_SESSION['admin_message'] = 'License deleted.';
    header('Location: ' . $adminBaseUrl . '/licenses');
    exit;
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && in_array($action, $_bsafe_ajax_actions, true)) {
    error_log('[BSAFE] AJAX action "' . $action . '" reached end of handlers without matching');
    header('Content-Type: application/json; charset=utf-8');
    http_response_code(500);
    echo json_encode(['ok' => false, 'message' => 'Handler not found for action: ' . $action]);
    exit;
}
