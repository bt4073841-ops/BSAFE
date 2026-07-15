<?php
/**
 * JSON file storage for BSAFE licensing. No PDO/SQLite required.
 * Uses per-table sharded files: index in _index.json, data in table_1.json, table_2.json, ...
 * When a table exceeds maxRecordsPerShard, new shards are added. flock on .lock for consistency.
 * Implements LicensingStorageInterface for easy swap to SQLite/MySQL/Postgres/Mongo.
 */
declare(strict_types=1);

require_once __DIR__ . '/includes/storage_interface.php';

/** Default table list; used for index init and default data shape. */
function _json_store_table_names(): array {
    return [
        'users', 'licenses', 'activations', 'user_profiles', 'admin_users', 'releases',
        'signup_pending', 'email_challenges', 'external_identities', 'machine_inventory',
        'site_settings', 'update_events', 'payments', 'activity_log', 'activity_summary', 'audit_log', 'alerts',
        'renewal_reminders', 'manager_connection_tokens',
    ];
}

/**
 * Multi-file table storage: one index file and one or more shard files per table.
 * Index: _index.json { "maxRecordsPerShard": N, "tables": { "users": ["users_1.json"], ... } }
 * Shards: users_1.json, users_2.json, ... each holds a JSON array of rows.
 */
class TableStorage {
    private string $dir;
    private string $indexPath;
    private string $lockPath;
    private int $maxRecordsPerShard;

    public function __construct(string $dataDir, int $maxRecordsPerShard = 1000) {
        $this->dir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
        $this->indexPath = $this->dir . DIRECTORY_SEPARATOR . '_index.json';
        $this->lockPath = $this->dir . DIRECTORY_SEPARATOR . '.lock';
        $this->maxRecordsPerShard = max(100, $maxRecordsPerShard);
    }

    private function ensureDir(): void {
        if (!is_dir($this->dir)) {
            @mkdir($this->dir, 0755, true);
        }
    }

    /**
     * Validate a shard filename. Defends against a tampered or malicious
     * _index.json that could otherwise cause us to read or write into
     * ../includes/foo.php, /etc/passwd, etc. Legit shape:
     * <known_table>_<positiveInt>.json with no slashes / dots / nulls.
     */
    private function isValidShardName(string $name): bool {
        if ($name === '' || strlen($name) > 128) {
            return false;
        }
        if (strpbrk($name, "/\\\0:") !== false) {
            return false;
        }
        if (!preg_match('/^([a-z0-9_]+)_(\d+)\.json$/', $name, $m)) {
            return false;
        }
        $num = (int) $m[2];
        if ($num < 1 || $num > 100000) {
            return false;
        }
        return in_array($m[1], _json_store_table_names(), true);
    }

    /**
     * Build a validated absolute path to a shard. Throws if the shard name is
     * unsafe or the resolved path escapes $this->dir. The shard file may not
     * exist yet, so we validate via the (existing) parent directory.
     */
    private function shardPath(string $name): string {
        if ($name !== '_index.json' && !$this->isValidShardName($name)) {
            throw new RuntimeException('storage_json: refusing unsafe shard name: ' . $name);
        }
        $this->ensureDir();
        $dirReal = realpath($this->dir);
        if ($dirReal === false) {
            $dirReal = $this->dir;
        }
        $candidate = $dirReal . DIRECTORY_SEPARATOR . $name;
        $prefix = rtrim($dirReal, DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR;
        if (strncmp($candidate, $prefix, strlen($prefix)) !== 0) {
            throw new RuntimeException('storage_json: shard path escapes data dir: ' . $name);
        }
        return $candidate;
    }

    /**
     * Atomic writer: write to a sibling temp file then rename over the
     * destination. Prevents readers from observing partial writes after a
     * crash mid-write. Windows rename() cannot replace existing files, so we
     * unlink first there; the surrounding flock on .lock keeps it safe.
     */
    private function atomicWrite(string $path, string $contents): void {
        $dir = dirname($path);
        if (!is_dir($dir)) {
            @mkdir($dir, 0755, true);
        }
        $tmp = @tempnam($dir, '.bsj_');
        if ($tmp === false) {
            $written = @file_put_contents($path, $contents, LOCK_EX);
            if ($written === false) {
                throw new RuntimeException('storage_json: failed to write ' . $path);
            }
            @chmod($path, 0640);
            return;
        }
        $bytes = @file_put_contents($tmp, $contents);
        if ($bytes === false || $bytes !== strlen($contents)) {
            @unlink($tmp);
            throw new RuntimeException('storage_json: failed to write temp shard ' . $tmp);
        }
        if (PHP_OS_FAMILY === 'Windows' && is_file($path)) {
            @unlink($path);
        }
        if (!@rename($tmp, $path)) {
            if (!@copy($tmp, $path)) {
                @unlink($tmp);
                throw new RuntimeException('storage_json: failed to rename ' . $tmp . ' -> ' . $path);
            }
            @unlink($tmp);
        }
        @chmod($path, 0640);
    }

    private function readIndex(): array {
        if (!is_file($this->indexPath)) {
            return ['maxRecordsPerShard' => $this->maxRecordsPerShard, 'tables' => []];
        }
        $raw = @file_get_contents($this->indexPath);
        $idx = $raw ? json_decode($raw, true) : null;
        return is_array($idx) ? $idx : ['maxRecordsPerShard' => $this->maxRecordsPerShard, 'tables' => []];
    }

    private function writeIndex(array $index): void {
        $this->ensureDir();
        $this->atomicWrite(
            $this->indexPath,
            (string) json_encode($index, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES)
        );
    }

    /** Ensure index has all tables (empty shards if missing). Call when holding exclusive lock. */
    private function ensureIndex(array $index): array {
        $tables = $index['tables'] ?? [];
        $maxPerShard = (int)($index['maxRecordsPerShard'] ?? $this->maxRecordsPerShard);
        $index['maxRecordsPerShard'] = $maxPerShard;
        foreach (_json_store_table_names() as $table) {
            if (isset($tables[$table]) && is_array($tables[$table]) && $tables[$table] !== []) {
                continue;
            }
            $tables[$table] = [$table . '_1.json'];
            $shardPath = $this->shardPath($table . '_1.json');
            if (!is_file($shardPath)) {
                $this->atomicWrite($shardPath, "[]");
            }
        }
        $index['tables'] = $tables;
        return $index;
    }

    /** Migrate legacy data.json into table shards if present. Call when holding exclusive lock. */
    private function migrateLegacyData(array $index): array {
        $legacyPath = $this->dir . DIRECTORY_SEPARATOR . 'data.json';
        if (!is_file($legacyPath)) {
            return $this->ensureIndex($index);
        }
        $raw = @file_get_contents($legacyPath);
        $data = $raw ? json_decode($raw, true) : null;
        if (!is_array($data)) {
            return $this->ensureIndex($index);
        }
        $tables = [];
        $maxPerShard = (int)($index['maxRecordsPerShard'] ?? $this->maxRecordsPerShard);
        foreach (_json_store_table_names() as $table) {
            $rows = isset($data[$table]) && is_array($data[$table]) ? $data[$table] : [];
            if ($rows === []) {
                $tables[$table] = [$table . '_1.json'];
                $shardPath = $this->shardPath($table . '_1.json');
                $this->atomicWrite($shardPath, "[]");
                continue;
            }
            $chunks = array_chunk($rows, $maxPerShard);
            $shards = [];
            foreach ($chunks as $i => $chunk) {
                $num = $i + 1;
                $name = $table . '_' . $num . '.json';
                $shards[] = $name;
                $path = $this->shardPath($name);
                $this->atomicWrite($path, (string) json_encode($chunk, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES));
            }
            $tables[$table] = $shards;
        }
        $index['tables'] = $tables;
        $this->writeIndex($index);
        @unlink($legacyPath);
        return $index;
    }

    /** Load one table from its shards (read-only; no migration). */
    public function loadTable(string $table): array {
        $this->ensureDir();
        $index = $this->readIndex();
        $shards = $index['tables'][$table] ?? null;
        if (!is_array($shards) || $shards === []) {
            return [];
        }
        return $this->loadTableUnlocked($table, $index);
    }

    /** Load all tables. Uses shared lock so reads are consistent. Does not run migration (mutation does). */
    public function loadAll(): array {
        $this->ensureDir();
        $index = $this->readIndex();
        if (!isset($index['tables']) || $index['tables'] === []) {
            $legacyPath = $this->dir . DIRECTORY_SEPARATOR . 'data.json';
            if (is_file($legacyPath)) {
                $raw = @file_get_contents($legacyPath);
                $data = $raw ? json_decode($raw, true) : null;
                if (is_array($data)) {
                    $default = array_fill_keys(_json_store_table_names(), []);
                    return array_merge($default, $data);
                }
            }
            return array_fill_keys(_json_store_table_names(), []);
        }
        $fp = @fopen($this->lockPath, 'cb');
        if ($fp === false) {
            throw new RuntimeException('Cannot open lock file');
        }
        flock($fp, LOCK_SH);
        try {
            $index = $this->readIndex();
            $default = array_fill_keys(_json_store_table_names(), []);
            foreach (array_keys($default) as $table) {
                $default[$table] = $this->loadTableUnlocked($table, $index);
            }
            return $default;
        } finally {
            flock($fp, LOCK_UN);
            fclose($fp);
        }
    }

    private function loadTableUnlocked(string $table, array $index): array {
        $shards = $index['tables'][$table] ?? [];
        if (!is_array($shards)) {
            return [];
        }
        $rows = [];
        foreach ($shards as $name) {
            if (!is_string($name) || !$this->isValidShardName($name)) {
                error_log('storage_json: ignoring invalid shard name in index: ' . var_export($name, true));
                continue;
            }
            try {
                $path = $this->shardPath($name);
            } catch (Throwable $e) {
                error_log('storage_json: ' . $e->getMessage());
                continue;
            }
            if (!is_file($path)) {
                continue;
            }
            $raw = file_get_contents($path);
            $chunk = $raw ? json_decode($raw, true) : null;
            if (is_array($chunk)) {
                foreach ($chunk as $row) {
                    $rows[] = $row;
                }
            }
        }
        return $rows;
    }

    /** Save one table; split into multiple shards if over maxRecordsPerShard. */
    public function saveTable(string $table, array $rows, array $index): array {
        $maxPerShard = (int)($index['maxRecordsPerShard'] ?? $this->maxRecordsPerShard);
        $chunks = array_chunk($rows, $maxPerShard);
        $shards = [];
        foreach ($chunks as $i => $chunk) {
            $num = $i + 1;
            $name = $table . '_' . $num . '.json';
            $shards[] = $name;
            $path = $this->shardPath($name);
            $this->atomicWrite($path, (string) json_encode($chunk, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES));
        }
        $oldShards = $index['tables'][$table] ?? [];
        foreach (array_slice($oldShards, count($shards)) as $oldName) {
            if (!is_string($oldName) || !$this->isValidShardName($oldName)) {
                continue;
            }
            try {
                $oldPath = $this->shardPath($oldName);
            } catch (Throwable $e) {
                continue;
            }
            if (is_file($oldPath)) {
                @unlink($oldPath);
            }
        }
        $index['tables'][$table] = $shards;
        return $index;
    }

    /** Save all tables and update index. Exclusive lock. Runs migration if index missing. */
    public function saveAll(array $data): void {
        $this->ensureDir();
        $fp = fopen($this->lockPath, 'cb');
        if ($fp === false) {
            throw new RuntimeException('Cannot open lock file');
        }
        flock($fp, LOCK_EX);
        try {
            $index = $this->readIndex();
            $index = $this->migrateLegacyData($index);
            foreach (_json_store_table_names() as $table) {
                $rows = isset($data[$table]) && is_array($data[$table]) ? $data[$table] : [];
                $index = $this->saveTable($table, $rows, $index);
            }
            $this->writeIndex($index);
        } finally {
            flock($fp, LOCK_UN);
            fclose($fp);
        }
    }

    /** Read-modify-write under exclusive lock. */
    public function mutate(callable $fn): void {
        $this->ensureDir();
        $fp = fopen($this->lockPath, 'cb');
        if ($fp === false) {
            throw new RuntimeException('Cannot open lock file');
        }
        flock($fp, LOCK_EX);
        try {
            $index = $this->readIndex();
            $index = $this->migrateLegacyData($index);
            $data = [];
            foreach (_json_store_table_names() as $table) {
                $data[$table] = $this->loadTableUnlocked($table, $index);
            }
            $data = $fn($data);
            if (!is_array($data)) {
                return;
            }
            foreach (_json_store_table_names() as $table) {
                $rows = isset($data[$table]) && is_array($data[$table]) ? $data[$table] : [];
                $index = $this->saveTable($table, $rows, $index);
            }
            $this->writeIndex($index);
        } finally {
            flock($fp, LOCK_UN);
            fclose($fp);
        }
    }
}

class JsonStore implements LicensingStorageInterface {
    private string $dir;
    private TableStorage $tables;

