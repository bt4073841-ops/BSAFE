<?php
/**
 * PDO-backed licensing storage (SQLite, or MySQL/Postgres with same schema).
 * Implements LicensingStorageInterface so API/admin can swap to JSON or another DB.
 */
declare(strict_types=1);

require_once __DIR__ . '/includes/storage_interface.php';

class PdoStore implements LicensingStorageInterface {
    private PDO $pdo;

    public function __construct(PDO $pdo) {
        $this->pdo = $pdo;
        $this->ensureUsersLocalPasswordAuthColumn();
        $this->ensureMfaSchema();
    }

    private function ensureUsersLocalPasswordAuthColumn(): void {
        static $done = false;
        if ($done) {
            return;
        }
        $done = true;
        try {
            $this->pdo->exec('ALTER TABLE users ADD COLUMN local_password_auth INTEGER NOT NULL DEFAULT 1');
        } catch (PDOException $e) {
            /* duplicate column */
        }
    }

    /** Expose PDO for session handler and other internal use. */
    public function getPdo(): PDO {
        return $this->pdo;
    }

    private function isoUtc(): string {
        return gmdate('Y-m-d\TH:i:s\Z');
    }

    public function findUserByEmail(string $email): ?array {
        $st = $this->pdo->prepare('SELECT id, email, password_hash, account_status, COALESCE(local_password_auth, 1) AS local_password_auth FROM users WHERE email = ?');
        $st->execute([strtolower(trim($email))]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ?: null;
    }

    public function findUserById(string $userId): ?array {
        $st = $this->pdo->prepare('SELECT id, email, password_hash, account_status, COALESCE(user_type, \'user\') AS user_type, COALESCE(local_password_auth, 1) AS local_password_auth FROM users WHERE id = ?');
        $st->execute([$userId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ?: null;
    }

    public function findExternalIdentity(string $provider, string $providerSub): ?array {
        $st = $this->pdo->prepare('SELECT id, user_id, provider, provider_sub, email FROM external_identities WHERE provider = ? AND provider_sub = ? LIMIT 1');
        $st->execute([strtolower(trim($provider)), trim($providerSub)]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ?: null;
    }

    public function upsertExternalIdentity(string $id, string $userId, string $provider, string $providerSub, string $email, string $now): void {
        $provider = strtolower(trim($provider));
        $providerSub = trim($providerSub);
        $email = strtolower(trim($email));
        $st = $this->pdo->prepare('UPDATE external_identities SET user_id = ?, email = ?, last_login_at = ? WHERE provider = ? AND provider_sub = ?');
        $st->execute([$userId, $email, $now, $provider, $providerSub]);
        // SQLite PDO often reports rowCount() === 0 even when UPDATE matched; avoid duplicate INSERT.
        $chk = $this->pdo->prepare('SELECT 1 FROM external_identities WHERE provider = ? AND provider_sub = ? LIMIT 1');
        $chk->execute([$provider, $providerSub]);
        if (!$chk->fetchColumn()) {
            $this->pdo->prepare('INSERT INTO external_identities(id, user_id, provider, provider_sub, email, created_at, last_login_at) VALUES(?,?,?,?,?,?,?)')
                ->execute([$id, $userId, $provider, $providerSub, $email, $now, $now]);
        }
    }

    public function listOrphanedExternalIdentities(): array {
        $sql = 'SELECT e.id, e.user_id, e.provider, e.provider_sub, e.email, e.created_at, e.last_login_at
                FROM external_identities e
                LEFT JOIN users u ON u.id = e.user_id
                WHERE u.id IS NULL
                ORDER BY e.last_login_at DESC';
        $st = $this->pdo->query($sql);
        $rows = $st ? $st->fetchAll(PDO::FETCH_ASSOC) : [];
        return is_array($rows) ? $rows : [];
    }

    public function getUserMfaEnabled(string $userId): bool {
        $st = $this->pdo->prepare('SELECT mfa_email_enabled FROM user_profiles WHERE user_id = ?');
        $st->execute([$userId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return !empty($row['mfa_email_enabled']);
    }

    public function getUserMustChangePassword(string $userId): bool {
        try {
            $st = $this->pdo->prepare('SELECT must_change_password FROM user_profiles WHERE user_id = ?');
            $st->execute([$userId]);
            $row = $st->fetch(PDO::FETCH_ASSOC);
            return !empty($row['must_change_password']);
        } catch (PDOException $e) {
            if (strpos($e->getMessage(), 'must_change_password') !== false) {
                return false;
            }
            throw $e;
        }
    }

    public function setUserMustChangePassword(string $userId, bool $must, string $now): void {
        try {
            $st = $this->pdo->prepare('UPDATE user_profiles SET must_change_password = ?, updated_at = ? WHERE user_id = ?');
            $st->execute([$must ? 1 : 0, $now, $userId]);
            if ($st->rowCount() === 0) {
                $this->pdo->prepare('INSERT INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, must_change_password, created_at, updated_at) VALUES(?,?,?,?,?,?,?)')
                    ->execute([$userId, '', '', 0, $must ? 1 : 0, $now, $now]);
            }
        } catch (PDOException $e) {
            if (strpos($e->getMessage(), 'must_change_password') !== false) {
                return;
            }
            throw $e;
        }
    }

    public function setUserMfaEnabled(string $userId, bool $enabled, string $now): void {
        $this->ensureMfaSchema();
        if ($enabled) {
            // Single primary MFA method: enabling email codes turns off any
            // authenticator app on the same account.
            $st = $this->pdo->prepare('UPDATE user_profiles SET mfa_email_enabled = 1, totp_enabled = 0, totp_secret = \'\', totp_backup_codes = \'\', updated_at = ? WHERE user_id = ?');
            $st->execute([$now, $userId]);
        } else {
            $st = $this->pdo->prepare('UPDATE user_profiles SET mfa_email_enabled = 0, updated_at = ? WHERE user_id = ?');
            $st->execute([$now, $userId]);
        }
        if ($st->rowCount() === 0) {
            $this->pdo->prepare('INSERT INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, totp_enabled, totp_secret, totp_backup_codes, created_at, updated_at) VALUES(?,?,?,?,0,\'\',\',?,?)')
                ->execute([$userId, '', '', $enabled ? 1 : 0, $now, $now]);
        }
    }

    /** Add authenticator (TOTP) columns to user_profiles if missing. */
    private function ensureMfaSchema(): void {
        static $done = false;
        if ($done) {
            return;
        }
        $done = true;
        foreach ([
            'ALTER TABLE user_profiles ADD COLUMN totp_secret TEXT DEFAULT \'\'',
            'ALTER TABLE user_profiles ADD COLUMN totp_enabled INTEGER DEFAULT 0',
            'ALTER TABLE user_profiles ADD COLUMN totp_backup_codes TEXT DEFAULT \'\'',
        ] as $sql) {
            try {
                $this->pdo->exec($sql);
            } catch (PDOException $e) {
                /* duplicate column */
            }
        }
    }

    public function getUserMfa(string $userId): array {
        $fallback = static function (bool $emailEnabled): array {
            return [
                'email_enabled'     => $emailEnabled,
                'totp_enabled'      => false,
                'totp_secret'       => '',
                'totp_backup_codes' => [],
            ];
        };
        try {
            $this->ensureMfaSchema();
            $st = $this->pdo->prepare('SELECT COALESCE(mfa_email_enabled,0) AS e, COALESCE(totp_enabled,0) AS t, COALESCE(totp_secret,\'\') AS s, COALESCE(totp_backup_codes,\'\') AS b FROM user_profiles WHERE user_id = ?');
            $st->execute([$userId]);
            $row = $st->fetch(PDO::FETCH_ASSOC) ?: [];
            $codes = json_decode((string) ($row['b'] ?? ''), true);
            return [
                'email_enabled'      => !empty($row['e']),
                'totp_enabled'       => !empty($row['t']),
                'totp_secret'        => (string) ($row['s'] ?? ''),
                'totp_backup_codes'  => is_array($codes) ? array_values($codes) : [],
            ];
        } catch (Throwable $e) {
            error_log('[BSAFE] getUserMfa fallback: ' . $e->getMessage());
            try {
                return $fallback($this->getUserMfaEnabled($userId));
            } catch (Throwable $e2) {
                return $fallback(false);
            }
        }
    }

    public function setUserTotp(string $userId, string $secretEnc, bool $enabled, array $backupCodeHashes, string $now): void {
        $this->ensureMfaSchema();
        $codesJson = json_encode(array_values($backupCodeHashes));
        // Enabling an authenticator makes it the single primary method: turn off email MFA.
        if ($enabled) {
            $st = $this->pdo->prepare('UPDATE user_profiles SET totp_secret = ?, totp_enabled = 1, totp_backup_codes = ?, mfa_email_enabled = 0, updated_at = ? WHERE user_id = ?');
            $st->execute([$secretEnc, $codesJson, $now, $userId]);
        } else {
            $st = $this->pdo->prepare('UPDATE user_profiles SET totp_secret = ?, totp_enabled = 0, totp_backup_codes = ?, updated_at = ? WHERE user_id = ?');
            $st->execute([$secretEnc, $codesJson, $now, $userId]);
        }
        if ($st->rowCount() === 0) {
            $this->pdo->prepare('INSERT INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, totp_secret, totp_enabled, totp_backup_codes, created_at, updated_at) VALUES(?,?,?,?,?,?,?,?,?)')
                ->execute([$userId, '', '', 0, $secretEnc, $enabled ? 1 : 0, $codesJson, $now, $now]);
        }
    }

    public function setUserTotpBackupCodes(string $userId, array $backupCodeHashes, string $now): void {
        $this->ensureMfaSchema();
        $st = $this->pdo->prepare('UPDATE user_profiles SET totp_backup_codes = ?, updated_at = ? WHERE user_id = ?');
        $st->execute([json_encode(array_values($backupCodeHashes)), $now, $userId]);
    }

    public function disableUserTotp(string $userId, string $now): void {
        $this->ensureMfaSchema();
        $st = $this->pdo->prepare('UPDATE user_profiles SET totp_secret = \'\', totp_enabled = 0, totp_backup_codes = \'\', updated_at = ? WHERE user_id = ?');
        $st->execute([$now, $userId]);
    }

    public function getLicenseByKey(string $key): ?array {
        $st = $this->pdo->prepare('SELECT id, user_id, plan_id, status, seat_limit, expires_at, license_key FROM licenses WHERE license_key = ?');
        $st->execute([$key]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        if (!$row) return null;
        return [
            'id' => $row['id'],
            'userId' => $row['user_id'],
            'planId' => $row['plan_id'],
            'status' => $row['status'],
            'seatLimit' => (int) $row['seat_limit'],
            'expiresAt' => $row['expires_at'] ?? '',
            'licenseKey' => $row['license_key'] ?? '',
        ];
    }

    public function getLicenseById(string $id): ?array {
        $st = $this->pdo->prepare('SELECT id, user_id, plan_id, status, seat_limit, expires_at, license_key FROM licenses WHERE id = ?');
        $st->execute([$id]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        if (!$row) return null;
        return [
            'id' => $row['id'],
            'userId' => $row['user_id'],
            'planId' => $row['plan_id'],
            'status' => $row['status'],
            'seatLimit' => (int) $row['seat_limit'],
            'expiresAt' => $row['expires_at'] ?? '',
            'licenseKey' => $row['license_key'] ?? '',
        ];
    }

    public function getLicenseIdByKey(string $key): ?string {
        $lic = $this->getLicenseByKey($key);
        return $lic ? $lic['id'] : null;
    }

    public function getLicenseOwner(string $licenseId): ?string {
        $st = $this->pdo->prepare('SELECT user_id FROM licenses WHERE id = ?');
        $st->execute([$licenseId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ? $row['user_id'] : null;
    }

    public function hasActivation(string $licenseId, string $machineId): bool {
        $st = $this->pdo->prepare('SELECT 1 FROM activations WHERE license_id = ? AND machine_id = ?');
        $st->execute([$licenseId, $machineId]);
        return (bool) $st->fetch();
    }

    public function getActivation(string $licenseId, string $machineId): ?array {
        $st = $this->pdo->prepare('SELECT machine_name FROM activations WHERE license_id = ? AND machine_id = ?');
        $st->execute([$licenseId, $machineId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ? ['machineName' => $row['machine_name']] : null;
    }

    public function touchActivationWithSeatLimit(string $licenseId, string $machineId, string $machineName, int $seatLimit, string $now): array {
        $this->pdo->beginTransaction();
        try {
            $existing = $this->pdo->prepare('SELECT id FROM activations WHERE license_id = ? AND machine_id = ?');
            $existing->execute([$licenseId, $machineId]);
            if ($existing->fetch()) {
                $up = $this->pdo->prepare('UPDATE activations SET last_seen_at = ?, machine_name = ? WHERE license_id = ? AND machine_id = ?');
                $up->execute([$now, $machineName, $licenseId, $machineId]);
                $this->pdo->commit();
                return ['ok' => true, 'existed' => true, 'seatLimitHit' => false];
            }
            $id = 'act-' . bin2hex(random_bytes(16));
            $ins = $this->pdo->prepare('INSERT INTO activations(id, license_id, machine_id, machine_name, created_at, last_seen_at) SELECT ?,?,?,?,?,? WHERE (SELECT count(*) FROM activations WHERE license_id = ?) < ?');
            $ins->execute([$id, $licenseId, $machineId, $machineName, $now, $now, $licenseId, $seatLimit]);
            $this->pdo->commit();
            if ($ins->rowCount() === 0) {
                return ['ok' => false, 'existed' => false, 'seatLimitHit' => true];
            }
            return ['ok' => true, 'existed' => false, 'seatLimitHit' => false];
        } catch (Throwable $e) {
            $this->pdo->rollBack();
            throw $e;
        }
    }

    public function touchActivation(string $licenseId, string $machineId, string $machineName, string $now): void {
        $st = $this->pdo->prepare('UPDATE activations SET last_seen_at = ?, machine_name = ? WHERE license_id = ? AND machine_id = ?');
        $st->execute([$now, $machineName, $licenseId, $machineId]);
    }

    public function deleteActivation(string $licenseId, string $machineId): void {
        $this->pdo->prepare('DELETE FROM activations WHERE license_id = ? AND machine_id = ?')->execute([$licenseId, $machineId]);
        $this->pdo->prepare('DELETE FROM machine_inventory WHERE license_id = ? AND machine_id = ?')->execute([$licenseId, $machineId]);
    }

    public function upsertMachineInventory(string $id, string $userId, string $licenseId, string $machineId, string $machineName, string $now): void {
        $st = $this->pdo->prepare('INSERT INTO machine_inventory(id, user_id, license_id, machine_id, machine_name, first_seen_at, last_seen_at, status) VALUES (?,?,?,?,?,?,?,?) ON CONFLICT(license_id, machine_id) DO UPDATE SET machine_name=excluded.machine_name, last_seen_at=excluded.last_seen_at, status=excluded.status');
        $st->execute([$id, $userId, $licenseId, $machineId, $machineName, $now, $now, 'active']);
    }

    public function getSiteSetting(string $key): ?string {
        $st = $this->pdo->prepare('SELECT value FROM site_settings WHERE key = ?');
        $st->execute([$key]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        $v = $row ? $row['value'] : null;
        return $v !== null ? (string) $v : null;
    }

    public function upsertSiteSetting(string $key, string $value, string $now): void {
        $st = $this->pdo->prepare('INSERT INTO site_settings(key, value, updated_at) VALUES(?,?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value, updated_at=excluded.updated_at');
        $st->execute([$key, $value, $now]);
    }

    public function getPublishedRelease(string $channel = 'stable', string $productType = 'agent'): ?array {
        $pt = strtolower($productType ?: 'agent');
        $st = $this->pdo->prepare('SELECT id, version, channel, product_type AS productType, download_url AS downloadUrl, sha256, notes, min_version AS minVersion, rollout_percent AS rolloutPercent, published, created_at AS createdAt, published_at AS publishedAt FROM releases WHERE channel = ? AND product_type = ? AND published = 1 ORDER BY published_at DESC, created_at DESC LIMIT 1');
        $st->execute([$channel, $pt]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ?: null;
    }

    public function addUpdateEvent(array $evt): void {
        $st = $this->pdo->prepare('INSERT INTO update_events(id, license_id, machine_id, event_type, status, from_version, to_version, correlation_id, error_code, error_message, detail_json, created_at) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)');
        $st->execute([
            $evt['id'] ?? '',
            $evt['licenseId'] ?? '',
            $evt['machineId'] ?? '',
            $evt['eventType'] ?? '',
            $evt['status'] ?? '',
            $evt['fromVersion'] ?? '',
            $evt['toVersion'] ?? '',
            $evt['correlationId'] ?? '',
            $evt['errorCode'] ?? '',
            $evt['errorMessage'] ?? '',
            $evt['detailJson'] ?? '{}',
            $evt['createdAt'] ?? $this->isoUtc(),
        ]);
    }

    public function listUpdateEvents(int $limit = 100, int $offset = 0): array {
        $limit = max(1, min(500, $limit));
        $offset = max(0, $offset);
        $st = $this->pdo->prepare(
            'SELECT id, license_id AS licenseId, machine_id AS machineId, event_type AS eventType, status, '
            . 'from_version AS fromVersion, to_version AS toVersion, correlation_id AS correlationId, '
            . 'error_code AS errorCode, error_message AS errorMessage, detail_json AS detailJson, created_at AS createdAt '
            . 'FROM update_events ORDER BY created_at DESC LIMIT ? OFFSET ?'
        );
        $st->bindValue(1, $limit, PDO::PARAM_INT);
        $st->bindValue(2, $offset, PDO::PARAM_INT);
        $st->execute();
        return $st->fetchAll(PDO::FETCH_ASSOC) ?: [];
    }

    public function insertSignupPending(string $ticket, string $email, string $pwHash, string $fullName, int $expiresEpoch, string $now, string $agreementVersion): void {
        $st = $this->pdo->prepare('INSERT INTO signup_pending(ticket, email, password_hash, full_name, expires_epoch, created_at, terms_accepted, terms_version) VALUES(?,?,?,?,?,?,1,?)');
        $st->execute([$ticket, $email, $pwHash, $fullName, $expiresEpoch, $now, $agreementVersion]);
    }

    public function insertEmailChallenge(string $id, string $ticket, string $purpose, string $email, string $userId, string $codeHash, int $expiresEpoch, string $now): void {
        $st = $this->pdo->prepare('INSERT INTO email_challenges(id, ticket, purpose, email, user_id, code_hash, expires_epoch, created_at, consumed) VALUES(?,?,?,?,?,?,?,?,0)');
        $st->execute([$id, $ticket, $purpose, $email, $userId, $codeHash, $expiresEpoch, $now]);
    }

    public function getEmailChallenge(string $ticket, string $purpose): ?array {
        $st = $this->pdo->prepare('SELECT id, ticket, email, user_id, code_hash, expires_epoch FROM email_challenges WHERE ticket = ? AND purpose = ? AND consumed = 0 AND expires_epoch > ?');
        $st->execute([$ticket, $purpose, time()]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ?: null;
    }

    public function consumeEmailChallenge(string $ticket, string $purpose): void {
        $st = $this->pdo->prepare('UPDATE email_challenges SET consumed = 1 WHERE ticket = ? AND purpose = ?');
        $st->execute([$ticket, $purpose]);
    }

    public function getSignupPending(string $ticket): ?array {
        $st = $this->pdo->prepare('SELECT ticket, email, password_hash, full_name, expires_epoch, terms_accepted, terms_version FROM signup_pending WHERE ticket = ?');
        $st->execute([$ticket]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ?: null;
    }

    public function createUserFromSignup(string $uid, array $pending, string $now): void {
        $this->pdo->prepare('INSERT INTO users(id, email, password_hash, created_at, terms_accepted_at, terms_version, account_status) VALUES(?,?,?,?,?,?,?)')->execute([$uid, $pending['email'] ?? '', $pending['password_hash'] ?? '', $now, $now, $pending['terms_version'] ?? 'UA-2026-02-19', 'active']);
        $this->pdo->prepare('INSERT INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, created_at, updated_at) VALUES(?,?,?,0,?,?)')->execute([$uid, $pending['full_name'] ?? '', '', $now, $now]);
        $this->pdo->prepare('UPDATE email_challenges SET consumed = 1 WHERE ticket = ? AND purpose = ?')->execute([$pending['ticket'] ?? '', 'signup']);
        $this->pdo->prepare('DELETE FROM signup_pending WHERE ticket = ?')->execute([$pending['ticket'] ?? '']);
    }

    public function getAccountOverview(string $userId): ?array {
        $this->ensureStripeBillingSchema();
        $this->ensureMfaSchema();
        $st = $this->pdo->prepare('SELECT email, COALESCE(local_password_auth, 1) AS local_password_auth FROM users WHERE id = ?');
        $st->execute([$userId]);
        $u = $st->fetch(PDO::FETCH_ASSOC);
        if (!$u) return null;
        try {
            $st = $this->pdo->prepare('SELECT user_id, full_name, company_name, mfa_email_enabled, COALESCE(totp_enabled,0) AS totp_enabled, timezone, date_locale, COALESCE(stripe_customer_id, \'\') AS stripe_customer_id FROM user_profiles WHERE user_id = ?');
            $st->execute([$userId]);
            $pro = $st->fetch(PDO::FETCH_ASSOC);
        } catch (Throwable $e) {
            error_log('[BSAFE] getAccountOverview profile query: ' . $e->getMessage());
            try {
                $st = $this->pdo->prepare('SELECT user_id, full_name, company_name, mfa_email_enabled, timezone, date_locale, COALESCE(stripe_customer_id, \'\') AS stripe_customer_id FROM user_profiles WHERE user_id = ?');
                $st->execute([$userId]);
                $pro = $st->fetch(PDO::FETCH_ASSOC);
                if (is_array($pro)) {
                    $pro['totp_enabled'] = 0;
                }
            } catch (Throwable $e2) {
                $pro = false;
            }
        }
        if (!$pro) {
            $now = gmdate('Y-m-d\TH:i:s\Z');
            $this->pdo->prepare('INSERT INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, created_at, updated_at) VALUES(?,?,?,0,?,?)')
                ->execute([$userId, '', '', $now, $now]);
            try {
                $st = $this->pdo->prepare('SELECT user_id, full_name, company_name, mfa_email_enabled, COALESCE(totp_enabled,0) AS totp_enabled, timezone, date_locale, COALESCE(stripe_customer_id, \'\') AS stripe_customer_id FROM user_profiles WHERE user_id = ?');
                $st->execute([$userId]);
                $pro = $st->fetch(PDO::FETCH_ASSOC);
            } catch (Throwable $e) {
                $st = $this->pdo->prepare('SELECT user_id, full_name, company_name, mfa_email_enabled, timezone, date_locale, COALESCE(stripe_customer_id, \'\') AS stripe_customer_id FROM user_profiles WHERE user_id = ?');
                $st->execute([$userId]);
                $pro = $st->fetch(PDO::FETCH_ASSOC);
                if (is_array($pro)) {
                    $pro['totp_enabled'] = 0;
                }
            }
        }
        if (!$pro) return null;
        $licenses = [];
        $st = $this->pdo->prepare('SELECT id, license_key, plan_id, status, seat_limit, created_at, expires_at, COALESCE(stripe_subscription_id, \'\') AS stripe_subscription_id, COALESCE(subscription_status, \'\') AS subscription_status, COALESCE(subscription_cancel_at_period_end, 0) AS subscription_cancel_at_period_end FROM licenses WHERE user_id = ? ORDER BY created_at DESC');
        $st->execute([$userId]);
        while ($row = $st->fetch(PDO::FETCH_ASSOC)) {
            $lic = ['id' => $row['id'], 'licenseKey' => $row['license_key'], 'planId' => $row['plan_id'], 'status' => $row['status'], 'seatLimit' => (int) $row['seat_limit'], 'createdAt' => $row['created_at'] ?? '', 'expiresAt' => $row['expires_at'] ?? ''];
            $ssub = trim((string) ($row['stripe_subscription_id'] ?? ''));
            if ($ssub !== '') {
                $lic['stripeSubscriptionId'] = $ssub;
                $lic['subscriptionStatus'] = (string) ($row['subscription_status'] ?? '');
                $lic['subscriptionCancelAtPeriodEnd'] = !empty($row['subscription_cancel_at_period_end']);
            }
            $licenses[] = $lic;
        }
        $identities = [];
        $st = $this->pdo->prepare('SELECT provider, email FROM external_identities WHERE user_id = ?');
        $st->execute([$userId]);
        while ($row = $st->fetch(PDO::FETCH_ASSOC)) {
            $identities[] = ['provider' => $row['provider'], 'email' => $row['email']];
        }
        $machines = [];
        $st = $this->pdo->prepare('SELECT a.id, a.license_id, a.machine_id, a.machine_name, a.last_seen_at, l.license_key FROM activations a JOIN licenses l ON l.id = a.license_id WHERE l.user_id = ?');
        $st->execute([$userId]);
        while ($row = $st->fetch(PDO::FETCH_ASSOC)) {
            $machines[] = ['machineId' => $row['machine_id'], 'machineName' => $row['machine_name'], 'licenseId' => $row['license_id'], 'licenseKey' => $row['license_key'], 'status' => 'active', 'lastSeenAt' => $row['last_seen_at'] ?? ''];
        }
        return [
            'profile' => [
                'email' => $u['email'],
                'full_name' => $pro['full_name'] ?? '',
                'company_name' => $pro['company_name'] ?? '',
                'mfa_email_enabled' => (bool)($pro['mfa_email_enabled'] ?? 0),
                'totp_enabled' => (bool)($pro['totp_enabled'] ?? 0),
                'timezone' => $pro['timezone'] ?? 'UTC',
                'date_locale' => $pro['date_locale'] ?? '',
                'stripeCustomerId' => trim((string) ($pro['stripe_customer_id'] ?? '')),
                'local_password_auth' => ((int) ($u['local_password_auth'] ?? 1)) === 1,
            ],
            'licenses' => $licenses,
            'identities' => $identities,
            'machines' => $machines,
        ];
    }

    public function upsertUserProfile(string $userId, string $fullName, string $companyName, string $now): void {
        $st = $this->pdo->prepare('UPDATE user_profiles SET full_name = ?, company_name = ?, updated_at = ? WHERE user_id = ?');
        $st->execute([$fullName, $companyName, $now, $userId]);
        if ($st->rowCount() === 0) {
            $this->pdo->prepare('INSERT INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, timezone, date_locale, created_at, updated_at) VALUES(?,?,?,0,\'UTC\',\'\',?,?)')->execute([$userId, $fullName, $companyName, $now, $now]);
        }
    }

    public function setUserProfilePreferences(string $userId, string $timezone, string $dateLocale, string $now): void {
        $tz = trim($timezone) ?: 'UTC';
        $loc = trim($dateLocale);
        $this->pdo->prepare('UPDATE user_profiles SET timezone = ?, date_locale = ?, updated_at = ? WHERE user_id = ?')->execute([$tz, $loc, $now, $userId]);
    }

    public function insertLicense(string $id, string $licenseKey, string $userId, string $planId, int $seats, string $now, string $expiresAt = ''): void {
        $this->pdo->prepare('INSERT INTO licenses(id, license_key, user_id, plan_id, status, seat_limit, created_at, expires_at) VALUES(?,?,?,?,?,?,?,?)')->execute([$id, $licenseKey, $userId, $planId, 'active', $seats, $now, $expiresAt ?? '']);
    }

    public function updateLicenseSeats(string $licenseId, int $seats): void {
        $seats = max(1, min(5000, $seats));
        $this->pdo->prepare('UPDATE licenses SET seat_limit = ? WHERE id = ?')->execute([$seats, $licenseId]);
    }

    public function updateLicensePlanAndExpiry(string $licenseId, string $planId, string $expiresAt, string $now): void {
        $lic = $this->getLicenseById($licenseId);
        if (!$lic) return;
        $currentExpires = trim((string) ($lic['expiresAt'] ?? ''));
        if ($currentExpires === '' && $expiresAt !== '') {
            throw new InvalidArgumentException('Cannot change perpetual license to subscription. Once paid for permanent, it cannot be taken away.');
        }
        $this->pdo->prepare('UPDATE licenses SET plan_id = ?, expires_at = ? WHERE id = ?')->execute([$planId, $expiresAt ?? '', $licenseId]);
    }

    public function deleteLicense(string $licenseId): void {
        $this->pdo->prepare('DELETE FROM activations WHERE license_id = ?')->execute([$licenseId]);
        $this->pdo->prepare('DELETE FROM machine_inventory WHERE license_id = ?')->execute([$licenseId]);
        try {
            $this->pdo->prepare('DELETE FROM renewal_reminders WHERE license_id = ?')->execute([$licenseId]);
        } catch (PDOException $e) { /* table may not exist */ }
        $this->pdo->prepare('DELETE FROM payments WHERE license_id = ?')->execute([$licenseId]);
        $this->pdo->prepare('DELETE FROM licenses WHERE id = ?')->execute([$licenseId]);
    }

    public function countActivationsForLicense(string $licenseId): int {
        $st = $this->pdo->prepare('SELECT count(*) FROM activations WHERE license_id = ?');
        $st->execute([$licenseId]);
        return (int) $st->fetchColumn();
    }

    public function hasRenewalReminderSent(string $licenseId, string $reminderType): bool {
        try {
            $st = $this->pdo->prepare('SELECT 1 FROM renewal_reminders WHERE license_id = ? AND reminder_type = ? LIMIT 1');
            $st->execute([$licenseId, $reminderType]);
            return (bool) $st->fetch();
        } catch (PDOException $e) {
            return false;
        }
    }

    public function recordRenewalReminderSent(string $licenseId, string $reminderType, string $now): void {
        try {
            $this->pdo->prepare('INSERT OR REPLACE INTO renewal_reminders(license_id, reminder_type, sent_at) VALUES(?,?,?)')->execute([$licenseId, $reminderType, $now]);
        } catch (PDOException $e) {
            if (strpos($e->getMessage(), 'no such table') !== false) {
                $this->pdo->exec('CREATE TABLE IF NOT EXISTS renewal_reminders(license_id TEXT NOT NULL, reminder_type TEXT NOT NULL, sent_at TEXT NOT NULL, PRIMARY KEY(license_id, reminder_type))');
                $this->pdo->prepare('INSERT OR REPLACE INTO renewal_reminders(license_id, reminder_type, sent_at) VALUES(?,?,?)')->execute([$licenseId, $reminderType, $now]);
            } else {
                throw $e;
            }
        }
    }

    private function ensureTrialUsedTable(): void {
        $this->pdo->exec('CREATE TABLE IF NOT EXISTS trial_used_emails (email TEXT PRIMARY KEY, used_at TEXT NOT NULL)');
    }

    public function hasTrialUsed(string $email): bool {
        $email = trim(strtolower($email));
        if ($email === '') return false;
        $this->ensureTrialUsedTable();
        $st = $this->pdo->prepare('SELECT 1 FROM trial_used_emails WHERE lower(email) = ?');
        $st->execute([$email]);
        return (bool) $st->fetch();
    }

    public function recordTrialUsed(string $email, string $now): void {
        $email = trim(strtolower($email));
        if ($email === '') return;
        $this->ensureTrialUsedTable();
        $this->pdo->prepare('INSERT OR IGNORE INTO trial_used_emails(email, used_at) VALUES(?,?)')->execute([$email, $now]);
    }

    public function claimTrialIfFirst(string $userId, string $email, string $licenseId, string $licenseKey, string $expiresAt, string $now): array {
        $email = trim(strtolower($email));
        $this->ensureTrialUsedTable();
        // Schema-side unique partial index on licenses(user_id) WHERE plan_id='trial'
        // is the authoritative race guard. We still check first inside the
        // transaction so we can return a clean "already used" reason without
        // relying on driver-specific exception messages.
        $this->pdo->beginTransaction();
        try {
            if ($email !== '') {
                $st = $this->pdo->prepare('SELECT 1 FROM trial_used_emails WHERE lower(email) = ? LIMIT 1');
                $st->execute([$email]);
                if ($st->fetch()) {
                    $this->pdo->rollBack();
                    return ['claimed' => false, 'reason' => 'trial_already_used'];
                }
            }
            $st = $this->pdo->prepare("SELECT 1 FROM licenses WHERE user_id = ? AND plan_id = 'trial' LIMIT 1");
            $st->execute([$userId]);
            if ($st->fetch()) {
                $this->pdo->rollBack();
                return ['claimed' => false, 'reason' => 'user_already_has_trial'];
            }
            $this->pdo->prepare('INSERT INTO licenses(id, license_key, user_id, plan_id, status, seat_limit, created_at, expires_at) VALUES(?,?,?,?,?,?,?,?)')
                ->execute([$licenseId, $licenseKey, $userId, 'trial', 'active', 1, $now, $expiresAt]);
            if ($email !== '') {
                $this->pdo->prepare('INSERT OR IGNORE INTO trial_used_emails(email, used_at) VALUES(?,?)')->execute([$email, $now]);
            }
            $this->pdo->commit();
            return ['claimed' => true];
        } catch (Throwable $e) {
            if ($this->pdo->inTransaction()) {
                $this->pdo->rollBack();
            }
            // The unique partial index on licenses(user_id) WHERE plan_id='trial'
            // raises a UNIQUE constraint when a concurrent transaction has
            // already inserted a trial for this user.
            $msg = $e->getMessage();
            if (stripos($msg, 'UNIQUE') !== false && stripos($msg, 'idx_licenses_user_trial_unique') !== false) {
                return ['claimed' => false, 'reason' => 'user_already_has_trial'];
            }
            // Fall back to email key collision (also benign duplicate).
            if (stripos($msg, 'UNIQUE') !== false && stripos($msg, 'trial_used_emails') !== false) {
                return ['claimed' => false, 'reason' => 'trial_already_used'];
            }
            throw $e;
        }
    }

    public function hasPaymentByProviderId(string $provider, string $providerPaymentId): bool {
        $st = $this->pdo->prepare('SELECT 1 FROM payments WHERE provider = ? AND provider_payment_id = ? LIMIT 1');
        $st->execute([$provider, $providerPaymentId]);
        return (bool) $st->fetch();
    }

    private function ensureStripeProcessedEventsTable(): void {
        $this->pdo->exec('CREATE TABLE IF NOT EXISTS stripe_processed_events (event_id TEXT PRIMARY KEY, event_type TEXT NOT NULL, processed_at TEXT NOT NULL)');
    }

    /**
     * Idempotently mark a Stripe webhook event as processed. Returns true if this
     * was the first time we have seen the event id (caller should perform side
     * effects), false if the event was already recorded (skip).
     */
    public function markStripeEventProcessedIfNew(string $eventId, string $eventType, string $now): bool {
        $this->ensureStripeProcessedEventsTable();
        $eventId = trim($eventId);
        if ($eventId === '') return false;
        try {
            $this->pdo->prepare('INSERT INTO stripe_processed_events(event_id, event_type, processed_at) VALUES(?,?,?)')
                ->execute([$eventId, $eventType, $now]);
            return true;
        } catch (Throwable $e) {
            // PDO throws on UNIQUE conflict. Either way, we've already processed it.
            return false;
        }
    }

    /**
     * Find a license that was created/extended by a given Stripe payment id.
     * Searches by checkout session id, payment_intent id, charge id, or invoice id
     * across both 'stripe' and 'stripe_invoice' provider rows.
     */
    public function findLicenseByStripePaymentId(string $stripeId): ?array {
        $stripeId = trim($stripeId);
        if ($stripeId === '') return null;
        $st = $this->pdo->prepare('SELECT l.id AS id, l.license_key AS licenseKey, l.user_id AS userId, l.status AS status, p.id AS paymentId, p.provider AS provider, p.amount_cents AS amountCents FROM payments p JOIN licenses l ON l.id = p.license_id WHERE p.provider IN (\'stripe\', \'stripe_invoice\') AND p.provider_payment_id = ? LIMIT 1');
        $st->execute([$stripeId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return $row ?: null;
    }

    /**
     * Mark a license as refunded/disputed: set status='refunded', clear future
     * expiry, and stamp updated_at. Existing activations are left in place so
     * the agent will get an explicit refusal on the next refresh rather than
     * silently appearing to "still be activated".
     */
    public function markLicenseRefunded(string $licenseId, string $reason, string $now): void {
        $this->pdo->prepare('UPDATE licenses SET status = ?, expires_at = ? WHERE id = ?')
            ->execute(['refunded', $now, $licenseId]);
    }

    public function createLicenseAndPaymentIfNew(array $params): array {
        $this->ensureStripeBillingSchema();
        $provider = $params['paymentProvider'] ?? '';
        $providerId = $params['paymentProviderId'] ?? '';
        if ($provider === '' || $providerId === '') {
            return ['created' => false, 'licenseKey' => null];
        }
        if ($this->hasPaymentByProviderId($provider, $providerId)) {
            if (empty($params['returnExistingLicenseKey'])) {
                return ['created' => false, 'licenseKey' => null];
            }
            $st = $this->pdo->prepare('SELECT l.license_key FROM payments p JOIN licenses l ON l.id = p.license_id WHERE p.provider = ? AND p.provider_payment_id = ?');
            $st->execute([$provider, $providerId]);
            $row = $st->fetch(PDO::FETCH_ASSOC);
            return ['created' => false, 'licenseKey' => $row ? $row['license_key'] : null];
        }
        $userId = $params['userId'] ?? '';
        $planId = $params['planId'] ?? '';
        $seatLimit = (int) ($params['seatLimit'] ?? 1);
        $amountCents = (int) ($params['amountCents'] ?? 0);
        $currency = $params['currency'] ?? 'usd';
        $now = $params['now'] ?? $this->isoUtc();
        $upgradeLicId = trim((string) ($params['upgradeLicenseId'] ?? ''));
        $metadata = $params['metadata'] ?? [];
        $metadataJson = is_array($metadata) ? json_encode($metadata) : '{}';
        $purchaseType = ($params['purchaseType'] ?? '') === 'perpetual' ? 'perpetual' : 'subscription';
        $subExp = trim((string) ($params['subscriptionExpiresAt'] ?? ''));
        if ($purchaseType === 'perpetual') {
            $expiresAt = '';
        } else {
            $expiresAt = $subExp !== '' ? $subExp : gmdate('Y-m-d\TH:i:s\Z', strtotime($now) + 30 * 24 * 60 * 60);
        }
        $stripeCustomerId = trim((string) ($params['stripeCustomerId'] ?? ''));
        $stripeSubscriptionId = trim((string) ($params['stripeSubscriptionId'] ?? ''));
        $subscriptionStatus = trim((string) ($params['subscriptionStatus'] ?? ''));
        $subscriptionCancelPe = !empty($params['subscriptionCancelAtPeriodEnd']);
        $out = null;
        $this->pdo->beginTransaction();
        try {
            if ($upgradeLicId !== '') {
                $lic = $this->getLicenseById($upgradeLicId);
                if (!$lic) {
                    $this->pdo->rollBack();
                    return ['created' => false, 'licenseKey' => null];
                }
                $this->updateLicensePlanAndExpiry($upgradeLicId, $planId, $expiresAt, $now);
                $activationCount = $this->countActivationsForLicense($upgradeLicId);
                if ($seatLimit >= $activationCount) {
                    $this->updateLicenseSeats($upgradeLicId, $seatLimit);
                }
                if ($stripeCustomerId !== '' || $stripeSubscriptionId !== '') {
                    $this->pdo->prepare('UPDATE licenses SET stripe_customer_id = ?, stripe_subscription_id = ?, subscription_status = ?, subscription_cancel_at_period_end = ? WHERE id = ?')
                        ->execute([$stripeCustomerId, $stripeSubscriptionId, $subscriptionStatus, $subscriptionCancelPe ? 1 : 0, $upgradeLicId]);
                }
                $licenseKey = $lic['licenseKey'] ?? $lic['license_key'] ?? '';
                $newPaymentId = $params['newPaymentId'] ?? 'pay-' . bin2hex(random_bytes(16));
                $this->pdo->prepare('INSERT INTO payments(id, user_id, provider, provider_payment_id, amount_cents, currency, status, plan_id, license_id, metadata_json, created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?)')->execute([$newPaymentId, $userId, $provider, $providerId, $amountCents, $currency, 'completed', $planId, $upgradeLicId, $metadataJson, $now]);
                $this->pdo->commit();
                $out = ['created' => true, 'licenseKey' => $licenseKey];
            } else {
                $newId = $params['newId'] ?? 'lic-' . bin2hex(random_bytes(16));
                $newLicenseKey = $params['newLicenseKey'] ?? bin2hex(random_bytes(16));
                $newPaymentId = $params['newPaymentId'] ?? 'pay-' . bin2hex(random_bytes(16));
                $this->pdo->prepare('INSERT INTO licenses(id, license_key, user_id, plan_id, status, seat_limit, created_at, expires_at, stripe_customer_id, stripe_subscription_id, subscription_status, subscription_cancel_at_period_end) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)')->execute([$newId, $newLicenseKey, $userId, $planId, 'active', $seatLimit, $now, $expiresAt, $stripeCustomerId, $stripeSubscriptionId, $subscriptionStatus, $subscriptionCancelPe ? 1 : 0]);
                $this->pdo->prepare('INSERT INTO payments(id, user_id, provider, provider_payment_id, amount_cents, currency, status, plan_id, license_id, metadata_json, created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?)')->execute([$newPaymentId, $userId, $provider, $providerId, $amountCents, $currency, 'completed', $planId, $newId, $metadataJson, $now]);
                $this->pdo->commit();
                $out = ['created' => true, 'licenseKey' => $newLicenseKey];
            }
        } catch (Throwable $e) {
            $this->pdo->rollBack();
            // B3: race-safe duplicate. The unique index on (provider, provider_payment_id)
            // can fire if two concurrent webhooks (or webhook + success-page fallback)
            // race past the hasPaymentByProviderId() check. Treat as a duplicate, not a
            // crash; let the caller render the existing license to the user.
            $msg = $e->getMessage();
            if (stripos($msg, 'UNIQUE') !== false && stripos($msg, 'provider') !== false) {
                $existing = null;
                try {
                    $st = $this->pdo->prepare('SELECT l.license_key FROM payments p JOIN licenses l ON l.id = p.license_id WHERE p.provider = ? AND p.provider_payment_id = ? LIMIT 1');
                    $st->execute([$provider, $providerId]);
                    $row = $st->fetch(PDO::FETCH_ASSOC);
                    $existing = $row ? (string) $row['license_key'] : null;
                } catch (Throwable $ee) { /* ignore */ }
                return ['created' => false, 'licenseKey' => $existing, 'duplicate' => true];
            }
            throw $e;
        }
        if ($out && !empty($out['created']) && $stripeCustomerId !== '') {
            $this->setUserStripeCustomerId($userId, $stripeCustomerId, $now);
        }
        return $out ?? ['created' => false, 'licenseKey' => null];
    }

    public function createUser(string $id, string $email, string $passwordHash, string $now, string $fullName = '', string $companyName = '', bool $localPasswordAuth = true): void {
        $lpa = $localPasswordAuth ? 1 : 0;
        $this->pdo->prepare('INSERT INTO users(id, email, password_hash, created_at, terms_accepted_at, terms_version, account_status, local_password_auth) VALUES (?,?,?,?,?,?,?,?)')->execute([$id, $email, $passwordHash, $now, '', '', 'active', $lpa]);
        $this->pdo->prepare('INSERT OR REPLACE INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, created_at, updated_at) VALUES (?,?,?,0,?,?)')->execute([$id, $fullName, $companyName, $now, $now]);
    }

    public function updateUserPassword(string $userId, string $passwordHash): void {
        $this->pdo->prepare('UPDATE users SET password_hash = ?, local_password_auth = 1 WHERE id = ?')->execute([$passwordHash, $userId]);
    }

    public function setUserAccountStatus(string $userId, string $status): void {
        $this->pdo->prepare('UPDATE users SET account_status = ? WHERE id = ?')->execute([$status, $userId]);
    }

    public function getUserType(string $userId): string {
        $st = $this->pdo->prepare('SELECT user_type FROM users WHERE id = ?');
        $st->execute([$userId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        $t = $row['user_type'] ?? 'user';
        return in_array($t, ['user', 'reseller', 'nonprofit'], true) ? $t : 'user';
    }

    public function setUserType(string $userId, string $userType): void {
        $t = in_array($userType, ['user', 'reseller', 'nonprofit'], true) ? $userType : 'user';
        $this->pdo->prepare('UPDATE users SET user_type = ? WHERE id = ?')->execute([$t, $userId]);
    }

    public function listUsers(): array {
        return $this->pdo->query('SELECT id, email, created_at, COALESCE(user_type, \'user\') AS user_type FROM users ORDER BY created_at DESC')->fetchAll(PDO::FETCH_ASSOC);
    }

    public function listLicenses(): array {
        return $this->pdo->query('SELECT id, license_key, plan_id, status, seat_limit, user_id, created_at, expires_at FROM licenses ORDER BY created_at DESC')->fetchAll(PDO::FETCH_ASSOC);
    }

    public function listPayments(array $opts = []): array {
        $fromDate = $opts['fromDate'] ?? null;
        $toDate = $opts['toDate'] ?? null;
        $sql = 'SELECT p.id, p.user_id AS userId, p.provider, p.provider_payment_id AS providerPaymentId, p.amount_cents AS amountCents, p.currency, p.status, p.plan_id AS planId, p.license_id AS licenseId, p.metadata_json AS metadataJson, p.created_at AS createdAt, u.email FROM payments p LEFT JOIN users u ON u.id = p.user_id WHERE 1=1';
        $params = [];
        if ($fromDate) {
            $params[] = $fromDate;
            $sql .= ' AND p.created_at >= ?';
        }
        if ($toDate) {
            $params[] = $toDate;
            $sql .= ' AND p.created_at <= ?';
        }
        $sql .= ' ORDER BY p.created_at DESC';
        $st = $params ? $this->pdo->prepare($sql) : $this->pdo->query($sql);
        if ($params) $st->execute($params);
        $rows = $st->fetchAll(PDO::FETCH_ASSOC);
        return array_map(function ($r) {
            $meta = [];
            if (!empty($r['metadataJson'])) {
                $decoded = json_decode($r['metadataJson'], true);
                if (is_array($decoded)) $meta = $decoded;
            }
            return [
                'id' => $r['id'],
                'userId' => $r['userId'],
                'email' => $r['email'] ?? '',
                'provider' => $r['provider'],
                'providerPaymentId' => $r['providerPaymentId'],
                'amountCents' => (int) $r['amountCents'],
                'currency' => $r['currency'],
                'status' => $r['status'],
                'planId' => $r['planId'],
                'licenseId' => $r['licenseId'],
                'country' => $meta['country'] ?? null,
                'region' => $meta['region'] ?? null,
                'createdAt' => $r['createdAt'],
            ];
        }, $rows);
    }

    public function listActivations(): array {
        return $this->pdo->query('SELECT license_id, machine_id, machine_name, last_seen_at FROM activations ORDER BY last_seen_at DESC')->fetchAll(PDO::FETCH_ASSOC);
    }

    public function listAdminUserIds(): array {
        $rows = $this->pdo->query('SELECT user_id FROM admin_users ORDER BY granted_at DESC')->fetchAll(PDO::FETCH_ASSOC);
        return array_column($rows, 'user_id');
    }

    public function grantAdmin(string $userId, string $now): void {
        $st = $this->pdo->prepare('INSERT INTO admin_users(user_id, granted_at) VALUES (?,?)');
        try {
            $st->execute([$userId, $now]);
        } catch (PDOException $e) {
            if (strpos($e->getMessage(), 'UNIQUE') === false) throw $e;
        }
    }

    public function revokeAdmin(string $userId): void {
        $this->pdo->prepare('DELETE FROM admin_users WHERE user_id = ?')->execute([$userId]);
    }

    public function isAdmin(string $userId): bool {
        $st = $this->pdo->prepare('SELECT 1 FROM admin_users WHERE user_id = ?');
        $st->execute([$userId]);
        return (bool) $st->fetch();
    }

    public function deleteUserCascade(string $userId): void {
        $st = $this->pdo->prepare('SELECT id FROM licenses WHERE user_id = ?');
        $st->execute([$userId]);
        $licIds = $st->fetchAll(PDO::FETCH_COLUMN, 0);
        foreach ($licIds as $licId) {
            $this->pdo->prepare('DELETE FROM activations WHERE license_id = ?')->execute([$licId]);
            $this->pdo->prepare('DELETE FROM machine_inventory WHERE license_id = ?')->execute([$licId]);
            try {
                $this->pdo->prepare('DELETE FROM renewal_reminders WHERE license_id = ?')->execute([$licId]);
            } catch (PDOException $e) { /* table may not exist */ }
        }
        $this->pdo->prepare('DELETE FROM licenses WHERE user_id = ?')->execute([$userId]);
        $this->pdo->prepare('DELETE FROM payments WHERE user_id = ?')->execute([$userId]);
        $this->pdo->prepare('DELETE FROM external_identities WHERE user_id = ?')->execute([$userId]);
        $this->pdo->prepare('DELETE FROM user_profiles WHERE user_id = ?')->execute([$userId]);
        $this->pdo->prepare('DELETE FROM admin_users WHERE user_id = ?')->execute([$userId]);
        $this->pdo->prepare('DELETE FROM machine_inventory WHERE user_id = ?')->execute([$userId]);
        try {
            $this->pdo->prepare('DELETE FROM manager_connection_tokens WHERE user_id = ?')->execute([$userId]);
        } catch (PDOException $e) { /* table may not exist until migration */ }
        $this->pdo->prepare('DELETE FROM users WHERE id = ?')->execute([$userId]);
    }

    public function upsertRelease(string $id, string $version, string $channel, string $downloadUrl, string $sha256, string $notes, string $now, bool $published, string $productType = 'agent'): void {
        $pt = strtolower($productType ?: 'agent');
        $st = $this->pdo->prepare('SELECT id FROM releases WHERE version = ? AND channel = ? AND product_type = ?');
        $st->execute([$version, $channel, $pt]);
        $existing = $st->fetch(PDO::FETCH_ASSOC);
        if ($existing) {
            $this->pdo->prepare('UPDATE releases SET download_url = ?, sha256 = ?, notes = ?, published = ?, published_at = ? WHERE id = ?')->execute([$downloadUrl, $sha256, $notes, $published ? 1 : 0, $published ? $now : '', $existing['id']]);
        } else {
            $this->pdo->prepare('INSERT INTO releases(id, version, channel, product_type, download_url, sha256, notes, min_version, rollout_percent, published, created_at, published_at) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)')->execute([$id, $version, $channel, $pt, $downloadUrl, $sha256, $notes, '', 100, $published ? 1 : 0, $now, $published ? $now : '']);
        }
    }

    public function setReleasePublished(string $version, string $channel, string $productType, bool $published): void {
        $pt = strtolower($productType ?: 'agent');
        $version = trim($version);
        $channel = trim($channel) ?: 'stable';
        if ($published) {
            $this->unpublishReleases($channel, $productType);
            $now = gmdate('Y-m-d\TH:i:s\Z');
            $st = $this->pdo->prepare('UPDATE releases SET published = 1, published_at = ? WHERE trim(version) = ? AND trim(channel) = ? AND product_type = ?');
            $st->execute([$now, $version, $channel, $pt]);
            // SQLite PDO often reports rowCount() === 0 for UPDATE; verify with SELECT.
            $chk = $this->pdo->prepare('SELECT 1 FROM releases WHERE trim(version) = ? AND trim(channel) = ? AND product_type = ? AND published = 1 LIMIT 1');
            $chk->execute([$version, $channel, $pt]);
            if (!$chk->fetchColumn()) {
                throw new RuntimeException('Release not found or could not be published (version/channel/product).');
            }
        } else {
            $st = $this->pdo->prepare('UPDATE releases SET published = 0, published_at = \'\' WHERE trim(version) = ? AND trim(channel) = ? AND product_type = ?');
            $st->execute([$version, $channel, $pt]);
        }
    }

    public function listReleases(): array {
        return $this->pdo->query('SELECT version, channel, download_url, published_at FROM releases WHERE published = 1 ORDER BY published_at DESC')->fetchAll(PDO::FETCH_ASSOC);
    }

    public function listAllReleases(): array {
        $st = $this->pdo->query('SELECT id, version, channel, product_type AS productType, download_url, sha256, published_at, published FROM releases ORDER BY published_at DESC, created_at DESC');
        $rows = $st->fetchAll(PDO::FETCH_ASSOC);
        return array_map(function ($r) {
            $r['published'] = (int)($r['published'] ?? 0) === 1;
            return $r;
        }, $rows);
    }

    public function deleteRelease(string $version, string $channel, string $productType = 'agent'): void {
        $pt = strtolower($productType ?: 'agent');
        $this->pdo->prepare('DELETE FROM releases WHERE version = ? AND channel = ? AND product_type = ?')->execute([$version, $channel, $pt]);
    }

    public function unpublishReleases(string $channel, string $productType = 'agent'): void {
        $pt = strtolower($productType ?: 'agent');
        $channel = trim($channel) ?: 'stable';
        $this->pdo->prepare('UPDATE releases SET published = 0, published_at = \'\' WHERE trim(channel) = ? AND product_type = ?')->execute([$channel, $pt]);
    }

    public function addActivityLog(string $eventType, string $ip, string $path, string $detail, string $now): void {
        $st = $this->pdo->prepare('INSERT INTO activity_log(created_at,event_type,ip,path,detail) VALUES(?,?,?,?,?)');
        $st->execute([$now, $eventType, substr($ip, 0, 64), substr($path, 0, 512), substr($detail, 0, 4096)]);
    }

    public function upsertActivitySummary(string $period, array $delta): void {
        $r = (int)($delta['requests'] ?? 0);
        $a = (int)($delta['attacks'] ?? 0);
        $d = (int)($delta['downloads'] ?? 0);
        $e = (int)($delta['errors'] ?? 0);
        $this->pdo->prepare('INSERT INTO activity_summary(period, requests, attacks, downloads, errors) VALUES(?,?,?,?,?) ON CONFLICT(period) DO UPDATE SET requests = requests + excluded.requests, attacks = attacks + excluded.attacks, downloads = downloads + excluded.downloads, errors = errors + excluded.errors')->execute([$period, $r, $a, $d, $e]);
    }

    public function getActivitySummary(int $hoursBack = 24): array {
        $cutoff = gmdate('Y-m-d\TH', time() - $hoursBack * 3600);
        $st = $this->pdo->prepare("SELECT SUM(requests) AS requests, SUM(attacks) AS attacks, SUM(downloads) AS downloads, SUM(errors) AS errors FROM activity_summary WHERE period >= ?");
        $st->execute([$cutoff]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        return [
            'requests' => (int)($row['requests'] ?? 0),
            'attacks' => (int)($row['attacks'] ?? 0),
            'downloads' => (int)($row['downloads'] ?? 0),
            'errors' => (int)($row['errors'] ?? 0),
        ];
    }

    public function getActivitySummaryByPeriod(int $hoursBack = 24): array {
        $cutoff = gmdate('Y-m-d\TH', time() - $hoursBack * 3600);
        $st = $this->pdo->prepare("SELECT period, requests, attacks, downloads, errors FROM activity_summary WHERE period >= ? ORDER BY period ASC");
        $st->execute([$cutoff]);
        return $st->fetchAll(PDO::FETCH_ASSOC);
    }

    public function listActivityLog(array $opts = []): array {
        $eventType = $opts['eventType'] ?? null;
        $ip = $opts['ip'] ?? null;
        $path = $opts['path'] ?? null;
        $q = $opts['q'] ?? null;
        $limit = min(500, max(1, (int)($opts['limit'] ?? 200)));
        $offset = max(0, (int)($opts['offset'] ?? 0));
        $where = [];
        $params = [];
        if ($eventType) { $where[] = 'event_type = ?'; $params[] = $eventType; }
        if ($ip && trim($ip) !== '') { $where[] = 'ip LIKE ?'; $params[] = '%' . trim($ip) . '%'; }
        if ($path && trim($path) !== '') { $where[] = 'path LIKE ?'; $params[] = '%' . trim($path) . '%'; }
        if ($q && trim($q) !== '') { $qq = '%' . trim($q) . '%'; $where[] = '(ip LIKE ? OR path LIKE ? OR detail LIKE ?)'; $params[] = $qq; $params[] = $qq; $params[] = $qq; }
        $sqlWhere = $where ? 'WHERE ' . implode(' AND ', $where) : '';
        $countSt = $this->pdo->prepare("SELECT COUNT(*) AS total FROM activity_log $sqlWhere");
        $countSt->execute($params);
        $total = (int)$countSt->fetch(PDO::FETCH_ASSOC)['total'];
        $params[] = $limit;
        $params[] = $offset;
        $st = $this->pdo->prepare("SELECT id, created_at AS createdAt, event_type AS eventType, ip, path, detail FROM activity_log $sqlWhere ORDER BY id DESC LIMIT ? OFFSET ?");
        $st->execute($params);
        $rows = $st->fetchAll(PDO::FETCH_ASSOC);
        return ['rows' => $rows, 'total' => $total];
    }

    public function deleteActivityLogById($id): bool {
        $id = (int) $id;
        if ($id <= 0) return false;
        $st = $this->pdo->prepare('DELETE FROM activity_log WHERE id = ?');
        $st->execute([$id]);
        return $st->rowCount() > 0;
    }

    public function resetActivitySummary(int $hoursBack = 24): int {
        $cutoff = gmdate('Y-m-d\TH', time() - $hoursBack * 3600);
        $st = $this->pdo->prepare('DELETE FROM activity_summary WHERE period >= ?');
        $st->execute([$cutoff]);
        return $st->rowCount();
    }

    public function clearAllActivityLog(): int {
        $st = $this->pdo->query('DELETE FROM activity_log');
        return $st->rowCount();
    }

    public function deleteActivityLogOlderThan(string $createdBeforeIso): int {
        $cut = substr($createdBeforeIso, 0, 32);
        $st = $this->pdo->prepare('DELETE FROM activity_log WHERE created_at < ?');
        $st->execute([$cut]);
        return $st->rowCount();
    }

    public function deleteSecurityAuditOlderThan(string $createdBeforeIso): int {
        $cut = substr($createdBeforeIso, 0, 32);
        $st = $this->pdo->prepare(
            "DELETE FROM audit_log WHERE created_at < ? AND (event_type LIKE 'auth.%' OR event_type LIKE 'attack.%')"
        );
        $st->execute([$cut]);
        return $st->rowCount();
    }

    public function addAuditEvent(string $eventType, string $detail, string $now): void {
        $st = $this->pdo->prepare('INSERT INTO audit_log(created_at,event_type,detail) VALUES(?,?,?)');
        $st->execute([$now, substr($eventType, 0, 64), substr($detail, 0, 4096)]);
    }

    public function listAuditEvents(string $eventTypePrefix = '', int $limit = 200): array {
        $lim = max(1, min(1000, $limit));
        if ($eventTypePrefix !== '') {
            $st = $this->pdo->prepare('SELECT id, created_at AS createdAt, event_type AS eventType, detail FROM audit_log WHERE event_type LIKE ? ORDER BY id DESC LIMIT ?');
            $st->execute([$eventTypePrefix . '%', $lim]);
        } else {
            $st = $this->pdo->prepare('SELECT id, created_at AS createdAt, event_type AS eventType, detail FROM audit_log ORDER BY id DESC LIMIT ?');
            $st->execute([$lim]);
        }
        return $st->fetchAll(PDO::FETCH_ASSOC);
    }

    public function listSecurityAuditEvents(int $limit = 200): array {
        $lim = max(1, min(15000, $limit));
        $st = $this->pdo->prepare(
            "SELECT id, created_at AS createdAt, event_type AS eventType, detail FROM audit_log
             WHERE event_type LIKE 'auth.%' OR event_type LIKE 'attack.%'
             ORDER BY id DESC LIMIT ?"
        );
        $st->execute([$lim]);
        return $st->fetchAll(PDO::FETCH_ASSOC);
    }

    public function createAlert(string $id, ?string $userId, string $scope, string $type, string $severity, string $title, string $message, string $detailJson, string $now, ?string $expiresAt): void {
        $this->pdo->prepare('INSERT INTO alerts(id,user_id,scope,type,severity,title,message,detail_json,created_at,expires_at) VALUES(?,?,?,?,?,?,?,?,?,?)')
            ->execute([$id, $userId, $scope, $type, $severity, $title, $message, $detailJson, $now, $expiresAt]);
    }

    public function listAlertsForUser(string $userId, bool $isAdmin, int $limit = 50, int $offset = 0): array {
        $now = $this->isoUtc();
        if ($isAdmin) {
            $st = $this->pdo->prepare("SELECT id, user_id AS userId, scope, type, severity, title, message, detail_json AS detailJson, created_at AS createdAt, read_at AS readAt, expires_at AS expiresAt FROM alerts WHERE read_at IS NULL AND (user_id=? OR scope='site') AND (expires_at IS NULL OR expires_at > ?) ORDER BY created_at DESC LIMIT ? OFFSET ?");
            $st->execute([$userId, $now, $limit, $offset]);
        } else {
            $st = $this->pdo->prepare("SELECT id, user_id AS userId, scope, type, severity, title, message, detail_json AS detailJson, created_at AS createdAt, read_at AS readAt, expires_at AS expiresAt FROM alerts WHERE read_at IS NULL AND user_id=? AND (expires_at IS NULL OR expires_at > ?) ORDER BY created_at DESC LIMIT ? OFFSET ?");
            $st->execute([$userId, $now, $limit, $offset]);
        }
        return $st->fetchAll(PDO::FETCH_ASSOC);
    }

    public function countUnreadAlerts(string $userId, bool $isAdmin): int {
        $now = $this->isoUtc();
        if ($isAdmin) {
            $st = $this->pdo->prepare("SELECT COUNT(*) AS n FROM alerts WHERE read_at IS NULL AND (user_id=? OR scope='site') AND (expires_at IS NULL OR expires_at > ?)");
            $st->execute([$userId, $now]);
        } else {
            $st = $this->pdo->prepare("SELECT COUNT(*) AS n FROM alerts WHERE read_at IS NULL AND user_id=? AND (expires_at IS NULL OR expires_at > ?)");
            $st->execute([$userId, $now]);
        }
        return (int) $st->fetch(PDO::FETCH_ASSOC)['n'];
    }

    public function markAlertRead(string $alertId, string $userId, bool $isAdmin): bool {
        $alert = $this->pdo->prepare('SELECT id, user_id, scope FROM alerts WHERE id=?');
        $alert->execute([$alertId]);
        $row = $alert->fetch(PDO::FETCH_ASSOC);
        if (!$row) return false;
        if ($row['scope'] === 'site' && !$isAdmin) return false;
        if ($row['user_id'] !== null && $row['user_id'] !== '' && $row['user_id'] !== $userId && !$isAdmin) return false;
        $this->pdo->prepare('UPDATE alerts SET read_at=? WHERE id=?')->execute([$this->isoUtc(), $alertId]);
        return true;
    }

    public function markAllAlertsRead(string $userId, bool $isAdmin): int {
        $now = $this->isoUtc();
        if ($isAdmin) {
            $st = $this->pdo->prepare("UPDATE alerts SET read_at=? WHERE read_at IS NULL AND (user_id=? OR scope='site') AND (expires_at IS NULL OR expires_at > ?)");
            $st->execute([$now, $userId, $now]);
        } else {
            $st = $this->pdo->prepare("UPDATE alerts SET read_at=? WHERE read_at IS NULL AND user_id=? AND (expires_at IS NULL OR expires_at > ?)");
            $st->execute([$now, $userId, $now]);
        }
        return $st->rowCount();
    }

    public function hasRecentRenewalAlert(string $userId, string $licenseId, int $hours = 24): bool {
        $cutoff = gmdate('Y-m-d\TH:i:s\Z', time() - $hours * 3600);
        $st = $this->pdo->prepare("SELECT 1 FROM alerts WHERE user_id=? AND type='renewal_near' AND created_at > ? AND json_extract(detail_json, '$.licenseId') = ? LIMIT 1");
        $st->execute([$userId, $cutoff, $licenseId]);
        return $st->fetch() !== false;
    }

    private function ensureManagerTokensTable(): void {
        $this->pdo->exec('CREATE TABLE IF NOT EXISTS manager_connection_tokens(
            id TEXT PRIMARY KEY,
            user_id TEXT NOT NULL,
            label TEXT NOT NULL,
            token_hash TEXT NOT NULL UNIQUE,
            created_at TEXT NOT NULL,
            last_used_at TEXT,
            app_public_id TEXT NOT NULL DEFAULT \'\'
        )');
        try {
            $this->pdo->exec('CREATE INDEX IF NOT EXISTS idx_manager_connection_tokens_user ON manager_connection_tokens(user_id)');
        } catch (PDOException $e) { /* ignore */ }
        try {
            $this->pdo->exec('ALTER TABLE manager_connection_tokens ADD COLUMN app_public_id TEXT NOT NULL DEFAULT \'\'');
        } catch (PDOException $e) { /* column exists */ }
    }

    private function ensureStripeBillingSchema(): void {
        static $done = false;
        if ($done) {
            return;
        }
        $done = true;
        foreach ([
            'ALTER TABLE licenses ADD COLUMN stripe_customer_id TEXT DEFAULT \'\'',
            'ALTER TABLE licenses ADD COLUMN stripe_subscription_id TEXT DEFAULT \'\'',
            'ALTER TABLE licenses ADD COLUMN subscription_status TEXT DEFAULT \'\'',
            'ALTER TABLE licenses ADD COLUMN subscription_cancel_at_period_end INTEGER DEFAULT 0',
        ] as $sql) {
            try {
                $this->pdo->exec($sql);
            } catch (PDOException $e) {
                /* duplicate column */
            }
        }
        try {
            $this->pdo->exec('ALTER TABLE user_profiles ADD COLUMN stripe_customer_id TEXT DEFAULT \'\'');
        } catch (PDOException $e) {
            /* duplicate column */
        }
    }

    public function listManagerConnectionTokens(string $userId): array {
        $this->ensureManagerTokensTable();
        $st = $this->pdo->prepare('SELECT id, app_public_id AS appPublicId, label, created_at AS createdAt, last_used_at AS lastUsedAt FROM manager_connection_tokens WHERE user_id = ? ORDER BY created_at DESC');
        $st->execute([$userId]);
        $rows = $st->fetchAll(PDO::FETCH_ASSOC);
        return array_map(static function ($r) {
            $lu = $r['lastUsedAt'] ?? null;
            return [
                'id' => (string) ($r['id'] ?? ''),
                'appPublicId' => (string) ($r['appPublicId'] ?? ''),
                'label' => (string) ($r['label'] ?? ''),
                'createdAt' => (string) ($r['createdAt'] ?? ''),
                'lastUsedAt' => ($lu !== null && $lu !== '') ? (string) $lu : null,
            ];
        }, $rows);
    }

    public function createManagerConnectionToken(string $userId, string $label, string $now, string $pepper): array {
        $this->ensureManagerTokensTable();
        $id = 'mgr-' . bin2hex(random_bytes(16));
        $plain = 'bsm_' . bin2hex(random_bytes(32));
        $appPublicId = 'bsapp_' . bin2hex(random_bytes(8));
        $hash = hash('sha256', $pepper . "\x1e" . $plain);
        $st = $this->pdo->prepare('SELECT COUNT(*) FROM manager_connection_tokens WHERE user_id = ?');
        $st->execute([$userId]);
        if ((int) $st->fetchColumn() >= 20) {
            throw new RuntimeException('Too many manager connection keys. Revoke one before creating another.');
        }
        $this->pdo->prepare('INSERT INTO manager_connection_tokens(id, user_id, label, token_hash, created_at, last_used_at, app_public_id) VALUES (?,?,?,?,?,NULL,?)')
            ->execute([$id, $userId, $label, $hash, $now, $appPublicId]);
        return ['id' => $id, 'plainToken' => $plain, 'appPublicId' => $appPublicId];
    }

    public function deleteManagerConnectionToken(string $userId, string $tokenId): bool {
        $this->ensureManagerTokensTable();
        $st = $this->pdo->prepare('DELETE FROM manager_connection_tokens WHERE id = ? AND user_id = ?');
        $st->execute([$tokenId, $userId]);
        return $st->rowCount() > 0;
    }

    public function updateManagerConnectionTokenLabel(string $userId, string $tokenId, string $label): bool {
        $this->ensureManagerTokensTable();
        $st = $this->pdo->prepare('UPDATE manager_connection_tokens SET label = ? WHERE id = ? AND user_id = ?');
        $st->execute([$label, $tokenId, $userId]);
        return $st->rowCount() > 0;
    }

    public function getUserStripeCustomerId(string $userId): ?string {
        $this->ensureStripeBillingSchema();
        $st = $this->pdo->prepare('SELECT COALESCE(stripe_customer_id, \'\') AS c FROM user_profiles WHERE user_id = ?');
        $st->execute([$userId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        if (!$row) {
            return null;
        }
        $c = trim((string) ($row['c'] ?? ''));
        return $c !== '' ? $c : null;
    }

    public function setUserStripeCustomerId(string $userId, string $customerId, string $now): void {
        $this->ensureStripeBillingSchema();
        $customerId = preg_replace('/[^a-zA-Z0-9_]/', '', $customerId);
        if ($customerId === '' || strpos($customerId, 'cus_') !== 0) {
            return;
        }
        $st = $this->pdo->prepare('UPDATE user_profiles SET stripe_customer_id = ?, updated_at = ? WHERE user_id = ?');
        $st->execute([$customerId, $now, $userId]);
        if ($st->rowCount() === 0) {
            $this->pdo->prepare('INSERT INTO user_profiles(user_id, full_name, company_name, mfa_email_enabled, timezone, date_locale, stripe_customer_id, created_at, updated_at) VALUES(?,?,?,0,\'UTC\',\'\',?,?,?)')
                ->execute([$userId, '', '', $customerId, $now, $now]);
        }
    }

    public function findLicenseIdByStripeSubscriptionId(string $subscriptionId): ?string {
        $this->ensureStripeBillingSchema();
        $subscriptionId = preg_replace('/[^a-zA-Z0-9_]/', '', $subscriptionId);
        if ($subscriptionId === '') {
            return null;
        }
        $st = $this->pdo->prepare('SELECT id FROM licenses WHERE stripe_subscription_id = ? LIMIT 1');
        $st->execute([$subscriptionId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        if (!$row) {
            return null;
        }
        $id = (string) ($row['id'] ?? '');
        return $id !== '' ? $id : null;
    }

    public function patchLicenseStripeBilling(string $licenseId, array $patch, string $now): void {
        $this->ensureStripeBillingSchema();
        $sets = [];
        $vals = [];
        if (array_key_exists('expiresAt', $patch)) {
            $sets[] = 'expires_at = ?';
            $vals[] = (string) $patch['expiresAt'];
        }
        if (array_key_exists('stripeCustomerId', $patch) && (string) $patch['stripeCustomerId'] !== '') {
            $sets[] = 'stripe_customer_id = ?';
            $vals[] = (string) $patch['stripeCustomerId'];
        }
        if (array_key_exists('stripeSubscriptionId', $patch) && (string) $patch['stripeSubscriptionId'] !== '') {
            $sets[] = 'stripe_subscription_id = ?';
            $vals[] = (string) $patch['stripeSubscriptionId'];
        }
        if (array_key_exists('subscriptionStatus', $patch)) {
            $sets[] = 'subscription_status = ?';
            $vals[] = (string) $patch['subscriptionStatus'];
        }
        if (array_key_exists('subscriptionCancelAtPeriodEnd', $patch)) {
            $sets[] = 'subscription_cancel_at_period_end = ?';
            $vals[] = !empty($patch['subscriptionCancelAtPeriodEnd']) ? 1 : 0;
        }
        if (array_key_exists('licenseStatus', $patch) && (string) $patch['licenseStatus'] !== '') {
            $sets[] = 'status = ?';
            $vals[] = (string) $patch['licenseStatus'];
        }
        if ($sets === []) {
            return;
        }
        $vals[] = $licenseId;
        $this->pdo->prepare('UPDATE licenses SET ' . implode(', ', $sets) . ' WHERE id = ?')->execute($vals);
    }

    public function applyStripeSubscriptionInvoicePaid(string $invoiceId, string $subscriptionId, int $amountCents, string $currency, string $expiresAtIso, string $now): bool {
        $this->ensureStripeBillingSchema();
        if ($this->hasPaymentByProviderId('stripe_invoice', $invoiceId)) {
            return false;
        }
        $licId = $this->findLicenseIdByStripeSubscriptionId($subscriptionId);
        if ($licId === null) {
            return false;
        }
        $st = $this->pdo->prepare('SELECT user_id FROM licenses WHERE id = ?');
        $st->execute([$licId]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        $userId = $row ? (string) ($row['user_id'] ?? '') : '';
        $this->pdo->beginTransaction();
        try {
            $this->pdo->prepare('UPDATE licenses SET expires_at = ?, status = ?, subscription_status = ? WHERE id = ?')
                ->execute([$expiresAtIso, 'active', 'active', $licId]);
            $payId = 'pay-' . bin2hex(random_bytes(16));
            $this->pdo->prepare('INSERT INTO payments(id, user_id, provider, provider_payment_id, amount_cents, currency, status, plan_id, license_id, metadata_json, created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?)')
                ->execute([$payId, $userId, 'stripe_invoice', $invoiceId, max(0, $amountCents), strtolower($currency ?: 'usd'), 'completed', '', $licId, json_encode(['subscriptionId' => $subscriptionId]), $now]);
            $this->pdo->commit();
            return true;
        } catch (Throwable $e) {
            $this->pdo->rollBack();
            throw $e;
        }
    }

    public function resolveManagerBearerToken(string $plainToken, string $pepper, ?string $managerAppId): ?string {
        if ($plainToken === '' || strpos($plainToken, 'bsm_') !== 0) {
            return null;
        }
        $this->ensureManagerTokensTable();
        $hash = hash('sha256', $pepper . "\x1e" . $plainToken);
        $st = $this->pdo->prepare('SELECT user_id, last_used_at, app_public_id FROM manager_connection_tokens WHERE token_hash = ?');
        $st->execute([$hash]);
        $row = $st->fetch(PDO::FETCH_ASSOC);
        if (!$row) {
            return null;
        }
        $apid = trim((string) ($row['app_public_id'] ?? ''));
        if ($apid !== '') {
            $got = trim((string) ($managerAppId ?? ''));
            if ($got === '' || !hash_equals($apid, $got)) {
                return null;
            }
        }
        $uid = (string) ($row['user_id'] ?? '');
        if ($uid === '') {
            return null;
        }
        $lastUsed = $row['last_used_at'] ?? null;
        $shouldTouch = $lastUsed === null || $lastUsed === '' || strtotime((string) $lastUsed) < time() - 3600;
        if ($shouldTouch) {
            $this->pdo->prepare('UPDATE manager_connection_tokens SET last_used_at = ? WHERE token_hash = ?')->execute([$this->isoUtc(), $hash]);
        }
        return $uid;
    }
}
