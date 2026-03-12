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

    if ($store !== null) {
        require_once __DIR__ . '/../storage_pdo.php';
        if ($store instanceof PdoStore) {
            $handler = new BsafeSessionHandlerDb($store->getPdo());
            session_set_save_handler($handler, true);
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
        }
    }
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