    public function __construct(string $dataDir, int $maxRecordsPerShard = 1000) {
        $this->dir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
        $this->tables = new TableStorage($this->dir, $maxRecordsPerShard);
    }

    private function ensureDir(): void {
        if (!is_dir($this->dir)) {
            @mkdir($this->dir, 0755, true);
        }
    }

    /** Load full data (all tables merged from shards). */
    public function load(): array {
        $this->ensureDir();
        $default = array_fill_keys(_json_store_table_names(), []);
        $loaded = $this->tables->loadAll();
        return array_merge($default, $loaded);
    }

    /** Save full data to table shards. */
    public function save(array $data): void {
        $this->ensureDir();
        $this->tables->saveAll($data);
    }

    /** Read-modify-write under one exclusive lock. */
    public function mutate(callable $fn): void {
        $this->ensureDir();
        $this->tables->mutate($fn);
    }

    public function findUserByEmail(string $email): ?array {
        $email = strtolower(trim($email));
        $data = $this->load();
        foreach ($data['users'] as $u) {
            if (strtolower((string)($u['email'] ?? '')) === $email) {
                return $u;
            }
        }
        return null;
    }

    public function findUserById(string $userId): ?array {
        $data = $this->load();
        foreach ($data['users'] as $u) {
            if (($u['id'] ?? '') === $userId) {
                return $u;
            }
        }
        return null;
    }

    public function findExternalIdentity(string $provider, string $providerSub): ?array {
        $provider = strtolower(trim($provider));
        $providerSub = trim($providerSub);
        $data = $this->load();
        foreach ($data['external_identities'] ?? [] as $e) {
            if (strtolower((string) ($e['provider'] ?? '')) === $provider && (string) ($e['provider_sub'] ?? '') === $providerSub) {
                return $e;
            }
        }
        return null;
    }

    public function upsertExternalIdentity(string $id, string $userId, string $provider, string $providerSub, string $email, string $now): void {
        $provider = strtolower(trim($provider));
        $providerSub = trim($providerSub);
        $email = strtolower(trim($email));
        $this->mutate(function (array $data) use ($id, $userId, $provider, $providerSub, $email, $now) {
            $updated = false;
            foreach ($data['external_identities'] as &$e) {
                if (strtolower((string) ($e['provider'] ?? '')) === $provider && (string) ($e['provider_sub'] ?? '') === $providerSub) {
                    $e['user_id'] = $userId;
                    $e['email'] = $email;
                    $e['last_login_at'] = $now;
                    $updated = true;
                    break;
                }
            }
            unset($e);
            if (!$updated) {
                $data['external_identities'][] = [
                    'id' => $id,
                    'user_id' => $userId,
                    'provider' => $provider,
                    'provider_sub' => $providerSub,
                    'email' => $email,
                    'created_at' => $now,
                    'last_login_at' => $now,
                ];
            }
            return $data;
        });
    }

    public function listOrphanedExternalIdentities(): array {
        $data = $this->load();
        $userIds = [];
        foreach ($data['users'] ?? [] as $u) {
            $uid = trim((string) ($u['id'] ?? ''));
            if ($uid !== '') {
                $userIds[$uid] = true;
            }
        }
        $out = [];
        foreach ($data['external_identities'] ?? [] as $e) {
            $uid = trim((string) ($e['user_id'] ?? ''));
            if ($uid === '' || !isset($userIds[$uid])) {
                $out[] = $e;
            }
        }
        usort($out, static function (array $a, array $b): int {
            return strcmp((string) ($b['last_login_at'] ?? ''), (string) ($a['last_login_at'] ?? ''));
        });
        return $out;
    }

    public function getUserMfaEnabled(string $userId): bool {
        $data = $this->load();
        foreach ($data['user_profiles'] ?? [] as $p) {
            if (($p['user_id'] ?? '') === $userId) {
                return !empty($p['mfa_email_enabled']);
            }
        }
        return false;
    }

    public function getUserMustChangePassword(string $userId): bool {
        $data = $this->load();
        foreach ($data['user_profiles'] ?? [] as $p) {
            if (($p['user_id'] ?? '') === $userId) {
                return !empty($p['must_change_password']);
            }
        }
        return false;
    }

    public function setUserMustChangePassword(string $userId, bool $must, string $now): void {
        $this->mutate(function (array $data) use ($userId, $must, $now) {
            $found = false;
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['must_change_password'] = $must ? 1 : 0;
                    $p['updated_at'] = $now;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['user_profiles'][] = ['user_id' => $userId, 'full_name' => '', 'company_name' => '', 'mfa_email_enabled' => 0, 'must_change_password' => $must ? 1 : 0, 'created_at' => $now, 'updated_at' => $now];
            }
            return $data;
        });
    }

