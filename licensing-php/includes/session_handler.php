<?php
/**
 * Database-backed and file-backed session handler for shared hosting.
 * PdoStore: sessions table in SQLite. JsonStore: sessions in data_dir/sessions.
 * Call session_handler_install($store, $dataDir) before session_start().
 * PHP 7.4+ compatible (no mcrypt).
 */
declare(strict_types=1);

/**
 * Install custom session handler. Call before any session_start().
 *
 * @param object|null $store PdoStore or JsonStore (null = use default PHP handler)
 * @param string $dataDir Data directory path (for JsonStore file sessions)
 */
function session_handler_install(?object $store, string $dataDir = ''): void
{
    if (session_status() !== PHP_SESSION_NONE) {
        return;
    }

    require_once __DIR__ . '/session_config.php';

    if ($store !== null) {
        require_once __DIR__ . '/../storage_pdo.php';
        if ($store instanceof PdoStore) {
            $maxLifetime = bsafe_session_timeout_seconds($store) + 300;
            ini_set('session.gc_maxlifetime', (string) max(900, $maxLifetime));
            ini_set('session.gc_probability', '1');
            ini_set('session.gc_divisor', '100');
            $handler = new BsafeSessionHandlerDb($store->getPdo());
            session_set_save_handler($handler, true);
            if ($dataDir !== '') {
                bsafe_session_gc_proactive($store, $dataDir, false);
            }
            return;
        }
    }

    if ($dataDir !== '') {
        $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
        if (!is_dir($dataDir)) {
            @mkdir($dataDir, 0755, true);
        }
        $sessionsDir = (realpath($dataDir) ?: $dataDir) . DIRECTORY_SEPARATOR . 'sessions';
        if (!is_dir($sessionsDir)) {
            @mkdir($sessionsDir, 0755, true);
        }
        if (is_dir($sessionsDir)) {
            session_save_path($sessionsDir);
            bsafe_session_gc_proactive($store, $dataDir, false);
        }
    }
}

function bsafe_session_gc_throttle_file(string $dataDir): string
{
    return rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR)
        . DIRECTORY_SEPARATOR . '.session_gc_at';
}

/** Count stored PHP sessions (SQLite table or lic-data/sessions files). */
function bsafe_session_count(?object $store, string $dataDir): int
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    if ($dataDir === '') {
        return 0;
    }
    if ($store !== null && $store instanceof PdoStore) {
        try {
            $st = $store->getPdo()->query('SELECT COUNT(*) FROM sessions');
            $n = $st ? $st->fetchColumn() : 0;
            return (int) $n;
        } catch (Throwable $e) {
            return 0;
        }
    }
    $sessionsDir = $dataDir . DIRECTORY_SEPARATOR . 'sessions';
    if (!is_dir($sessionsDir)) {
        return 0;
    }
    $n = 0;
    foreach (new DirectoryIterator($sessionsDir) as $file) {
        if ($file->isFile() && strncmp($file->getFilename(), 'sess_', 5) === 0) {
            $n++;
        }
    }
    return $n;
}

/**
 * Delete expired sessions. Uses site session timeout + 5 minute buffer.
 * Throttled to once per 10 minutes unless $force is true.
 *
 * @return int Rows or files deleted
 */
function bsafe_session_gc_proactive(?object $store, string $dataDir, bool $force = false): int
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    if ($dataDir === '') {
        return 0;
    }

    $now = time();
    $throttleFile = bsafe_session_gc_throttle_file($dataDir);
    if (!$force && is_file($throttleFile)) {
        $last = (int) trim((string) @file_get_contents($throttleFile));
        if ($last > 0 && ($now - $last) < 600) {
            return 0;
        }
    }

    $maxLifetime = bsafe_session_timeout_seconds($store) + 300;
    $deleted = 0;

    if ($store !== null && $store instanceof PdoStore) {
        try {
            $handler = new BsafeSessionHandlerDb($store->getPdo());
            $result = $handler->gc($maxLifetime);
            $deleted = is_int($result) ? $result : 0;
        } catch (Throwable $e) {
            $deleted = 0;
        }
    } else {
        $sessionsDir = $dataDir . DIRECTORY_SEPARATOR . 'sessions';
        if (is_dir($sessionsDir)) {
            $cutoff = $now - $maxLifetime;
            foreach (new DirectoryIterator($sessionsDir) as $file) {
                if (!$file->isFile() || strncmp($file->getFilename(), 'sess_', 5) !== 0) {
                    continue;
                }
                if ($file->getMTime() < $cutoff && @unlink($file->getPathname())) {
                    $deleted++;
                }
            }
        }
    }

    @file_put_contents($throttleFile, (string) $now, LOCK_EX);
    return $deleted;
}

/** Delete all stored sessions. Logs everyone out (including admins). */
function bsafe_session_purge_all(?object $store, string $dataDir): int
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    if ($dataDir === '') {
        return 0;
    }

    $deleted = 0;
    if ($store !== null && $store instanceof PdoStore) {
        try {
            $deleted = (int) $store->getPdo()->exec('DELETE FROM sessions');
        } catch (Throwable $e) {
            $deleted = 0;
        }
    } else {
        $sessionsDir = $dataDir . DIRECTORY_SEPARATOR . 'sessions';
        if (is_dir($sessionsDir)) {
            foreach (new DirectoryIterator($sessionsDir) as $file) {
                if (!$file->isFile() || strncmp($file->getFilename(), 'sess_', 5) !== 0) {
                    continue;
                }
                if (@unlink($file->getPathname())) {
                    $deleted++;
                }
            }
        }
    }

    @file_put_contents(bsafe_session_gc_throttle_file($dataDir), (string) time(), LOCK_EX);
    return $deleted;
}

/**
 * PDO-backed session handler (ka-php style, no encryption).
 */
class BsafeSessionHandlerDb implements SessionHandlerInterface
{
    private PDO $pdo;
    private string $table = 'sessions';

    public function __construct(PDO $pdo)
    {
        $this->pdo = $pdo;
    }

    public function open(string $path, string $name): bool
    {
        return true;
    }

    public function close(): bool
    {
        return true;
    }

    /** @return string|false */
    #[\ReturnTypeWillChange]
    public function read(string $id)
    {
        try {
            $st = $this->pdo->prepare('SELECT data FROM ' . $this->table . ' WHERE id = ?');
            $st->execute([$id]);
            $row = $st->fetch(PDO::FETCH_ASSOC);
            return $row && isset($row['data']) ? (string) $row['data'] : '';
        } catch (Throwable $e) {
            return false;
        }
    }

    public function write(string $id, string $data): bool
    {
        try {
            $access = time();
            $st = $this->pdo->prepare(
                'INSERT OR REPLACE INTO ' . $this->table . ' (id, data, access_time) VALUES (?, ?, ?)'
            );
            $st->execute([$id, $data, $access]);
            return true;
        } catch (Throwable $e) {
            return false;
        }
    }

    public function destroy(string $id): bool
    {
        try {
            $st = $this->pdo->prepare('DELETE FROM ' . $this->table . ' WHERE id = ?');
            $st->execute([$id]);
            return true;
        } catch (Throwable $e) {
            return false;
        }
    }

    /** @return int|false */
    #[\ReturnTypeWillChange]
    public function gc(int $max_lifetime)
    {
        try {
            $expired = time() - $max_lifetime;
            $st = $this->pdo->prepare('DELETE FROM ' . $this->table . ' WHERE access_time < ?');
            $st->execute([$expired]);
            return $st->rowCount();
        } catch (Throwable $e) {
            return false;
        }
    }
}
