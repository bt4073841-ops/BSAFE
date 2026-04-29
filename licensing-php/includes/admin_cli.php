<?php
/**
 * Admin CLI commands. Included by admin.php when php_sapi_name() === 'cli'.
 * Expects in scope: $store, $plans, $adminSecret, iso_utc(), require_admin_secret(), auth_*.
 */
declare(strict_types=1);

$args = array_slice($argv, 1);
$cmd = $args[0] ?? '';

if ($cmd === 'show-plans') {
    foreach ($plans as $p) {
        echo $p['id'] . "\t" . $p['name'] . "\n";
    }
    exit(0);
}

if ($cmd === 'list-users') {
    $rows = $store->listUsers();
    echo 'users=' . count($rows) . "\n";
    foreach ($rows as $r) {
        echo ($r['email'] ?? '') . "\t" . ($r['id'] ?? '') . "\t" . ($r['created_at'] ?? '') . "\n";
    }
    exit(0);
}

if ($cmd === 'list-licenses') {
    $rows = $store->listLicenses();
    echo 'licenses=' . count($rows) . "\n";
    foreach ($rows as $r) {
        $licId = $r['id'] ?? '';
        $seats = $r['seat_limit'] ?? $r['seatLimit'] ?? 0;
        echo ($r['license_key'] ?? '') . "\t" . ($r['plan_id'] ?? '') . "\tstatus=" . ($r['status'] ?? '') . "\tseats=" . $seats . "\tuser=" . ($r['user_id'] ?? '') . ($licId !== '' ? "\tid=" . $licId : '') . "\n";
    }
    exit(0);
}

if ($cmd === 'list-activations') {
    $rows = $store->listActivations();
    echo 'activations=' . count($rows) . "\n";
    foreach ($rows as $r) {
        echo $r['license_id'] . "\t" . $r['machine_id'] . "\t" . $r['machine_name'] . "\tlast_seen=" . $r['last_seen_at'] . "\n";
    }
    exit(0);
}

if ($cmd === 'list-oauth-orphans') {
    $rows = $store->listOrphanedExternalIdentities();
    echo 'orphans=' . count($rows) . "\n";
    foreach ($rows as $r) {
        echo ($r['id'] ?? '') . "\t" . ($r['user_id'] ?? '') . "\t" . ($r['provider'] ?? '') . "\t" . ($r['provider_sub'] ?? '')
            . "\t" . ($r['email'] ?? '') . "\tcreated=" . ($r['created_at'] ?? '') . "\tlast_login=" . ($r['last_login_at'] ?? '') . "\n";
    }
    exit(0);
}

if ($cmd === 'list-admins') {
    $ids = $store->listAdminUserIds();
    $users = $store->listUsers();
    $emailById = [];
    foreach ($users as $u) {
        $emailById[$u['id'] ?? ''] = $u['email'] ?? '';
    }
    echo 'admins=' . count($ids) . "\n";
    foreach ($ids as $uid) {
        echo $uid . "\t" . ($emailById[$uid] ?? '') . "\n";
    }
    exit(0);
}

if ($cmd === 'show-site-url') {
    $fromStore = trim((string) ($store->getSiteSetting('site_url') ?? ''));
    $fromCfg = trim((string) ($cfg['site_url'] ?? ''));
    echo 'store=' . ($fromStore !== '' ? $fromStore : '(empty)') . "\n";
    echo 'config=' . ($fromCfg !== '' ? $fromCfg : '(empty)') . "\n";
    exit(0);
}

$mutating = in_array($cmd, ['create-user', 'create-admin', 'create-license', 'revoke-machine', 'update-license-seats', 'disable-mfa', 'set-site-url'], true);
if ($mutating) {
    require_admin_secret((string)($adminSecret ?: ''), true);
}

if ($cmd === 'create-user') {
    require_once __DIR__ . '/validation.php';
    $email = $password = '';
    for ($i = 1; $i < count($args); $i++) {
        if (($args[$i] ?? '') === '--email' && isset($args[$i + 1])) {
            $email = $args[$i + 1];
            $i++;
        } elseif (($args[$i] ?? '') === '--password' && isset($args[$i + 1])) {
            $password = $args[$i + 1];
            $i++;
        }
    }
    $pwCheck = validation_password($password, $cfg['password_rules'] ?? null);
    $emailValid = validation_email($email);
    if ($emailValid === null || !$pwCheck['ok']) {
        fwrite(STDERR, "ERROR: create-user needs --email and --password. " . ($pwCheck['ok'] ? '' : ($pwCheck['error'] ?? '')) . "\n");
        exit(2);
    }
    if ($store->findUserByEmail($email)) {
        fwrite(STDERR, "ERROR: User already exists for this email.\n");
        exit(2);
    }
    $uid = 'usr-' . auth_generate_license_key();
    $hash = auth_hash_password($password);
    $now = iso_utc();
    $store->createUser($uid, $email, $hash, $now, '', '');
    echo "ok user_id=" . $uid . " email=" . $email . "\n";
    exit(0);
}

