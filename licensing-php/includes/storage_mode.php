<?php
/**
 * Resolve whether lic-data uses SQLite (licensing.db) or JSON shards (_index.json, users_*.json).
 *
 * config.sample.php sets storage => null. In that case the app has historically used JSON
 * unless the operator sets storage => 'sqlite'. When storage is unset, infer from files
 * on disk so recovery and bootstrap hit the same store as production data.
 */
declare(strict_types=1);

function bsafe_storage_use_sqlite(array $cfg, string $dataDir): bool
{
    $raw = strtolower(trim((string) ($cfg['storage'] ?? '')));
    if ($raw === 'sqlite' || $raw === 'pdo') {
        return true;
    }
    if ($raw === 'json') {
        return false;
    }

    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    $dbPath = $dataDir . DIRECTORY_SEPARATOR . 'licensing.db';
    $indexPath = $dataDir . DIRECTORY_SEPARATOR . '_index.json';

    if (is_file($dbPath) && (@filesize($dbPath) ?: 0) > 0) {
        return true;
    }
    if (is_file($indexPath)) {
        return false;
    }

    return false;
}

/** @return 'sqlite'|'json' */
function bsafe_storage_mode_name(array $cfg, string $dataDir): string
{
    return bsafe_storage_use_sqlite($cfg, $dataDir) ? 'sqlite' : 'json';
}

function bsafe_storage_mode_description(array $cfg, string $dataDir): string
{
    if (bsafe_storage_use_sqlite($cfg, $dataDir)) {
        return 'SQLite (lic-data/licensing.db)';
    }
    return 'JSON files (lic-data/_index.json, users_*.json, site_settings_*.json, …)';
}

function bsafe_storage_data_markers(string $dataDir): array
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    return [
        'licensing_db' => is_file($dataDir . DIRECTORY_SEPARATOR . 'licensing.db'),
        'index_json' => is_file($dataDir . DIRECTORY_SEPARATOR . '_index.json'),
    ];
}
