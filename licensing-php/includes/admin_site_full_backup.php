<?php
/**
 * Build a ZIP of the licensing data directory (and optional extras) for full-site backup.
 */
declare(strict_types=1);

/**
 * True if $path is $root or a path under $root (after realpath). Both must be real paths.
 */
function bsafe_backup_path_is_under(string $path, string $root): bool {
    $path = str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $path);
    $root = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $root), DIRECTORY_SEPARATOR);
    if ($path === $root) {
        return true;
    }
    $prefix = $root . DIRECTORY_SEPARATOR;
    return strlen($path) >= strlen($prefix) && strncmp($path, $prefix, strlen($prefix)) === 0;
}

/**
 * @return array{ok:true,path:string}|array{ok:false,error:string}
 */
function bsafe_create_site_full_backup_zip(string $dataDir, array $cfg, bool $useJsonStorage, ?PDO $pdo, bool $includeConfigPhp): array {
    if (!class_exists(ZipArchive::class)) {
        return ['ok' => false, 'error' => 'PHP ZipArchive is not available. Enable the zip extension.'];
    }
    $root = realpath($dataDir);
    if ($root === false || !is_dir($root)) {
        return ['ok' => false, 'error' => 'Data directory is missing or not readable.'];
    }

    if (!$useJsonStorage && $pdo !== null) {
        try {
            $pdo->exec('PRAGMA wal_checkpoint(TRUNCATE)');
        } catch (Throwable $e) {
            // Best-effort; still archive files on disk
        }
    }

    $tmpBase = tempnam(sys_get_temp_dir(), 'bsafezip_');
    if ($tmpBase === false) {
        return ['ok' => false, 'error' => 'Could not create a temp file.'];
    }
    @unlink($tmpBase);
    $zipPath = $tmpBase . '.zip';

    $zip = new ZipArchive();
    if ($zip->open($zipPath, ZipArchive::CREATE | ZipArchive::OVERWRITE) !== true) {
        return ['ok' => false, 'error' => 'Could not open ZIP archive for writing.'];
    }

    $prefix = 'lic-data/';

    try {
        $iterator = new RecursiveIteratorIterator(
            new RecursiveDirectoryIterator($root, FilesystemIterator::SKIP_DOTS),
            RecursiveIteratorIterator::LEAVES_ONLY
        );

        foreach ($iterator as $info) {
            if (!$info instanceof SplFileInfo || !$info->isFile() || !$info->isReadable()) {
                continue;
            }
            $basename = $info->getBasename();
            if ($basename === '.lock') {
                continue;
            }
            $real = $info->getRealPath();
            if ($real === false) {
                continue;
            }
            if (!bsafe_backup_path_is_under($real, $root)) {
                continue;
            }
            $rel = substr($real, strlen($root) + 1);
            $rel = str_replace('\\', '/', $rel);
            $zip->addFile($real, $prefix . $rel);
        }
    } catch (Throwable $e) {
        $zip->close();
        @unlink($zipPath);
        return ['ok' => false, 'error' => 'Could not read data directory: ' . $e->getMessage()];
    }

    $downloadsDir = $cfg['downloads_dir'] ?? null;
    if (is_string($downloadsDir) && $downloadsDir !== '') {
        $dlReal = realpath($downloadsDir);
        if ($dlReal !== false && is_dir($dlReal) && !bsafe_backup_path_is_under($dlReal, $root)) {
            try {
                $dlIter = new RecursiveIteratorIterator(
                    new RecursiveDirectoryIterator($dlReal, FilesystemIterator::SKIP_DOTS),
                    RecursiveIteratorIterator::LEAVES_ONLY
                );
                foreach ($dlIter as $info) {
                    if (!$info instanceof SplFileInfo || !$info->isFile() || !$info->isReadable()) {
                        continue;
                    }
                    $real = $info->getRealPath();
                    if ($real === false || !bsafe_backup_path_is_under($real, $dlReal)) {
                        continue;
                    }
                    $rel = substr($real, strlen($dlReal) + 1);
                    $rel = str_replace('\\', '/', $rel);
                    $zip->addFile($real, 'downloads-dir/' . $rel);
                }
            } catch (Throwable $e) {
                $zip->addFromString(
                    'downloads-dir/README.txt',
                    "Could not read custom downloads_dir: {$e->getMessage()}\n"
                );
            }
        }
    }

    if (!$useJsonStorage) {
        $dbPath = $root . DIRECTORY_SEPARATOR . 'licensing.db';
        if (is_readable($dbPath)) {
            $dump = bsafe_try_sqlite_cli_dump($dbPath);
            if ($dump !== null && $dump !== '') {
                $zip->addFromString($prefix . 'licensing-dump.sql', $dump);
            }
        }
    }

    $appRoot = dirname(__DIR__);
    $schemaFile = $appRoot . DIRECTORY_SEPARATOR . 'schema.sql';
    if (is_file($schemaFile) && is_readable($schemaFile)) {
        $zip->addFile($schemaFile, 'schema.sql');
    }

    if ($includeConfigPhp) {
        $configFile = $appRoot . DIRECTORY_SEPARATOR . 'config.php';
        if (is_file($configFile) && is_readable($configFile)) {
            $zip->addFile($configFile, 'config.php');
        }
    }

    $manifest = bsafe_site_backup_manifest_text($root, $cfg, $useJsonStorage, $includeConfigPhp);
    $zip->addFromString('BACKUP-MANIFEST.txt', $manifest);

    if ($zip->close() !== true) {
        @unlink($zipPath);
        return ['ok' => false, 'error' => 'Could not finalize ZIP file.'];
    }

    return ['ok' => true, 'path' => $zipPath];
}