if ($cmd === 'create-admin') {
    require_once __DIR__ . '/validation.php';
    $email = $password = '';
    for ($i = 1; $i < count($args); $i++) {
        if (($args[$i] ?? '') === '--email' && isset($args[$i + 1])) {
            $email = $args[$i + 1];
            $i++;
        } elseif (($args[$i] ?? '') === '--password' && isset($args[$i + 1])) {
            $password = $args[$i + 1];
            $i++;
        }
    }
    $emailValid = validation_email($email);
    if ($emailValid === null) {
        $email = 'admin@localhost';
    } else {
        $email = $emailValid;
    }
    $pwCheck = validation_password($password, $cfg['password_rules'] ?? null);
    if (!$pwCheck['ok']) {
        $password = bin2hex(random_bytes(12));
    }
    $hash = auth_hash_password($password);
    $now = iso_utc();
    $user = $store->findUserByEmail($email);
    if (!$user) {
        $uid = 'usr-' . auth_generate_license_key();
        $store->createUser($uid, $email, $hash, $now, 'Admin', 'BSAFE');
        echo "ok created_admin_user=" . $uid . " email=" . $email . "\n";
    } else {
        $uid = $user['id'];
        $store->updateUserPassword($uid, $hash);
        echo "ok updated_admin_password user_id=" . $uid . " email=" . $email . "\n";
    }
    $store->grantAdmin($uid, $now);
    echo "admin_email=" . $email . "\n";
    echo "admin_password=" . $password . "\n";
    exit(0);
}

if ($cmd === 'create-license') {
    $email = $planId = '';
    $seats = 1;
    $expiresAt = '';
    for ($i = 1; $i < count($args); $i++) {
        if (($args[$i] ?? '') === '--email' && isset($args[$i + 1])) {
            $email = $args[$i + 1];
            $i++;
        } elseif (($args[$i] ?? '') === '--plan-id' && isset($args[$i + 1])) {
            $planId = $args[$i + 1];
            $i++;
        } elseif (($args[$i] ?? '') === '--seats' && isset($args[$i + 1])) {
            $seats = max(1, min(5000, (int) $args[$i + 1]));
            $i++;
        } elseif (($args[$i] ?? '') === '--perpetual') {
            $expiresAt = '';
        } elseif (($args[$i] ?? '') === '--expires-days' && isset($args[$i + 1])) {
            $days = max(1, min(3650, (int) $args[$i + 1]));
            $expiresAt = gmdate('Y-m-d\TH:i:s\Z', strtotime('+' . $days . ' days'));
            $i++;
        } elseif (($args[$i] ?? '') === '--expires-at' && isset($args[$i + 1])) {
            $expiresAt = $args[$i + 1];
            if (preg_match('/^\d{4}-\d{2}-\d{2}$/', $expiresAt)) $expiresAt .= 'T23:59:59Z';
            $i++;
        }
    }
    if (validation_email($email) === null) {
        fwrite(STDERR, "ERROR: create-license needs --email.\n");
        exit(2);
    }
    $planOk = false;
    foreach ($plans as $p) {
        if ($p['id'] === $planId) {
            $planOk = true;
            break;
        }
    }
    if (!$planOk) {
        fwrite(STDERR, "ERROR: create-license needs --plan-id trial|home|small_business|enterprise|reseller|not_for_profit.\n");
        exit(2);
    }
    $user = $store->findUserByEmail($email);
    if (!$user) {
        fwrite(STDERR, "ERROR: User not found for email: " . $email . ". Create user first (create-user).\n");
        exit(2);
    }
    $uid = (string) ($user['id'] ?? '');
    if ($uid === '') {
        fwrite(STDERR, "ERROR: User record has no id.\n");
        exit(2);
    }
    $licenseId = 'lic-' . bin2hex(random_bytes(16));
    $key = auth_generate_license_key();
    $now = iso_utc();
    $store->insertLicense($licenseId, $key, $uid, $planId, $seats, $now, $expiresAt);
    echo "ok license_key=" . $key . " plan=" . $planId . " seats=" . $seats . ($expiresAt !== '' ? " expires=" . substr($expiresAt, 0, 10) : " perpetual") . "\n";
    exit(0);
}