    public function setUserMfaEnabled(string $userId, bool $enabled, string $now): void {
        $this->mutate(function (array $data) use ($userId, $enabled, $now) {
            $found = false;
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['mfa_email_enabled'] = $enabled ? 1 : 0;
                    if ($enabled) {
                        $p['totp_enabled'] = 0;
                        $p['totp_secret'] = '';
                        $p['totp_backup_codes'] = [];
                    }
                    $p['updated_at'] = $now;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['user_profiles'][] = ['user_id' => $userId, 'full_name' => '', 'company_name' => '', 'mfa_email_enabled' => $enabled ? 1 : 0, 'totp_enabled' => 0, 'totp_secret' => '', 'totp_backup_codes' => [], 'created_at' => $now, 'updated_at' => $now];
            }
            return $data;
        });
    }

    public function getUserMfa(string $userId): array {
        $data = $this->load();
        foreach ($data['user_profiles'] ?? [] as $p) {
            if (($p['user_id'] ?? '') === $userId) {
                $codes = $p['totp_backup_codes'] ?? [];
                if (is_string($codes)) {
                    $codes = json_decode($codes, true);
                }
                return [
                    'email_enabled'     => !empty($p['mfa_email_enabled']),
                    'totp_enabled'      => !empty($p['totp_enabled']),
                    'totp_secret'       => (string) ($p['totp_secret'] ?? ''),
                    'totp_backup_codes' => is_array($codes) ? array_values($codes) : [],
                ];
            }
        }
        return ['email_enabled' => false, 'totp_enabled' => false, 'totp_secret' => '', 'totp_backup_codes' => []];
    }

    public function setUserTotp(string $userId, string $secretEnc, bool $enabled, array $backupCodeHashes, string $now): void {
        $this->mutate(function (array $data) use ($userId, $secretEnc, $enabled, $backupCodeHashes, $now) {
            $found = false;
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['totp_secret'] = $secretEnc;
                    $p['totp_enabled'] = $enabled ? 1 : 0;
                    $p['totp_backup_codes'] = array_values($backupCodeHashes);
                    // Single primary MFA method: enabling authenticator disables email MFA.
                    if ($enabled) {
                        $p['mfa_email_enabled'] = 0;
                    }
                    $p['updated_at'] = $now;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['user_profiles'][] = ['user_id' => $userId, 'full_name' => '', 'company_name' => '', 'mfa_email_enabled' => 0, 'totp_secret' => $secretEnc, 'totp_enabled' => $enabled ? 1 : 0, 'totp_backup_codes' => array_values($backupCodeHashes), 'created_at' => $now, 'updated_at' => $now];
            }
            return $data;
        });
    }

    public function setUserTotpBackupCodes(string $userId, array $backupCodeHashes, string $now): void {
        $this->mutate(function (array $data) use ($userId, $backupCodeHashes, $now) {
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['totp_backup_codes'] = array_values($backupCodeHashes);
                    $p['updated_at'] = $now;
                    break;
                }
            }
            return $data;
        });
    }

    public function disableUserTotp(string $userId, string $now): void {
        $this->mutate(function (array $data) use ($userId, $now) {
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['totp_secret'] = '';
                    $p['totp_enabled'] = 0;
                    $p['totp_backup_codes'] = [];
                    $p['updated_at'] = $now;
                    break;
                }
            }
            return $data;
        });
    }

    public function getLicenseByKey(string $key): ?array {
        $data = $this->load();
        foreach ($data['licenses'] as $l) {
            if (($l['license_key'] ?? '') === $key) {
                return [
                    'id' => $l['id'] ?? '',
                    'userId' => $l['user_id'] ?? '',
                    'planId' => $l['plan_id'] ?? '',
                    'status' => $l['status'] ?? '',
                    'seatLimit' => (int)($l['seat_limit'] ?? 0),
                    'expiresAt' => $l['expires_at'] ?? '',
                    'licenseKey' => $l['license_key'] ?? '',
                ];
            }
        }
        return null;
    }

    public function getLicenseById(string $id): ?array {
        $data = $this->load();
        foreach ($data['licenses'] as $l) {
            if (($l['id'] ?? '') === $id) {
                return [
                    'id' => $l['id'] ?? '',
                    'userId' => $l['user_id'] ?? '',
                    'planId' => $l['plan_id'] ?? '',
                    'status' => $l['status'] ?? '',
                    'seatLimit' => (int)($l['seat_limit'] ?? 0),
                    'expiresAt' => $l['expires_at'] ?? '',
                    'licenseKey' => $l['license_key'] ?? '',
                ];
            }
        }
        return null;
    }

    public function hasActivation(string $licenseId, string $machineId): bool {
        $data = $this->load();
        foreach ($data['activations'] as $a) {
            if (($a['license_id'] ?? '') === $licenseId && ($a['machine_id'] ?? '') === $machineId) {
                return true;
            }
        }
        return false;
    }

    public function getActivation(string $licenseId, string $machineId): ?array {
        $data = $this->load();
        foreach ($data['activations'] as $a) {
            if (($a['license_id'] ?? '') === $licenseId && ($a['machine_id'] ?? '') === $machineId) {
                return ['machineName' => $a['machine_name'] ?? ''];
            }
        }
        return null;
    }

    public function touchActivationWithSeatLimit(string $licenseId, string $machineId, string $machineName, int $seatLimit, string $now): array {
        $result = ['ok' => false, 'existed' => false, 'seatLimitHit' => false];
        $this->mutate(function (array $data) use ($licenseId, $machineId, $machineName, $seatLimit, $now, &$result) {
            $idx = null;
            foreach ($data['activations'] as $i => $a) {
                if (($a['license_id'] ?? '') === $licenseId && ($a['machine_id'] ?? '') === $machineId) {
                    $idx = $i;
                    break;
                }
            }
            if ($idx !== null) {
                $data['activations'][$idx]['last_seen_at'] = $now;
                $data['activations'][$idx]['machine_name'] = $machineName;
                $result = ['ok' => true, 'existed' => true, 'seatLimitHit' => false];
                return $data;
            }
            $count = 0;
            foreach ($data['activations'] as $a) {
                if (($a['license_id'] ?? '') === $licenseId) $count++;
            }
            if ($count >= $seatLimit) {
                $result = ['ok' => false, 'existed' => false, 'seatLimitHit' => true];
                return $data;
            }
            $data['activations'][] = [
                'id' => 'act-' . bin2hex(random_bytes(16)),
                'license_id' => $licenseId,
                'machine_id' => $machineId,
                'machine_name' => $machineName,
                'created_at' => $now,
                'last_seen_at' => $now,
            ];
            $result = ['ok' => true, 'existed' => false, 'seatLimitHit' => false];
            return $data;
        });
        return $result;
    }

    public function touchActivation(string $licenseId, string $machineId, string $machineName, string $now): void {
        $this->mutate(function (array $data) use ($licenseId, $machineId, $machineName, $now) {
            foreach ($data['activations'] as &$a) {
                if (($a['license_id'] ?? '') === $licenseId && ($a['machine_id'] ?? '') === $machineId) {
                    $a['last_seen_at'] = $now;
                    $a['machine_name'] = $machineName;
                    break;
                }
            }
            return $data;
        });
    }

    public function getLicenseOwner(string $licenseId): ?string {
        $data = $this->load();
        foreach ($data['licenses'] as $l) {
            if (($l['id'] ?? '') === $licenseId) {
                return $l['user_id'] ?? null;
            }
        }
        return null;
    }

    public function upsertMachineInventory(string $id, string $userId, string $licenseId, string $machineId, string $machineName, string $now): void {
        $this->mutate(function (array $data) use ($id, $userId, $licenseId, $machineId, $machineName, $now) {
            $found = false;
            foreach ($data['machine_inventory'] as &$m) {
                if (($m['license_id'] ?? '') === $licenseId && ($m['machine_id'] ?? '') === $machineId) {
                    $m['machine_name'] = $machineName;
                    $m['last_seen_at'] = $now;
                    $m['status'] = 'active';
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['machine_inventory'][] = [
                    'id' => $id, 'user_id' => $userId, 'license_id' => $licenseId, 'machine_id' => $machineId,
                    'machine_name' => $machineName, 'first_seen_at' => $now, 'last_seen_at' => $now, 'status' => 'active',
                ];
            }
            return $data;
        });
    }

    public function getSiteSetting(string $key): ?string {
        $data = $this->load();
        $settings = $data['site_settings'] ?? [];
        if (!is_array($settings)) return null;
        foreach ($settings as $s) {
            if (($s['key'] ?? '') === $key) {
                $v = $s['value'] ?? null;
                return $v !== null ? (string) $v : null;
            }
        }
        return null;
    }

    public function upsertSiteSetting(string $key, string $value, string $now): void {
        $this->mutate(function (array $data) use ($key, $value, $now) {
            $found = false;
            foreach ($data['site_settings'] as &$s) {
                if (($s['key'] ?? '') === $key) {
                    $s['value'] = $value;
                    $s['updated_at'] = $now;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['site_settings'][] = ['key' => $key, 'value' => $value, 'updated_at' => $now];
            }
            return $data;
        });
    }

    public function getPublishedRelease(string $channel = 'stable', string $productType = 'agent'): ?array {
        $data = $this->load();
        $pt = strtolower($productType ?: 'agent');
        $candidates = [];
        foreach ($data['releases'] as $r) {
            $rpt = strtolower($r['product_type'] ?? 'agent');
            if (($r['channel'] ?? '') === $channel && $rpt === $pt && !empty($r['published'])) {
                $candidates[] = $r;
            }
        }
        usort($candidates, function ($a, $b) {
            return strcmp($b['published_at'] ?? $b['created_at'] ?? '', $a['published_at'] ?? $a['created_at'] ?? '');
        });
        $row = $candidates[0] ?? null;
        if (!$row) return null;
        return [
            'id' => $row['id'] ?? '',
            'version' => $row['version'] ?? '',
            'channel' => $row['channel'] ?? '',
            'productType' => $row['product_type'] ?? 'agent',
            'downloadUrl' => $row['download_url'] ?? '',
            'sha256' => $row['sha256'] ?? '',
            'notes' => $row['notes'] ?? '',
            'minVersion' => $row['min_version'] ?? '',
            'rolloutPercent' => (int)($row['rollout_percent'] ?? 100),
            'published' => (int)($row['published'] ?? 0),
            'createdAt' => $row['created_at'] ?? '',
            'publishedAt' => $row['published_at'] ?? '',
        ];
    }

    public function addUpdateEvent(array $evt): void {
        $this->mutate(function (array $data) use ($evt) {
            $data['update_events'][] = [
                'id' => $evt['id'] ?? '',
                'license_id' => $evt['licenseId'] ?? '',
                'machine_id' => $evt['machineId'] ?? '',
                'event_type' => $evt['eventType'] ?? '',
                'status' => $evt['status'] ?? '',
                'from_version' => $evt['fromVersion'] ?? '',
                'to_version' => $evt['toVersion'] ?? '',
                'correlation_id' => $evt['correlationId'] ?? '',
                'error_code' => $evt['errorCode'] ?? '',
                'error_message' => $evt['errorMessage'] ?? '',
                'detail_json' => $evt['detailJson'] ?? '{}',
                'created_at' => $evt['createdAt'] ?? gmdate('Y-m-d\TH:i:s\Z'),
            ];
            return $data;
        });
    }

    public function listUpdateEvents(int $limit = 100, int $offset = 0): array {
        $limit = max(1, min(500, $limit));
        $offset = max(0, $offset);
        $data = $this->load();
        $events = $data['update_events'] ?? [];
        usort($events, static function ($a, $b) {
            return strcmp((string) ($b['created_at'] ?? ''), (string) ($a['created_at'] ?? ''));
        });
        $slice = array_slice($events, $offset, $limit);
        return array_map(static function ($row) {
            return [
                'id' => $row['id'] ?? '',
                'licenseId' => $row['license_id'] ?? '',
                'machineId' => $row['machine_id'] ?? '',
                'eventType' => $row['event_type'] ?? '',
                'status' => $row['status'] ?? '',
                'fromVersion' => $row['from_version'] ?? '',
                'toVersion' => $row['to_version'] ?? '',
                'correlationId' => $row['correlation_id'] ?? '',
                'errorCode' => $row['error_code'] ?? '',
                'errorMessage' => $row['error_message'] ?? '',
                'detailJson' => $row['detail_json'] ?? '{}',
                'createdAt' => $row['created_at'] ?? '',
            ];
        }, $slice);
    }

    public function insertSignupPending(string $ticket, string $email, string $pwHash, string $fullName, int $expiresEpoch, string $now, string $agreementVersion): void {
        $this->mutate(function (array $data) use ($ticket, $email, $pwHash, $fullName, $expiresEpoch, $now, $agreementVersion) {
            $data['signup_pending'][] = [
                'ticket' => $ticket, 'email' => $email, 'password_hash' => $pwHash, 'full_name' => $fullName,
                'expires_epoch' => $expiresEpoch, 'created_at' => $now, 'terms_accepted' => 1, 'terms_version' => $agreementVersion,
            ];
            return $data;
        });
    }

    public function insertEmailChallenge(string $id, string $ticket, string $purpose, string $email, string $userId, string $codeHash, int $expiresEpoch, string $now): void {
        $this->mutate(function (array $data) use ($id, $ticket, $purpose, $email, $userId, $codeHash, $expiresEpoch, $now) {
            $data['email_challenges'][] = [
                'id' => $id, 'ticket' => $ticket, 'purpose' => $purpose, 'email' => $email, 'user_id' => $userId,
                'code_hash' => $codeHash, 'expires_epoch' => $expiresEpoch, 'created_at' => $now, 'consumed' => 0,
            ];
            return $data;
        });
    }

    public function getEmailChallenge(string $ticket, string $purpose): ?array {
        $data = $this->load();
        $now = time();
        foreach ($data['email_challenges'] as $c) {
            if (($c['ticket'] ?? '') === $ticket && ($c['purpose'] ?? '') === $purpose && empty($c['consumed'])) {
                if (isset($c['expires_epoch']) && (int)$c['expires_epoch'] < $now) continue;
                return $c;
            }
        }
        return null;
    }

    public function getSignupPending(string $ticket): ?array {
        $data = $this->load();
        foreach ($data['signup_pending'] as $p) {
            if (($p['ticket'] ?? '') === $ticket) {
                return $p;
            }
        }
        return null;
    }

    public function createUserFromSignup(string $uid, array $pending, string $now): void {
        $ticket = $pending['ticket'] ?? '';
        $pwHash = $pending['password_hash'] ?? $pending['passwordHash'] ?? '';
        $this->mutate(function (array $data) use ($uid, $pending, $now, $ticket, $pwHash) {
            $data['users'][] = [
                'id' => $uid, 'email' => $pending['email'] ?? '', 'password_hash' => $pwHash,
                'created_at' => $now, 'terms_accepted_at' => $now, 'terms_version' => $pending['terms_version'] ?? 'UA-2026-02-19', 'account_status' => 'active', 'user_type' => 'user',
            ];
            $data['user_profiles'][] = [
                'user_id' => $uid, 'full_name' => $pending['full_name'] ?? '', 'company_name' => '', 'mfa_email_enabled' => 0, 'created_at' => $now, 'updated_at' => $now,
            ];
            foreach ($data['email_challenges'] as &$c) {
                if (($c['ticket'] ?? '') === $ticket && ($c['purpose'] ?? '') === 'signup') {
                    $c['consumed'] = 1;
                }
            }
            $data['signup_pending'] = array_values(array_filter($data['signup_pending'], function ($p) use ($ticket) {
                return ($p['ticket'] ?? '') !== $ticket;
            }));
            return $data;
        });
    }

    public function consumeEmailChallenge(string $ticket, string $purpose): void {
        $this->mutate(function (array $data) use ($ticket, $purpose) {
            foreach ($data['email_challenges'] as &$c) {
                if (($c['ticket'] ?? '') === $ticket && ($c['purpose'] ?? '') === $purpose) {
                    $c['consumed'] = 1;
                    break;
                }
            }
            return $data;
        });
    }

    public function deleteSignupPending(string $ticket): void {
        $this->mutate(function (array $data) use ($ticket) {
            $data['signup_pending'] = array_values(array_filter($data['signup_pending'], function ($p) use ($ticket) {
                return ($p['ticket'] ?? '') !== $ticket;
            }));
            return $data;
        });
    }

    public function getAccountOverview(string $userId): ?array {
        $data = $this->load();
        $user = null;
        foreach ($data['users'] as $u) {
            if (($u['id'] ?? '') === $userId) { $user = $u; break; }
        }
        if (!$user) return null;
        $pro = null;
        foreach ($data['user_profiles'] as $p) {
            if (($p['user_id'] ?? '') === $userId) { $pro = $p; break; }
        }
        if (!$pro) {
            $now = gmdate('Y-m-d\TH:i:s\Z');
            $this->mutate(function (array $data) use ($userId, $now) {
                $data['user_profiles'][] = [
                    'user_id' => $userId, 'full_name' => '', 'company_name' => '',
                    'mfa_email_enabled' => 0, 'totp_enabled' => 0,
                    'timezone' => 'UTC', 'date_locale' => '',
                    'created_at' => $now, 'updated_at' => $now,
                ];
                return $data;
            });
            $data = $this->load();
            foreach ($data['user_profiles'] as $p) {
                if (($p['user_id'] ?? '') === $userId) { $pro = $p; break; }
            }
            if (!$pro) return null;
        }
        $licenses = [];
        foreach ($data['licenses'] as $l) {
            if (($l['user_id'] ?? '') === $userId) {
                $row = ['id' => $l['id'], 'licenseKey' => $l['license_key'], 'planId' => $l['plan_id'], 'status' => $l['status'], 'seatLimit' => (int)($l['seat_limit'] ?? 0), 'createdAt' => $l['created_at'] ?? '', 'expiresAt' => $l['expires_at'] ?? ''];
                $ssub = trim((string) ($l['stripe_subscription_id'] ?? ''));
                if ($ssub !== '') {
                    $row['stripeSubscriptionId'] = $ssub;
                    $row['subscriptionStatus'] = (string) ($l['subscription_status'] ?? '');
                    $row['subscriptionCancelAtPeriodEnd'] = !empty($l['subscription_cancel_at_period_end']);
                }
                $licenses[] = $row;
            }
        }
        $identities = [];
        foreach ($data['external_identities'] as $e) {
            if (($e['user_id'] ?? '') === $userId) {
                $identities[] = ['provider' => $e['provider'], 'email' => $e['email']];
            }
        }
        $licIds = array_column($licenses, 'id');
        $licKeyMap = [];
        foreach ($licenses as $l) { $licKeyMap[$l['id']] = $l['licenseKey']; }
        $machines = [];
        foreach ($data['activations'] as $a) {
            if (in_array($a['license_id'] ?? '', $licIds, true)) {
                $machines[] = [
                    'machineId' => $a['machine_id'], 'machineName' => $a['machine_name'], 'licenseId' => $a['license_id'],
                    'licenseKey' => $licKeyMap[$a['license_id']] ?? '', 'status' => 'active', 'lastSeenAt' => $a['last_seen_at'] ?? '',
                ];
            }
        }
        $lpa = !isset($user['local_password_auth']) || (int) ($user['local_password_auth'] ?? 1) !== 0;
        return [
            'profile' => [
                'email' => $user['email'],
                'full_name' => $pro['full_name'] ?? '',
                'company_name' => $pro['company_name'] ?? '',
                'mfa_email_enabled' => (bool)($pro['mfa_email_enabled'] ?? 0),
                'totp_enabled' => (bool)($pro['totp_enabled'] ?? 0),
                'timezone' => $pro['timezone'] ?? 'UTC',
                'date_locale' => $pro['date_locale'] ?? '',
                'stripeCustomerId' => trim((string) ($pro['stripe_customer_id'] ?? '')),
                'local_password_auth' => $lpa,
            ],
            'licenses' => $licenses,
            'identities' => $identities,
            'machines' => $machines,
        ];
    }

    public function upsertUserProfile(string $userId, string $fullName, string $companyName, string $now): void {
        $this->mutate(function (array $data) use ($userId, $fullName, $companyName, $now) {
            $found = false;
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['full_name'] = $fullName;
                    $p['company_name'] = $companyName;
                    $p['updated_at'] = $now;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['user_profiles'][] = ['user_id' => $userId, 'full_name' => $fullName, 'company_name' => $companyName, 'mfa_email_enabled' => 0, 'timezone' => 'UTC', 'date_locale' => '', 'created_at' => $now, 'updated_at' => $now];
            }
            return $data;
        });
    }

    public function setUserProfilePreferences(string $userId, string $timezone, string $dateLocale, string $now): void {
        $tz = trim($timezone) ?: 'UTC';
        $loc = trim($dateLocale);
        $this->mutate(function (array $data) use ($userId, $tz, $loc, $now) {
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['timezone'] = $tz;
                    $p['date_locale'] = $loc;
                    $p['updated_at'] = $now;
                    break;
                }
            }
            return $data;
        });
    }

    public function deleteActivation(string $licenseId, string $machineId): void {
        $this->mutate(function (array $data) use ($licenseId, $machineId) {
            $data['activations'] = array_values(array_filter($data['activations'], function ($a) use ($licenseId, $machineId) {
                return ($a['license_id'] ?? '') !== $licenseId || ($a['machine_id'] ?? '') !== $machineId;
            }));
            $data['machine_inventory'] = array_values(array_filter($data['machine_inventory'], function ($m) use ($licenseId, $machineId) {
                return ($m['license_id'] ?? '') !== $licenseId || ($m['machine_id'] ?? '') !== $machineId;
            }));
            return $data;
        });
    }

    public function insertLicense(string $id, string $licenseKey, string $userId, string $planId, int $seats, string $now, string $expiresAt = ''): void {
        $this->mutate(function (array $data) use ($id, $licenseKey, $userId, $planId, $seats, $now, $expiresAt) {
            $data['licenses'][] = [
                'id' => $id, 'license_key' => $licenseKey, 'user_id' => $userId, 'plan_id' => $planId,
                'status' => 'active', 'seat_limit' => $seats, 'created_at' => $now, 'expires_at' => $expiresAt ?? '',
            ];
            return $data;
        });
    }

    public function updateLicenseSeats(string $licenseId, int $seats): void {
        $seats = max(1, min(5000, $seats));
        $this->mutate(function (array $data) use ($licenseId, $seats) {
            foreach ($data['licenses'] as &$l) {
                if (($l['id'] ?? '') === $licenseId) {
                    $l['seat_limit'] = $seats;
                    break;
                }
            }
            return $data;
        });
    }

    public function updateLicensePlanAndExpiry(string $licenseId, string $planId, string $expiresAt, string $now): void {
        $lic = $this->getLicenseById($licenseId);
        if (!$lic) return;
        $currentExpires = trim((string) ($lic['expiresAt'] ?? ''));
        if ($currentExpires === '' && $expiresAt !== '') {
            throw new InvalidArgumentException('Cannot change perpetual license to subscription. Once paid for permanent, it cannot be taken away.');
        }
        $this->mutate(function (array $data) use ($licenseId, $planId, $expiresAt) {
            foreach ($data['licenses'] as &$l) {
                if (($l['id'] ?? '') === $licenseId) {
                    $l['plan_id'] = $planId;
                    $l['expires_at'] = $expiresAt ?? '';
                    break;
                }
            }
            return $data;
        });
    }

    public function countActivationsForLicense(string $licenseId): int {
        $data = $this->load();
        $count = 0;
        foreach ($data['activations'] ?? [] as $a) {
            if (($a['license_id'] ?? '') === $licenseId) $count++;
        }
        return $count;
    }

    public function hasRenewalReminderSent(string $licenseId, string $reminderType): bool {
        $data = $this->load();
        foreach ($data['renewal_reminders'] ?? [] as $r) {
            if (($r['license_id'] ?? '') === $licenseId && ($r['reminder_type'] ?? '') === $reminderType) {
                return true;
            }
        }
        return false;
    }

    public function recordRenewalReminderSent(string $licenseId, string $reminderType, string $now): void {
        $this->mutate(function (array $data) use ($licenseId, $reminderType, $now) {
            $data['renewal_reminders'] = $data['renewal_reminders'] ?? [];
            $found = false;
            foreach ($data['renewal_reminders'] as &$r) {
                if (($r['license_id'] ?? '') === $licenseId && ($r['reminder_type'] ?? '') === $reminderType) {
                    $r['sent_at'] = $now;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['renewal_reminders'][] = ['license_id' => $licenseId, 'reminder_type' => $reminderType, 'sent_at' => $now];
            }
            return $data;
        });
    }

    private function getTrialUsedPath(): string {
        return $this->dir . DIRECTORY_SEPARATOR . 'trial_used_emails.json';
    }

    public function hasTrialUsed(string $email): bool {
        $email = trim(strtolower($email));
        if ($email === '') return false;
        $path = $this->getTrialUsedPath();
        if (!is_file($path)) return false;
        $fp = @fopen($path, 'rb');
        if ($fp === false) return false;
        flock($fp, LOCK_SH);
        $raw = stream_get_contents($fp);
        flock($fp, LOCK_UN);
        fclose($fp);
        $data = json_decode($raw ?: '{}', true);
        if (!is_array($data)) return false;
        return isset($data[$email]);
    }

    public function recordTrialUsed(string $email, string $now): void {
        $email = trim(strtolower($email));
        if ($email === '') return;
        $this->ensureDir();
        $path = $this->getTrialUsedPath();
        $fp = fopen($path, 'c+b');
        if ($fp === false) return;
        flock($fp, LOCK_EX);
        $raw = stream_get_contents($fp);
        $data = is_array(json_decode($raw ?: '{}', true)) ? json_decode($raw, true) : [];
        $data[$email] = $now;
        ftruncate($fp, 0);
        rewind($fp);
        fwrite($fp, json_encode($data));
        flock($fp, LOCK_UN);
        fclose($fp);
    }

    public function claimTrialIfFirst(string $userId, string $email, string $licenseId, string $licenseKey, string $expiresAt, string $now): array {
        $email = trim(strtolower($email));
        // The JSON store has no SQL transactions, but mutate() takes an
        // exclusive flock on the whole store so the read-then-insert is
        // serialised across PHP workers. A second concurrent claim sees the
        // license and trial_used_emails row already present and returns the
        // appropriate "already used" reason.
        $result = ['claimed' => false, 'reason' => 'unknown'];
        $trialPath = $this->getTrialUsedPath();
        $this->mutate(function (array $data) use ($userId, $email, $licenseId, $licenseKey, $expiresAt, $now, $trialPath, &$result) {
            foreach ($data['licenses'] ?? [] as $lic) {
                if (($lic['user_id'] ?? '') === $userId && ($lic['plan_id'] ?? '') === 'trial') {
                    $result = ['claimed' => false, 'reason' => 'user_already_has_trial'];
                    return $data;
                }
            }
            if ($email !== '' && is_file($trialPath)) {
                $raw = @file_get_contents($trialPath);
                $usedMap = is_string($raw) ? json_decode($raw, true) : null;
                if (is_array($usedMap) && isset($usedMap[$email])) {
                    $result = ['claimed' => false, 'reason' => 'trial_already_used'];
                    return $data;
                }
            }
            $data['licenses'][] = [
                'id' => $licenseId, 'license_key' => $licenseKey, 'user_id' => $userId, 'plan_id' => 'trial',
                'status' => 'active', 'seat_limit' => 1, 'created_at' => $now, 'expires_at' => $expiresAt ?? '',
            ];
            $result = ['claimed' => true];
            return $data;
        });
        if ($result['claimed'] && $email !== '') {
            $this->recordTrialUsed($email, $now);
        }
        return $result;
    }

    public function hasPaymentByProviderId(string $provider, string $providerPaymentId): bool {
        $data = $this->load();
        $payments = $data['payments'] ?? [];
        foreach ($payments as $p) {
            if (($p['provider'] ?? '') === $provider && ($p['provider_payment_id'] ?? '') === $providerPaymentId) {
                return true;
            }
        }
        return false;
    }

    public function markStripeEventProcessedIfNew(string $eventId, string $eventType, string $now): bool {
        $eventId = trim($eventId);
        if ($eventId === '') return false;
        $file = $this->dataDir . DIRECTORY_SEPARATOR . 'stripe_processed_events.json';
        $fp = @fopen($file, 'c+');
        if (!$fp) return false;
        if (!flock($fp, LOCK_EX)) { fclose($fp); return false; }
        $raw = stream_get_contents($fp);
        $arr = $raw ? json_decode($raw, true) : [];
        if (!is_array($arr)) $arr = [];
        if (isset($arr[$eventId])) {
            flock($fp, LOCK_UN); fclose($fp);
            return false;
        }
        $arr[$eventId] = ['type' => $eventType, 'at' => $now];
        // Cap to last 5000 entries to bound disk use.
        if (count($arr) > 5000) {
            $arr = array_slice($arr, -5000, null, true);
        }
        ftruncate($fp, 0);
        rewind($fp);
        fwrite($fp, json_encode($arr));
        flock($fp, LOCK_UN);
        fclose($fp);
        return true;
    }

    public function findLicenseByStripePaymentId(string $stripeId): ?array {
        $stripeId = trim($stripeId);
        if ($stripeId === '') return null;
        $data = $this->load();
        $payments = $data['payments'] ?? [];
        $licenses = $data['licenses'] ?? [];
        foreach ($payments as $p) {
            $prov = $p['provider'] ?? '';
            if (($prov === 'stripe' || $prov === 'stripe_invoice') && ($p['provider_payment_id'] ?? '') === $stripeId) {
                $licId = (string) ($p['license_id'] ?? '');
                if ($licId === '') continue;
                foreach ($licenses as $l) {
                    if (($l['id'] ?? '') === $licId) {
                        return [
                            'id' => $l['id'] ?? '',
                            'licenseKey' => $l['license_key'] ?? $l['licenseKey'] ?? '',
                            'userId' => $l['user_id'] ?? $l['userId'] ?? '',
                            'status' => $l['status'] ?? '',
                            'paymentId' => $p['id'] ?? '',
                            'provider' => $prov,
                            'amountCents' => (int) ($p['amount_cents'] ?? 0),
                        ];
                    }
                }
            }
        }
        return null;
    }

    public function markLicenseRefunded(string $licenseId, string $reason, string $now): void {
        $data = $this->load();
        $licenses = &$data['licenses'];
        if (!is_array($licenses)) return;
        foreach ($licenses as &$l) {
            if (($l['id'] ?? '') === $licenseId) {
                $l['status'] = 'refunded';
                $l['expires_at'] = $now;
                break;
            }
        }
        unset($l);
        $this->save($data);
    }

    public function createLicenseAndPaymentIfNew(array $params): array {
        $provider = $params['paymentProvider'] ?? '';
        $providerId = $params['paymentProviderId'] ?? '';
        if ($provider === '' || $providerId === '') {
            return ['created' => false, 'licenseKey' => null];
        }
        $userId = $params['userId'] ?? '';
        $planId = $params['planId'] ?? '';
        $seatLimit = (int) ($params['seatLimit'] ?? 1);
        $amountCents = (int) ($params['amountCents'] ?? 0);
        $currency = $params['currency'] ?? 'usd';
        $now = $params['now'] ?? gmdate('Y-m-d\TH:i:s\Z');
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
        $subscriptionCancelAtPeriodEnd = !empty($params['subscriptionCancelAtPeriodEnd']);
        $newId = $params['newId'] ?? 'lic-' . bin2hex(random_bytes(16));
        $newLicenseKey = $params['newLicenseKey'] ?? bin2hex(random_bytes(16));
        $newPaymentId = $params['newPaymentId'] ?? 'pay-' . bin2hex(random_bytes(16));
        $returnExistingLicenseKey = !empty($params['returnExistingLicenseKey']);

        $result = null;
        $this->mutate(function (array $d) use ($provider, $providerId, $userId, $planId, $seatLimit, $amountCents, $currency, $now, $upgradeLicId, $metadataJson, $expiresAt, $newId, $newLicenseKey, $newPaymentId, $stripeCustomerId, $stripeSubscriptionId, $subscriptionStatus, $subscriptionCancelAtPeriodEnd, $returnExistingLicenseKey, &$result) {
            foreach ($d['payments'] ?? [] as $p) {
                if (($p['provider'] ?? '') === $provider && ($p['provider_payment_id'] ?? '') === $providerId) {
                    $existingKey = null;
                    if ($returnExistingLicenseKey) {
                        $licenseId = $p['license_id'] ?? '';
                        foreach ($d['licenses'] ?? [] as $l) {
                            if (($l['id'] ?? '') === $licenseId) { $existingKey = $l['license_key'] ?? null; break; }
                        }
                    }
                    $result = ['created' => false, 'licenseKey' => $existingKey];
                    return $d;
                }
            }
            if ($upgradeLicId !== '') {
                $lic = null;
                foreach ($d['licenses'] ?? [] as &$l) {
                    if (($l['id'] ?? '') === $upgradeLicId) { $lic = &$l; break; }
                }
                unset($l);
                if (!$lic) { $result = ['created' => false, 'licenseKey' => null]; return $d; }
                $lic['plan_id'] = $planId;
                $lic['expires_at'] = $expiresAt;
                $lic['updated_at'] = $now;
                $activationCount = 0;
                foreach ($d['activations'] ?? [] as $a) {
                    if (($a['license_id'] ?? '') === $upgradeLicId && ($a['status'] ?? '') === 'active') ++$activationCount;
                }
                if ($seatLimit >= $activationCount) $lic['seat_limit'] = $seatLimit;
                if ($stripeCustomerId !== '') {
                    $lic['stripe_customer_id'] = $stripeCustomerId;
                }
                if ($stripeSubscriptionId !== '') {
                    $lic['stripe_subscription_id'] = $stripeSubscriptionId;
                }
                if ($subscriptionStatus !== '') {
                    $lic['subscription_status'] = $subscriptionStatus;
                }
                $lic['subscription_cancel_at_period_end'] = $subscriptionCancelAtPeriodEnd ? 1 : 0;
                $licenseKey = $lic['license_key'] ?? '';
                $d['payments'][] = [
                    'id' => $newPaymentId, 'user_id' => $userId, 'provider' => $provider, 'provider_payment_id' => $providerId,
                    'amount_cents' => $amountCents, 'currency' => $currency, 'status' => 'completed', 'plan_id' => $planId,
                    'license_id' => $upgradeLicId, 'metadata_json' => $metadataJson, 'created_at' => $now,
                ];
                $result = ['created' => true, 'licenseKey' => $licenseKey];
                return $d;
            }
            $licRow = [
                'id' => $newId, 'license_key' => $newLicenseKey, 'user_id' => $userId, 'plan_id' => $planId,
                'status' => 'active', 'seat_limit' => $seatLimit, 'created_at' => $now, 'expires_at' => $expiresAt,
                'subscription_cancel_at_period_end' => $subscriptionCancelAtPeriodEnd ? 1 : 0,
            ];
            if ($stripeCustomerId !== '') {
                $licRow['stripe_customer_id'] = $stripeCustomerId;
            }
            if ($stripeSubscriptionId !== '') {
                $licRow['stripe_subscription_id'] = $stripeSubscriptionId;
            }
            if ($subscriptionStatus !== '') {
                $licRow['subscription_status'] = $subscriptionStatus;
            }
            $d['licenses'][] = $licRow;
            $d['payments'][] = [
                'id' => $newPaymentId, 'user_id' => $userId, 'provider' => $provider, 'provider_payment_id' => $providerId,
                'amount_cents' => $amountCents, 'currency' => $currency, 'status' => 'completed', 'plan_id' => $planId,
                'license_id' => $newId, 'metadata_json' => $metadataJson, 'created_at' => $now,
            ];
            $result = ['created' => true, 'licenseKey' => $newLicenseKey];
            return $d;
        });
        $out = $result ?? ['created' => false, 'licenseKey' => null];
        if (!empty($out['created']) && $stripeCustomerId !== '') {
            $this->setUserStripeCustomerId($userId, $stripeCustomerId, $now);
        }
        return $out;
    }

    /** List all licenses (for admin). */
    public function listLicenses(): array {
        $data = $this->load();
        $lic = $data['licenses'] ?? [];
        return is_array($lic) ? $lic : [];
    }

    public function deleteLicense(string $licenseId): void {
        $this->mutate(function (array $data) use ($licenseId) {
            $data['activations'] = array_values(array_filter($data['activations'] ?? [], fn ($a) => ($a['license_id'] ?? '') !== $licenseId));
            $data['machine_inventory'] = array_values(array_filter($data['machine_inventory'] ?? [], fn ($m) => ($m['license_id'] ?? '') !== $licenseId));
            $data['renewal_reminders'] = array_values(array_filter($data['renewal_reminders'] ?? [], fn ($r) => ($r['license_id'] ?? '') !== $licenseId));
            $data['payments'] = array_values(array_filter($data['payments'] ?? [], fn ($p) => ($p['license_id'] ?? '') !== $licenseId));
            $data['licenses'] = array_values(array_filter($data['licenses'] ?? [], fn ($l) => ($l['id'] ?? '') !== $licenseId));
            return $data;
        });
    }

    public function listPayments(array $opts = []): array {
        $fromDate = $opts['fromDate'] ?? null;
        $toDate = $opts['toDate'] ?? null;
        $data = $this->load();
        $payments = $data['payments'] ?? [];
        $users = [];
        foreach ($data['users'] ?? [] as $u) {
            $users[$u['id'] ?? ''] = $u['email'] ?? '';
        }
        $out = [];
        foreach ($payments as $p) {
            $created = $p['created_at'] ?? '';
            if ($fromDate && $created < $fromDate) continue;
            if ($toDate && $created > $toDate) continue;
            $meta = [];
            if (!empty($p['metadata_json'])) {
                $decoded = json_decode($p['metadata_json'], true);
                if (is_array($decoded)) $meta = $decoded;
            }
            $out[] = [
                'id' => $p['id'] ?? '',
                'userId' => $p['user_id'] ?? '',
                'email' => $users[$p['user_id'] ?? ''] ?? '',
                'provider' => $p['provider'] ?? '',
                'providerPaymentId' => $p['provider_payment_id'] ?? '',
                'amountCents' => (int) ($p['amount_cents'] ?? 0),
                'currency' => $p['currency'] ?? 'usd',
                'status' => $p['status'] ?? '',
                'planId' => $p['plan_id'] ?? '',
                'licenseId' => $p['license_id'] ?? '',
                'country' => $meta['country'] ?? null,
                'region' => $meta['region'] ?? null,
                'createdAt' => $created,
            ];
        }
        usort($out, function ($a, $b) {
            return strcmp($b['createdAt'], $a['createdAt']);
        });
        return $out;
    }

    /** List all users (for admin). */
    public function listUsers(): array {
        return $this->load()['users'];
    }

    /** List all activations (for admin). */
    public function listActivations(): array {
        return $this->load()['activations'];
    }

    /** List admin user ids. */
    public function listAdminUserIds(): array {
        $ids = [];
        foreach ($this->load()['admin_users'] as $a) {
            $ids[] = $a['user_id'] ?? '';
        }
        return $ids;
    }

    /** Grant admin to user. */
    public function grantAdmin(string $userId, string $now): void {
        $this->mutate(function (array $data) use ($userId, $now) {
            $exists = false;
            foreach ($data['admin_users'] as $a) {
                if (($a['user_id'] ?? '') === $userId) { $exists = true; break; }
            }
            if (!$exists) {
                $data['admin_users'][] = ['user_id' => $userId, 'granted_at' => $now];
            }
            return $data;
        });
    }

    /** Revoke admin from user. */
    public function revokeAdmin(string $userId): void {
        $this->mutate(function (array $data) use ($userId) {
            $data['admin_users'] = array_values(array_filter($data['admin_users'], fn ($a) => ($a['user_id'] ?? '') !== $userId));
            return $data;
        });
    }

    /** Delete user and all related data (licenses, activations, etc). */
    public function deleteUserCascade(string $userId): void {
        $this->mutate(function (array $data) use ($userId) {
            $licIds = [];
            foreach ($data['licenses'] ?? [] as $l) {
                if (($l['user_id'] ?? '') === $userId) $licIds[] = $l['id'] ?? '';
            }
            $data['activations'] = array_values(array_filter($data['activations'] ?? [], fn ($a) => !in_array($a['license_id'] ?? '', $licIds, true)));
            $data['machine_inventory'] = array_values(array_filter($data['machine_inventory'] ?? [], fn ($m) => ($m['user_id'] ?? '') !== $userId && !in_array($m['license_id'] ?? '', $licIds, true)));
            $data['renewal_reminders'] = array_values(array_filter($data['renewal_reminders'] ?? [], fn ($r) => !in_array($r['license_id'] ?? '', $licIds, true)));
            $data['licenses'] = array_values(array_filter($data['licenses'] ?? [], fn ($l) => ($l['user_id'] ?? '') !== $userId));
            $data['payments'] = array_values(array_filter($data['payments'] ?? [], fn ($p) => ($p['user_id'] ?? '') !== $userId));
            $data['external_identities'] = array_values(array_filter($data['external_identities'] ?? [], fn ($e) => ($e['user_id'] ?? '') !== $userId));
            $data['user_profiles'] = array_values(array_filter($data['user_profiles'] ?? [], fn ($p) => ($p['user_id'] ?? '') !== $userId));
            $data['admin_users'] = array_values(array_filter($data['admin_users'] ?? [], fn ($a) => ($a['user_id'] ?? '') !== $userId));
            $data['manager_connection_tokens'] = array_values(array_filter($data['manager_connection_tokens'] ?? [], fn ($t) => ($t['user_id'] ?? '') !== $userId));
            $data['users'] = array_values(array_filter($data['users'] ?? [], fn ($u) => ($u['id'] ?? '') !== $userId));
            return $data;
        });
    }

    /** Upsert release by version+channel+productType. */
    public function upsertRelease(string $id, string $version, string $channel, string $downloadUrl, string $sha256, string $notes, string $now, bool $published, string $productType = 'agent'): void {
        $pt = strtolower($productType ?: 'agent');
        $this->mutate(function (array $data) use ($id, $version, $channel, $pt, $downloadUrl, $sha256, $notes, $now, $published) {
            $found = false;
            foreach ($data['releases'] as &$r) {
                $rpt = strtolower($r['product_type'] ?? 'agent');
                if (($r['version'] ?? '') === $version && ($r['channel'] ?? '') === $channel && $rpt === $pt) {
                    $r['id'] = $id;
                    $r['download_url'] = $downloadUrl;
                    $r['sha256'] = $sha256;
                    $r['notes'] = $notes;
                    $r['published'] = $published ? 1 : 0;
                    $r['published_at'] = $published ? $now : ($r['published_at'] ?? '');
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['releases'][] = [
                    'id' => $id, 'version' => $version, 'channel' => $channel, 'product_type' => $pt, 'download_url' => $downloadUrl,
                    'sha256' => $sha256, 'notes' => $notes, 'min_version' => '', 'rollout_percent' => 100,
                    'published' => $published ? 1 : 0, 'created_at' => $now, 'published_at' => $published ? $now : '',
                ];
            }
            return $data;
        });
    }

    public function isAdmin(string $userId): bool {
        return in_array($userId, $this->listAdminUserIds(), true);
    }

    /** Create user + profile (admin CLI). */
    public function createUser(string $id, string $email, string $passwordHash, string $now, string $fullName = '', string $companyName = '', bool $localPasswordAuth = true): void {
        $this->mutate(function (array $data) use ($id, $email, $passwordHash, $now, $fullName, $companyName, $localPasswordAuth) {
            $data['users'][] = [
                'id' => $id, 'email' => $email, 'password_hash' => $passwordHash,
                'created_at' => $now, 'terms_accepted_at' => '', 'terms_version' => '', 'account_status' => 'active', 'user_type' => 'user',
                'local_password_auth' => $localPasswordAuth ? 1 : 0,
            ];
            $data['user_profiles'][] = [
                'user_id' => $id, 'full_name' => $fullName, 'company_name' => $companyName, 'mfa_email_enabled' => 0, 'created_at' => $now, 'updated_at' => $now,
            ];
            return $data;
        });
    }

    public function updateUserPassword(string $userId, string $passwordHash): void {
        $this->mutate(function (array $data) use ($userId, $passwordHash) {
            foreach ($data['users'] as &$u) {
                if (($u['id'] ?? '') === $userId) {
                    $u['password_hash'] = $passwordHash;
                    $u['local_password_auth'] = 1;
                    break;
                }
            }
            return $data;
        });
    }

    public function setUserAccountStatus(string $userId, string $status): void {
        $this->mutate(function (array $data) use ($userId, $status) {
            foreach ($data['users'] as &$u) {
                if (($u['id'] ?? '') === $userId) {
                    $u['account_status'] = $status;
                    break;
                }
            }
            return $data;
        });
    }

    public function getUserType(string $userId): string {
        $u = $this->findUserById($userId);
        $t = $u['user_type'] ?? 'user';
        return in_array($t, ['user', 'reseller', 'nonprofit'], true) ? $t : 'user';
    }

    public function setUserType(string $userId, string $userType): void {
        $t = in_array($userType, ['user', 'reseller', 'nonprofit'], true) ? $userType : 'user';
        $this->mutate(function (array $data) use ($userId, $t) {
            foreach ($data['users'] as &$u) {
                if (($u['id'] ?? '') === $userId) {
                    $u['user_type'] = $t;
                    break;
                }
            }
            return $data;
        });
    }

    /** List releases (for admin, published only). */
    public function listReleases(): array {
        $data = $this->load();
        $out = [];
        foreach ($data['releases'] as $r) {
            if (!empty($r['published'])) {
                $out[] = ['version' => $r['version'] ?? '', 'channel' => $r['channel'] ?? '', 'download_url' => $r['download_url'] ?? '', 'published_at' => $r['published_at'] ?? ''];
            }
        }
        usort($out, function ($a, $b) {
            return strcmp($b['published_at'] ?? '', $a['published_at'] ?? '');
        });
        return $out;
    }

    /** List all releases (including unpublished) for admin. */
    public function listAllReleases(): array {
        $data = $this->load();
        $out = [];
        foreach ($data['releases'] as $r) {
            $out[] = [
                'id' => $r['id'] ?? '',
                'version' => $r['version'] ?? '',
                'channel' => $r['channel'] ?? '',
                'productType' => $r['product_type'] ?? 'agent',
                'download_url' => $r['download_url'] ?? '',
                'sha256' => $r['sha256'] ?? '',
                'published_at' => $r['published_at'] ?? '',
                'published' => !empty($r['published']),
            ];
        }
        usort($out, function ($a, $b) {
            return strcmp($b['published_at'] ?? '', $a['published_at'] ?? '');
        });
        return $out;
    }

    public function deleteRelease(string $version, string $channel, string $productType = 'agent'): void {
        $pt = strtolower($productType ?: 'agent');
        $this->mutate(function (array $data) use ($version, $channel, $pt) {
            $data['releases'] = array_values(array_filter($data['releases'], function ($r) use ($version, $channel, $pt) {
                $v = $r['version'] ?? '';
                $c = $r['channel'] ?? '';
                $rpt = strtolower($r['product_type'] ?? 'agent');
                return $v !== $version || $c !== $channel || $rpt !== $pt;
            }));
            return $data;
        });
    }

    public function unpublishReleases(string $channel, string $productType = 'agent'): void {
        $pt = strtolower($productType ?: 'agent');
        $channel = trim($channel) ?: 'stable';
        $this->mutate(function (array $data) use ($channel, $pt) {
            foreach ($data['releases'] as &$r) {
                $rpt = strtolower($r['product_type'] ?? 'agent');
                $rc = trim((string) ($r['channel'] ?? ''));
                if ($rc === $channel && $rpt === $pt) {
                    $r['published'] = 0;
                    $r['published_at'] = '';
                }
            }
            return $data;
        });
    }

    public function setReleasePublished(string $version, string $channel, string $productType, bool $published): void {
        $pt = strtolower($productType ?: 'agent');
        $version = trim($version);
        $channel = trim($channel) ?: 'stable';
        if ($published) {
            $this->unpublishReleases($channel, $productType);
        }
        $now = gmdate('Y-m-d\TH:i:s\Z');
        $matched = false;
        $this->mutate(function (array $data) use ($version, $channel, $pt, $published, $now, &$matched) {
            foreach ($data['releases'] as &$r) {
                $rpt = strtolower($r['product_type'] ?? 'agent');
                $rv = trim((string) ($r['version'] ?? ''));
                $rc = trim((string) ($r['channel'] ?? ''));
                if ($rv === $version && $rc === $channel && $rpt === $pt) {
                    $r['published'] = $published ? 1 : 0;
                    $r['published_at'] = $published ? $now : '';
                    $matched = true;
                    break;
                }
            }
            return $data;
        });
        if ($published && !$matched) {
            throw new RuntimeException('Release not found or could not be published (version/channel/product).');
        }
    }

    /** Get license row by key for admin (id only). */
    public function getLicenseIdByKey(string $key): ?string {
        $lic = $this->getLicenseByKey($key);
        return $lic ? $lic['id'] : null;
    }

    public function addActivityLog(string $eventType, string $ip, string $path, string $detail, string $now): void {
        $this->mutate(function (array $data) use ($eventType, $ip, $path, $detail, $now) {
            $maxId = 0;
            foreach ($data['activity_log'] ?? [] as $r) {
                $maxId = max($maxId, (int)($r['id'] ?? 0));
            }
            $data['activity_log'][] = [
                'id' => (string)($maxId + 1),
                'created_at' => $now,
                'event_type' => $eventType,
                'ip' => substr($ip, 0, 64),
                'path' => substr($path, 0, 512),
                'detail' => substr($detail, 0, 4096),
            ];
            $log = &$data['activity_log'];
            if (count($log) > 10000) {
                usort($log, static fn ($a, $b) => strcmp($a['created_at'] ?? '', $b['created_at'] ?? ''));
                $log = array_slice($log, -8000);
                $log = array_values($log);
            }
            return $data;
        });
    }

    public function upsertActivitySummary(string $period, array $delta): void {
        $r = (int)($delta['requests'] ?? 0);
        $a = (int)($delta['attacks'] ?? 0);
        $d = (int)($delta['downloads'] ?? 0);
        $e = (int)($delta['errors'] ?? 0);
        $this->mutate(function (array $data) use ($period, $r, $a, $d, $e) {
            $found = false;
            foreach ($data['activity_summary'] ?? [] as &$row) {
                if (($row['period'] ?? '') === $period) {
                    $row['requests'] = (int)($row['requests'] ?? 0) + $r;
                    $row['attacks'] = (int)($row['attacks'] ?? 0) + $a;
                    $row['downloads'] = (int)($row['downloads'] ?? 0) + $d;
                    $row['errors'] = (int)($row['errors'] ?? 0) + $e;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                $data['activity_summary'][] = ['period' => $period, 'requests' => $r, 'attacks' => $a, 'downloads' => $d, 'errors' => $e];
            }
            return $data;
        });
    }

    public function getActivitySummary(int $hoursBack = 24): array {
        $cutoff = gmdate('Y-m-d\TH', time() - $hoursBack * 3600);
        $data = $this->load();
        $req = $atk = $dwn = $err = 0;
        foreach ($data['activity_summary'] ?? [] as $row) {
            if (($row['period'] ?? '') >= $cutoff) {
                $req += (int)($row['requests'] ?? 0);
                $atk += (int)($row['attacks'] ?? 0);
                $dwn += (int)($row['downloads'] ?? 0);
                $err += (int)($row['errors'] ?? 0);
            }
        }
        return ['requests' => $req, 'attacks' => $atk, 'downloads' => $dwn, 'errors' => $err];
    }

    public function getActivitySummaryByPeriod(int $hoursBack = 24): array {
        $cutoff = gmdate('Y-m-d\TH', time() - $hoursBack * 3600);
        $data = $this->load();
        $out = [];
        foreach ($data['activity_summary'] ?? [] as $row) {
            if (($row['period'] ?? '') >= $cutoff) {
                $out[] = ['period' => $row['period'], 'requests' => (int)($row['requests'] ?? 0), 'attacks' => (int)($row['attacks'] ?? 0), 'downloads' => (int)($row['downloads'] ?? 0), 'errors' => (int)($row['errors'] ?? 0)];
            }
        }
        usort($out, fn($a, $b) => strcmp($a['period'] ?? '', $b['period'] ?? ''));
        return $out;
    }

    public function listActivityLog(array $opts = []): array {
        $eventType = $opts['eventType'] ?? null;
        $ip = $opts['ip'] ?? null;
        $path = $opts['path'] ?? null;
        $q = trim($opts['q'] ?? '');
        $limit = min(500, max(1, (int)($opts['limit'] ?? 200)));
        $offset = max(0, (int)($opts['offset'] ?? 0));
        $data = $this->load();
        $rows = $data['activity_log'] ?? [];
        usort($rows, fn($a, $b) => strcmp((string)($b['id'] ?? '0'), (string)($a['id'] ?? '0')));
        if ($eventType) {
            $rows = array_values(array_filter($rows, fn($r) => ($r['event_type'] ?? '') === $eventType));
        }
        if ($ip && $ip !== '') {
            $rows = array_values(array_filter($rows, fn($r) => strpos((string)($r['ip'] ?? ''), $ip) !== false));
        }
        if ($path && $path !== '') {
            $rows = array_values(array_filter($rows, fn($r) => strpos((string)($r['path'] ?? ''), $path) !== false));
        }
        if ($q !== '') {
            $rows = array_values(array_filter($rows, fn($r) => strpos((string)($r['ip'] ?? ''), $q) !== false || strpos((string)($r['path'] ?? ''), $q) !== false || strpos((string)($r['detail'] ?? ''), $q) !== false));
        }
        $total = count($rows);
        $rows = array_slice($rows, $offset, $limit);
        $out = [];
        foreach ($rows as $r) {
            $out[] = ['id' => $r['id'], 'createdAt' => $r['created_at'] ?? '', 'eventType' => $r['event_type'] ?? '', 'ip' => $r['ip'] ?? '', 'path' => $r['path'] ?? '', 'detail' => $r['detail'] ?? '{}'];
        }
        return ['rows' => $out, 'total' => $total];
    }

    public function deleteActivityLogById($id): bool {
        $id = (string) $id;
        if ($id === '' || $id === '0') return false;
        $deleted = false;
        $this->mutate(function (array $data) use ($id, &$deleted) {
            $before = count($data['activity_log'] ?? []);
            $data['activity_log'] = array_values(array_filter($data['activity_log'] ?? [], fn($r) => (string)($r['id'] ?? '') !== $id));
            $deleted = count($data['activity_log'] ?? []) < $before;
            return $data;
        });
        return $deleted;
    }

    public function resetActivitySummary(int $hoursBack = 24): int {
        $cutoff = gmdate('Y-m-d\TH', time() - $hoursBack * 3600);
        $count = 0;
        $this->mutate(function (array $data) use ($cutoff, &$count) {
            $before = count($data['activity_summary'] ?? []);
            $data['activity_summary'] = array_values(array_filter($data['activity_summary'] ?? [], fn($r) => ($r['period'] ?? '') < $cutoff));
            $count = $before - count($data['activity_summary'] ?? []);
            return $data;
        });
        return $count;
    }

    public function clearAllActivityLog(): int {
        $count = 0;
        $this->mutate(function (array $data) use (&$count) {
            $count = count($data['activity_log'] ?? []);
            $data['activity_log'] = [];
            return $data;
        });
        return $count;
    }

    public function deleteActivityLogOlderThan(string $createdBeforeIso): int {
        $cut = substr($createdBeforeIso, 0, 32);
        $removed = 0;
        $this->mutate(function (array $data) use ($cut, &$removed) {
            $before = count($data['activity_log'] ?? []);
            $data['activity_log'] = array_values(array_filter($data['activity_log'] ?? [], static function ($r) use ($cut) {
                return (string) ($r['created_at'] ?? '') >= $cut;
            }));
            $removed = $before - count($data['activity_log'] ?? []);
            return $data;
        });
        return $removed;
    }

    public function deleteSecurityAuditOlderThan(string $createdBeforeIso): int {
        $cut = substr($createdBeforeIso, 0, 32);
        $removed = 0;
        $this->mutate(function (array $data) use ($cut, &$removed) {
            $before = count($data['audit_log'] ?? []);
            $data['audit_log'] = array_values(array_filter($data['audit_log'] ?? [], static function ($r) use ($cut) {
                $t = (string) ($r['event_type'] ?? '');
                $sec = strncmp($t, 'auth.', 5) === 0 || strncmp($t, 'attack.', 7) === 0;
                if (!$sec) {
                    return true;
                }
                return (string) ($r['created_at'] ?? '') >= $cut;
            }));
            $removed = $before - count($data['audit_log'] ?? []);
            return $data;
        });
        return $removed;
    }

    public function addAuditEvent(string $eventType, string $detail, string $now): void {
        $this->mutate(function (array $data) use ($eventType, $detail, $now) {
            $data['audit_log'] = $data['audit_log'] ?? [];
            $data['audit_log'][] = [
                'created_at' => $now,
                'event_type' => substr($eventType, 0, 64),
                'detail' => substr($detail, 0, 4096),
            ];
            return $data;
        });
    }

    public function listAuditEvents(string $eventTypePrefix = '', int $limit = 200): array {
        $data = $this->load();
        $rows = $data['audit_log'] ?? [];
        if ($eventTypePrefix !== '') {
            $plen = strlen($eventTypePrefix);
            $rows = array_filter($rows, fn($r) => strncmp((string)($r['event_type'] ?? ''), $eventTypePrefix, $plen) === 0);
        }
        usort($rows, fn($a, $b) => strcmp($b['created_at'] ?? '', $a['created_at'] ?? ''));
        $rows = array_slice($rows, 0, max(1, min(1000, $limit)));
        $out = [];
        foreach ($rows as $i => $r) {
            $out[] = [
                'id' => $i + 1,
                'createdAt' => $r['created_at'] ?? '',
                'eventType' => $r['event_type'] ?? '',
                'detail' => $r['detail'] ?? '',
            ];
        }
        return $out;
    }

    public function listSecurityAuditEvents(int $limit = 200): array {
        $data = $this->load();
        $rows = $data['audit_log'] ?? [];
        $lim = max(1, min(15000, $limit));
        $filtered = array_values(array_filter($rows, static function ($r) {
            $t = (string) ($r['event_type'] ?? '');
            return strncmp($t, 'auth.', 5) === 0 || strncmp($t, 'attack.', 7) === 0;
        }));
        usort($filtered, static fn ($a, $b) => strcmp($b['created_at'] ?? '', $a['created_at'] ?? ''));
        $filtered = array_slice($filtered, 0, $lim);
        $out = [];
        foreach ($filtered as $i => $r) {
            $out[] = [
                'id' => $i + 1,
                'createdAt' => $r['created_at'] ?? '',
                'eventType' => $r['event_type'] ?? '',
                'detail' => $r['detail'] ?? '',
            ];
        }
        return $out;
    }

    public function createAlert(string $id, ?string $userId, string $scope, string $type, string $severity, string $title, string $message, string $detailJson, string $now, ?string $expiresAt): void {
        $this->mutate(function (array $data) use ($id, $userId, $scope, $type, $severity, $title, $message, $detailJson, $now, $expiresAt) {
            $data['alerts'][] = [
                'id' => $id,
                'user_id' => $userId,
                'scope' => $scope,
                'type' => $type,
                'severity' => $severity,
                'title' => $title,
                'message' => $message,
                'detail_json' => $detailJson,
                'created_at' => $now,
                'read_at' => null,
                'expires_at' => $expiresAt,
            ];
            return $data;
        });
    }

    public function listAlertsForUser(string $userId, bool $isAdmin, int $limit = 50, int $offset = 0): array {
        $out = [];
        $data = $this->load();
        $rows = $data['alerts'] ?? [];
        $now = gmdate('Y-m-d\TH:i:s\Z');
        $rows = array_filter($rows, function ($r) use ($userId, $isAdmin, $now) {
            if (($r['read_at'] ?? null) !== null) return false;
            $exp = $r['expires_at'] ?? null;
            if ($exp && $exp < $now) return false;
            if ($isAdmin) {
                return ($r['user_id'] ?? '') === $userId || ($r['scope'] ?? '') === 'site';
            }
            return ($r['user_id'] ?? '') === $userId;
        });
        usort($rows, fn($a, $b) => strcmp($b['created_at'] ?? '', $a['created_at'] ?? ''));
        $rows = array_slice($rows, $offset, $limit);
        foreach ($rows as $r) {
            $out[] = [
                'id' => $r['id'], 'userId' => $r['user_id'] ?? null, 'scope' => $r['scope'] ?? 'user',
                'type' => $r['type'] ?? '', 'severity' => $r['severity'] ?? 'warning', 'title' => $r['title'] ?? '',
                'message' => $r['message'] ?? '', 'detailJson' => $r['detail_json'] ?? '{}',
                'createdAt' => $r['created_at'] ?? '', 'readAt' => $r['read_at'] ?? null, 'expiresAt' => $r['expires_at'] ?? null,
            ];
        }
        return $out;
    }

    public function countUnreadAlerts(string $userId, bool $isAdmin): int {
        $data = $this->load();
        $rows = $data['alerts'] ?? [];
        $now = gmdate('Y-m-d\TH:i:s\Z');
        $n = 0;
        foreach ($rows as $r) {
            if (($r['read_at'] ?? null) !== null) continue;
            $exp = $r['expires_at'] ?? null;
            if ($exp && $exp < $now) continue;
            if ($isAdmin) {
                if (($r['user_id'] ?? '') === $userId || ($r['scope'] ?? '') === 'site') $n++;
            } else {
                if (($r['user_id'] ?? '') === $userId) $n++;
            }
        }
        return $n;
    }

    public function markAlertRead(string $alertId, string $userId, bool $isAdmin): bool {
        $found = false;
        $this->mutate(function (array $data) use ($alertId, $userId, $isAdmin, &$found) {
            foreach ($data['alerts'] as &$r) {
                if (($r['id'] ?? '') !== $alertId) continue;
                if ($r['scope'] === 'site' && !$isAdmin) return $data;
                if (($r['user_id'] ?? '') !== '' && $r['user_id'] !== $userId && !$isAdmin) return $data;
                $r['read_at'] = gmdate('Y-m-d\TH:i:s\Z');
                $found = true;
                break;
            }
            return $data;
        });
        return $found;
    }

    public function markAllAlertsRead(string $userId, bool $isAdmin): int {
        $now = gmdate('Y-m-d\TH:i:s\Z');
        $count = 0;
        $this->mutate(function (array $data) use ($userId, $isAdmin, $now, &$count) {
            foreach ($data['alerts'] ?? [] as &$r) {
                if (($r['read_at'] ?? null) !== null) continue;
                $exp = $r['expires_at'] ?? null;
                if ($exp && $exp < $now) continue;
                if ($isAdmin) {
                    if (($r['user_id'] ?? '') === $userId || ($r['scope'] ?? '') === 'site') {
                        $r['read_at'] = $now;
                        $count++;
                    }
                } else {
                    if (($r['user_id'] ?? '') === $userId) {
                        $r['read_at'] = $now;
                        $count++;
                    }
                }
            }
            return $data;
        });
        return $count;
    }

    public function hasRecentRenewalAlert(string $userId, string $licenseId, int $hours = 24): bool {
        $cutoff = gmdate('Y-m-d\TH:i:s\Z', time() - $hours * 3600);
        $data = $this->load();
        foreach ($data['alerts'] ?? [] as $r) {
            if (($r['user_id'] ?? '') !== $userId || ($r['type'] ?? '') !== 'renewal_near') continue;
            if (($r['created_at'] ?? '') < $cutoff) continue;
            $detail = json_decode($r['detail_json'] ?? '{}', true);
            if (is_array($detail) && ($detail['licenseId'] ?? '') === $licenseId) return true;
        }
        return false;
    }

    public function listManagerConnectionTokens(string $userId): array {
        $data = $this->load();
        $out = [];
        foreach ($data['manager_connection_tokens'] ?? [] as $r) {
            if (($r['user_id'] ?? '') !== $userId) {
                continue;
            }
            $lu = $r['last_used_at'] ?? null;
            $out[] = [
                'id' => (string) ($r['id'] ?? ''),
                'appPublicId' => (string) ($r['app_public_id'] ?? ''),
                'label' => (string) ($r['label'] ?? ''),
                'createdAt' => (string) ($r['created_at'] ?? ''),
                'lastUsedAt' => ($lu !== null && $lu !== '') ? (string) $lu : null,
            ];
        }
        usort($out, static fn ($a, $b) => strcmp($b['createdAt'] ?? '', $a['createdAt'] ?? ''));
        return $out;
    }

    public function createManagerConnectionToken(string $userId, string $label, string $now, string $pepper): array {
        $id = 'mgr-' . bin2hex(random_bytes(16));
        $plain = 'bsm_' . bin2hex(random_bytes(32));
        $appPublicId = 'bsapp_' . bin2hex(random_bytes(8));
        $hash = hash('sha256', $pepper . "\x1e" . $plain);
        $this->mutate(function (array $data) use ($userId, $label, $now, $hash, $id, $appPublicId) {
            $rows = $data['manager_connection_tokens'] ?? [];
            $n = 0;
            foreach ($rows as $r) {
                if (($r['user_id'] ?? '') === $userId) {
                    $n++;
                }
            }
            if ($n >= 20) {
                throw new RuntimeException('Too many manager connection keys. Revoke one before creating another.');
            }
            $rows[] = [
                'id' => $id,
                'user_id' => $userId,
                'label' => $label,
                'app_public_id' => $appPublicId,
                'token_hash' => $hash,
                'created_at' => $now,
                'last_used_at' => null,
            ];
            $data['manager_connection_tokens'] = $rows;
            return $data;
        });
        return ['id' => $id, 'plainToken' => $plain, 'appPublicId' => $appPublicId];
    }

    public function updateManagerConnectionTokenLabel(string $userId, string $tokenId, string $label): bool {
        $updated = false;
        $this->mutate(function (array $data) use ($userId, $tokenId, $label, &$updated) {
            $rows = $data['manager_connection_tokens'] ?? [];
            foreach ($rows as &$r) {
                if (($r['id'] ?? '') === $tokenId && ($r['user_id'] ?? '') === $userId) {
                    $r['label'] = $label;
                    $updated = true;
                    break;
                }
            }
            unset($r);
            $data['manager_connection_tokens'] = $rows;
            return $data;
        });
        return $updated;
    }

    public function deleteManagerConnectionToken(string $userId, string $tokenId): bool {
        $deleted = false;
        $this->mutate(function (array $data) use ($userId, $tokenId, &$deleted) {
            $rows = $data['manager_connection_tokens'] ?? [];
            $keep = [];
            foreach ($rows as $r) {
                if (($r['id'] ?? '') === $tokenId && ($r['user_id'] ?? '') === $userId) {
                    $deleted = true;
                    continue;
                }
                $keep[] = $r;
            }
            $data['manager_connection_tokens'] = $keep;
            return $data;
        });
        return $deleted;
    }

    public function getUserStripeCustomerId(string $userId): ?string {
        $data = $this->load();
        foreach ($data['user_profiles'] ?? [] as $p) {
            if (($p['user_id'] ?? '') === $userId) {
                $c = trim((string) ($p['stripe_customer_id'] ?? ''));
                return $c !== '' ? $c : null;
            }
        }
        return null;
    }

    public function setUserStripeCustomerId(string $userId, string $customerId, string $now): void {
        $customerId = preg_replace('/[^a-zA-Z0-9_]/', '', $customerId);
        if ($customerId === '' || strpos($customerId, 'cus_') !== 0) {
            return;
        }
        $this->mutate(function (array $data) use ($userId, $customerId, $now) {
            $found = false;
            foreach ($data['user_profiles'] as &$p) {
                if (($p['user_id'] ?? '') === $userId) {
                    $p['stripe_customer_id'] = $customerId;
                    $p['updated_at'] = $now;
                    $found = true;
                    break;
                }
            }
            unset($p);
            if (!$found) {
                $data['user_profiles'][] = [
                    'user_id' => $userId, 'full_name' => '', 'company_name' => '', 'mfa_email_enabled' => 0,
                    'timezone' => 'UTC', 'date_locale' => '', 'stripe_customer_id' => $customerId,
                    'created_at' => $now, 'updated_at' => $now,
                ];
            }
            return $data;
        });
    }

    public function findLicenseIdByStripeSubscriptionId(string $subscriptionId): ?string {
        $subscriptionId = preg_replace('/[^a-zA-Z0-9_]/', '', $subscriptionId);
        if ($subscriptionId === '') {
            return null;
        }
        $data = $this->load();
        foreach ($data['licenses'] ?? [] as $l) {
            if (trim((string) ($l['stripe_subscription_id'] ?? '')) === $subscriptionId) {
                $id = (string) ($l['id'] ?? '');
                return $id !== '' ? $id : null;
            }
        }
        return null;
    }

    public function patchLicenseStripeBilling(string $licenseId, array $patch, string $now): void {
        $this->mutate(function (array $data) use ($licenseId, $patch, $now) {
            foreach ($data['licenses'] as &$l) {
                if (($l['id'] ?? '') !== $licenseId) {
                    continue;
                }
                if (array_key_exists('expiresAt', $patch)) {
                    $l['expires_at'] = (string) $patch['expiresAt'];
                }
                if (array_key_exists('stripeCustomerId', $patch) && (string) $patch['stripeCustomerId'] !== '') {
                    $l['stripe_customer_id'] = (string) $patch['stripeCustomerId'];
                }
                if (array_key_exists('stripeSubscriptionId', $patch) && (string) $patch['stripeSubscriptionId'] !== '') {
                    $l['stripe_subscription_id'] = (string) $patch['stripeSubscriptionId'];
                }
                if (array_key_exists('subscriptionStatus', $patch)) {
                    $l['subscription_status'] = (string) $patch['subscriptionStatus'];
                }
                if (array_key_exists('subscriptionCancelAtPeriodEnd', $patch)) {
                    $l['subscription_cancel_at_period_end'] = !empty($patch['subscriptionCancelAtPeriodEnd']) ? 1 : 0;
                }
                if (array_key_exists('licenseStatus', $patch) && (string) $patch['licenseStatus'] !== '') {
                    $l['status'] = (string) $patch['licenseStatus'];
                }
                $l['updated_at'] = $now;
                break;
            }
            unset($l);
            return $data;
        });
    }

    public function applyStripeSubscriptionInvoicePaid(string $invoiceId, string $subscriptionId, int $amountCents, string $currency, string $expiresAtIso, string $now): bool {
        if ($this->hasPaymentByProviderId('stripe_invoice', $invoiceId)) {
            return false;
        }
        $licId = $this->findLicenseIdByStripeSubscriptionId($subscriptionId);
        if ($licId === null) {
            return false;
        }
        $this->mutate(function (array $data) use ($invoiceId, $subscriptionId, $amountCents, $currency, $expiresAtIso, $now, $licId) {
            $userId = '';
            foreach ($data['licenses'] ?? [] as $l) {
                if (($l['id'] ?? '') === $licId) {
                    $userId = (string) ($l['user_id'] ?? '');
                    break;
                }
            }
            foreach ($data['licenses'] as &$l) {
                if (($l['id'] ?? '') === $licId) {
                    $l['expires_at'] = $expiresAtIso;
                    $l['status'] = 'active';
                    $l['subscription_status'] = 'active';
                    $l['updated_at'] = $now;
                    break;
                }
            }
            unset($l);
            $payId = 'pay-' . bin2hex(random_bytes(16));
            $data['payments'][] = [
                'id' => $payId,
                'user_id' => $userId,
                'provider' => 'stripe_invoice',
                'provider_payment_id' => $invoiceId,
                'amount_cents' => max(0, $amountCents),
                'currency' => strtolower($currency ?: 'usd'),
                'status' => 'completed',
                'plan_id' => '',
                'license_id' => $licId,
                'metadata_json' => json_encode(['subscriptionId' => $subscriptionId]),
                'created_at' => $now,
            ];
            return $data;
        });
        return true;
    }

    public function resolveManagerBearerToken(string $plainToken, string $pepper, ?string $managerAppId): ?string {
        if ($plainToken === '' || strpos($plainToken, 'bsm_') !== 0) {
            return null;
        }
        $hash = hash('sha256', $pepper . "\x1e" . $plainToken);
        $data = $this->load();
        $foundUid = null;
        $lastUsed = null;
        foreach ($data['manager_connection_tokens'] ?? [] as $r) {
            if (!hash_equals((string) ($r['token_hash'] ?? ''), $hash)) {
                continue;
            }
            $apid = trim((string) ($r['app_public_id'] ?? ''));
            if ($apid !== '') {
                $got = trim((string) ($managerAppId ?? ''));
                if ($got === '' || !hash_equals($apid, $got)) {
                    return null;
                }
            }
            $foundUid = (string) ($r['user_id'] ?? '');
            $lastUsed = $r['last_used_at'] ?? null;
            break;
        }
        if ($foundUid === '') {
            return null;
        }
        $shouldTouch = $lastUsed === null || $lastUsed === '' || strtotime((string) $lastUsed) < time() - 3600;
        if ($shouldTouch) {
            $now = gmdate('Y-m-d\TH:i:s\Z');
            $this->mutate(function (array $data) use ($hash, $now) {
                $rows = $data['manager_connection_tokens'] ?? [];
                foreach ($rows as $i => $r) {
                    if (hash_equals((string) ($r['token_hash'] ?? ''), $hash)) {
                        $rows[$i]['last_used_at'] = $now;
                        break;
                    }
                }
                $data['manager_connection_tokens'] = $rows;
                return $data;
            });
        }
        return $foundUid;
    }
}
