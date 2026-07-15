<?php
/**
 * First-run bootstrap: default admin user and on-disk credentials file.
 * Called from index.php, api.php, and admin.php so /login works on a fresh install
 * (bootstrap used to run only inside api.php, so form login never saw a user).
 */
declare(strict_types=1);

function bsafe_bootstrap_default_admin_email(): string
{
    return 'admin@bsafesoft.com';
}

/**
 * Create admin@bsafesoft.com if missing. Writes lic-data/initial_admin_credentials.txt.
 *
 * @return bool True when a new admin account was created this call
 */
function bsafe_bootstrap_default_admin(object $store, string $dataDir): bool
{
    $defaultEmail = bsafe_bootstrap_default_admin_email();
    try {
        $existing = $store->findUserByEmail($defaultEmail);
    } catch (Throwable $e) {
        error_log('[BSAFE] bootstrap admin lookup failed: ' . $e->getMessage());
        return false;
    }
    if ($existing !== null) {
        bsafe_bootstrap_clear_must_change_if_credentials_pending($store, $existing, $dataDir);
        return false;
    }

    require_once dirname(__DIR__) . '/auth.php';
    $generatedPassword = bin2hex(random_bytes(16));
    $uid = 'usr-' . auth_generate_license_key();
    $hash = auth_hash_password($generatedPassword);
    $now = gmdate('Y-m-d\TH:i:s\Z');
    $store->createUser($uid, $defaultEmail, $hash, $now, 'Admin', 'BSAFE');
    if (method_exists($store, 'grantAdmin')) {
        $store->grantAdmin($uid, $now);
    }
    // Bootstrap password is in initial_admin_credentials.txt; allow login without email reset.

    $credFile = bsafe_bootstrap_initial_credentials_path($dataDir);
    @file_put_contents(
        $credFile,
        "BSAFE initial admin credentials (delete this file after first login)\n\n"
        . "Login email: {$defaultEmail}\n"
        . "Password:    {$generatedPassword}\n"
        . "Created:     {$now}\n"
    );
    @chmod($credFile, 0600);
    error_log(
        "BSAFE: Admin account bootstrapped. Login: {$defaultEmail} / {$generatedPassword} "
        . "(credentials also written to {$credFile} - DELETE that file after first password change."
        . " It will also be auto-deleted the first time this user changes their password.)"
    );
    return true;
}

function bsafe_bootstrap_initial_credentials_path(string $dataDir): string
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    return ($dataDir !== '' ? $dataDir : (dirname(__DIR__) . DIRECTORY_SEPARATOR . 'lic-data'))
        . DIRECTORY_SEPARATOR . 'initial_admin_credentials.txt';
}

/**
 * First login uses initial_admin_credentials.txt; email reset is not required.
 *
 * @param array<string,mixed> $user
 */
function bsafe_bootstrap_clear_must_change_if_credentials_pending(object $store, array $user, string $dataDir): void
{
    $credFile = bsafe_bootstrap_initial_credentials_path($dataDir);
    if (!is_file($credFile)) {
        return;
    }
    $uid = (string) ($user['id'] ?? '');
    if ($uid === '' || !method_exists($store, 'getUserMustChangePassword') || !method_exists($store, 'setUserMustChangePassword')) {
        return;
    }
    if (!$store->getUserMustChangePassword($uid)) {
        return;
    }
    $store->setUserMustChangePassword($uid, false, gmdate('Y-m-d\TH:i:s\Z'));
    error_log("BSAFE: Cleared must_change_password for bootstrap admin ({$credFile} still present).");
}

function bsafe_login_must_change_password_message(): string
{
    return 'You must set your password before signing in. If email is not configured yet, use lic-data/admin-password-reset.on (see .sample) and visit /recovery/admin-password, or sign in with the password in lic-data/initial_admin_credentials.txt after a fresh bootstrap.';
}

function bsafe_cleanup_initial_admin_credentials_file(object $store, string $userId, string $dataDir): void
{
    if ($userId === '') {
        return;
    }
    try {
        $bootstrap = $store->findUserByEmail(bsafe_bootstrap_default_admin_email());
    } catch (Throwable $e) {
        return;
    }
    if (!$bootstrap || ($bootstrap['id'] ?? '') !== $userId) {
        return;
    }
    $credFile = bsafe_bootstrap_initial_credentials_path($dataDir);
    if (is_file($credFile)) {
        @unlink($credFile);
        error_log("BSAFE: removed {$credFile} after admin password change.");
    }
}

/** Ensure site_settings secrets exist (auth, admin CLI/cron, OAuth encryption key). */
function bsafe_bootstrap_site_secrets(object $store, array $cfg = []): void
{
    require_once __DIR__ . '/session_jwt.php';
    require_once __DIR__ . '/secret_store.php';
    require_once __DIR__ . '/admin_resolve.php';
    bsafe_resolve_auth_secret($store);
    bsafe_resolve_admin_secret($store);
    secret_store_resolve_key_bytes($store, $cfg);
}