if ($cmd === 'revoke-machine') {
    $licenseKey = $machineId = '';
    for ($i = 1; $i < count($args); $i++) {
        if (($args[$i] ?? '') === '--license-key' && isset($args[$i + 1])) {
            $licenseKey = $args[$i + 1];
            $i++;
        } elseif (($args[$i] ?? '') === '--machine-id' && isset($args[$i + 1])) {
            $machineId = $args[$i + 1];
            $i++;
        }
    }
    if ($licenseKey === '' || $machineId === '') {
        fwrite(STDERR, "ERROR: revoke-machine needs --license-key and --machine-id.\n");
        exit(2);
    }
    $licId = $store->getLicenseIdByKey($licenseKey);
    if (!$licId) {
        fwrite(STDERR, "ERROR: License key not found.\n");
        exit(2);
    }
    $had = $store->hasActivation($licId, $machineId);
    $store->deleteActivation($licId, $machineId);
    echo ($had ? 'ok revoked' : 'ok no-op') . " machine_id=" . $machineId . "\n";
    exit(0);
}

if ($cmd === 'update-license-seats') {
    $licenseId = $seats = '';
    for ($i = 1; $i < count($args); $i++) {
        if (($args[$i] ?? '') === '--license-id' && isset($args[$i + 1])) {
            $licenseId = trim($args[$i + 1]);
            $i++;
        } elseif (($args[$i] ?? '') === '--seats' && isset($args[$i + 1])) {
            $seats = $args[$i + 1];
            $i++;
        }
    }
    if ($licenseId === '' || $seats === '') {
        fwrite(STDERR, "ERROR: update-license-seats needs --license-id and --seats. Use list-licenses to get license id.\n");
        exit(2);
    }
    $seats = max(1, min(5000, (int) $seats));
    $lic = $store->getLicenseById($licenseId);
    if (!$lic) {
        fwrite(STDERR, "ERROR: License not found.\n");
        exit(2);
    }
    $activationCount = $store->countActivationsForLicense($licenseId);
    if ($seats < $activationCount) {
        fwrite(STDERR, "ERROR: Cannot reduce to $seats seats: license has $activationCount active machine(s). Revoke activations first (revoke-machine).\n");
        exit(2);
    }
    $store->updateLicenseSeats($licenseId, $seats);
    $store->addAuditEvent('license.seats_updated', json_encode(['licenseId' => $licenseId, 'seats' => $seats, 'source' => 'cli']), iso_utc());
    echo "ok license_id=" . $licenseId . " seats=" . $seats . "\n";
    exit(0);
}

if ($cmd === 'disable-mfa') {
    require_once __DIR__ . '/validation.php';
    $email = '';
    for ($i = 1; $i < count($args); $i++) {
        if (($args[$i] ?? '') === '--email' && isset($args[$i + 1])) {
            $email = trim($args[$i + 1]);
            $i++;
        }
    }
    if ($email === '' || validation_email($email) === null) {
        fwrite(STDERR, "ERROR: disable-mfa needs --email <address>.\n");
        exit(2);
    }
    $user = $store->findUserByEmail($email);
    if (!$user) {
        fwrite(STDERR, "ERROR: User not found for email: " . $email . "\n");
        exit(2);
    }
    $uid = (string) ($user['id'] ?? '');
    $store->setUserMfaEnabled($uid, false, iso_utc());
    $store->addAuditEvent('admin.mfa_disabled', json_encode(['userId' => $uid, 'email' => $email, 'source' => 'cli']), iso_utc());
    echo "ok MFA disabled for " . $email . "\n";
    exit(0);
}

if ($cmd === 'set-site-url') {
    $url = '';
    for ($i = 1; $i < count($args); $i++) {
        if (($args[$i] ?? '') === '--url' && isset($args[$i + 1])) {
            $url = trim($args[$i + 1]);
            $i++;
        }
    }
    $url = substr($url, 0, 300);
    if ($url === '' || !preg_match('#^https?://#i', $url)) {
        fwrite(STDERR, "ERROR: set-site-url needs --url https://your-domain (no trailing slash required).\n");
        exit(2);
    }
    $url = rtrim($url, '/');
    $store->upsertSiteSetting('site_url', $url, iso_utc());
    echo "ok site_url stored: " . $url . "\n";
    exit(0);
}

fwrite(STDERR, "Usage: php admin.php show-plans | list-users | list-licenses | list-activations | list-admins\n");
fwrite(STDERR, "       php admin.php create-user --email <email> --password <password>\n");
fwrite(STDERR, "       php admin.php create-admin [--email <email>] [--password <password>]\n");
fwrite(STDERR, "       php admin.php create-license --email <email> --plan-id trial|home|small_business|enterprise|reseller|not_for_profit [--seats N] [--perpetual|--expires-days N|--expires-at YYYY-MM-DD]\n");
fwrite(STDERR, "       php admin.php revoke-machine --license-key <key> --machine-id <id>\n");
fwrite(STDERR, "       php admin.php update-license-seats --license-id <id> --seats N\n");
fwrite(STDERR, "       php admin.php disable-mfa --email <email>\n");
fwrite(STDERR, "       php admin.php show-site-url\n");
fwrite(STDERR, "       php admin.php set-site-url --url https://www.example.com\n");
fwrite(STDERR, "Set admin_secret in Admin > Site. Run the web admin once to generate it.\n");
exit(2);