function bsafe_try_sqlite_cli_dump(string $dbPath): ?string {
    if (!is_readable($dbPath)) {
        return null;
    }
    $real = realpath($dbPath);
    if ($real === false) {
        return null;
    }
    if (!function_exists('shell_exec')) {
        return null;
    }
    $disabled = ini_get('disable_functions');
    if (is_string($disabled) && stripos($disabled, 'shell_exec') !== false) {
        return null;
    }
    $out = @shell_exec('sqlite3 ' . escapeshellarg($real) . ' .dump 2>nul');
    if (!is_string($out) || $out === '') {
        $out = @shell_exec('sqlite3 ' . escapeshellarg($real) . ' .dump 2>/dev/null');
    }
    if (!is_string($out) || $out === '') {
        return null;
    }
    return $out;
}

function bsafe_site_backup_manifest_text(string $dataRoot, array $cfg, bool $useJsonStorage, bool $includedConfig): string {
    $lines = [];
    $lines[] = 'BSAFE licensing server - full data backup';
    $lines[] = 'Generated (UTC): ' . gmdate('Y-m-d\TH:i:s\Z');
    $lines[] = '';
    $lines[] = 'Storage mode: ' . ($useJsonStorage ? 'JSON files under data_dir' : 'SQLite (licensing.db under data_dir)');
    $lines[] = 'Server data_dir (absolute): ' . $dataRoot;
    $lines[] = 'config.php included in ZIP: ' . ($includedConfig ? 'yes' : 'no');
    $lines[] = '';
    $lines[] = 'Contents:';
    $lines[] = '- lic-data/ - copy of your data directory (users, licenses, site_settings, releases/, downloads/ if under data_dir, logs, blocklists, rate limit state, sessions if file-based, etc.)';
    $lines[] = '- schema.sql - SQLite schema from the app tree (reference / new installs)';
    if (!$useJsonStorage) {
        $lines[] = '- lic-data/licensing-dump.sql - optional SQL text dump if the sqlite3 CLI was available on the server (may be absent)';
    }
    $lines[] = '- downloads-dir/ - present only if downloads_dir in config points outside data_dir';
    $lines[] = '';
    $lines[] = 'Restore (overview):';
    $lines[] = '1. Stop web traffic or put the site in maintenance if you need a clean restore.';
    $lines[] = '2. Unzip lic-data/* into your configured data_dir (replace existing files).';
    $lines[] = '3. If you use a separate downloads_dir, merge downloads-dir/ from this ZIP into that path.';
    $lines[] = '4. SQLite: after restore, if sessions fail, clear lic-data/sessions or the sessions table.';
    $lines[] = '5. Keep a separate offline copy of secrets (Admin > Site > Offline secrets backup).';
    $lines[] = '';
    $lines[] = 'PHP ' . PHP_VERSION . ' on ' . PHP_OS_FAMILY;
    return implode("\n", $lines);
}
