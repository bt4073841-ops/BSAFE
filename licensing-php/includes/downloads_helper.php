<?php
/**
 * Downloads area: resolve directory, safe filenames, list files.
 */
declare(strict_types=1);

function downloads_get_dir(array $cfg): string {
    $dataDir = $cfg['data_dir'] ?? (__DIR__ . '/../lic-data');
    $dir = $cfg['downloads_dir'] ?? null;
    if ($dir === null || $dir === '') {
        $dir = rtrim($dataDir, DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'downloads';
    }
    return $dir;
}

/** Returns true if filename is safe (no path traversal, allowed chars only). */
function downloads_safe_filename(string $name): bool {
    if ($name === '' || $name === '.' || $name === '..') {
        return false;
    }
    if (strpos($name, '/') !== false || strpos($name, '\\') !== false) {
        return false;
    }
    if (strlen($name) > 200) {
        return false;
    }
    return (bool) preg_match('/^[a-zA-Z0-9._-]+$/', $name);
}

/** List of [name, size, mtime] for files in downloads dir. */
function downloads_list(string $dir): array {
    if (!is_dir($dir)) {
        return [];
    }
    $list = [];
    $d = @opendir($dir);
    if (!$d) {
        return [];
    }
    while (($entry = readdir($d)) !== false) {
        if ($entry === '.' || $entry === '..') {
            continue;
        }
        if (substr($entry, -7) === '.sha256') {
            continue;
        }
        $path = $dir . DIRECTORY_SEPARATOR . $entry;
        if (!is_file($path)) {
            continue;
        }
        if (!downloads_safe_filename($entry)) {
            continue;
        }
        $sha256 = '';
        $shaPath = $path . '.sha256';
        if (is_file($shaPath)) {
            $sha256 = trim((string) @file_get_contents($shaPath));
        }
        $list[] = [
            'name' => $entry,
            'size' => (int) @filesize($path),
            'mtime' => (int) @filemtime($path),
            'sha256' => $sha256,
        ];
    }
    closedir($d);
    usort($list, function ($a, $b) {
        return $b['mtime'] <=> $a['mtime'];
    });
    return $list;
}

/**
 * Normalize pasted or stored SHA256 for downloads UI and /downloads/sha256.
 * Strips optional "sha256:" prefix (case-insensitive), uses first line only, removes
 * internal whitespace, then requires 64 hex chars (or extracts first 64-hex run).
 *
 * @return lowercase 64-char hex, or empty if not parseable
 */
function downloads_normalize_sha256(string $input): string {
    $s = str_replace(["\r\n", "\r"], "\n", $input);
    $s = trim($s);
    if ($s === '') {
        return '';
    }
    $line = trim(explode("\n", $s, 2)[0]);
    if (preg_match('/^sha256:\s*/i', $line)) {
        $line = trim((string) preg_replace('/^sha256:\s*/i', '', $line));
    }
    $compact = strtolower((string) preg_replace('/\s+/', '', $line));
    if (preg_match('/^[a-f0-9]{64}$/', $compact)) {
        return $compact;
    }
    if (preg_match('/([a-f0-9]{64})/', $compact, $m)) {
        return $m[1];
    }
    return '';
}

/**
 * Stable release row id (same pattern as admin add-release); used for checksum URLs.
 */
function downloads_release_row_id(array $r): string {
    $id = trim((string) ($r['id'] ?? ''));
    if ($id !== '') {
        return $id;
    }
    $version = (string) ($r['version'] ?? '');
    $channel = (string) ($r['channel'] ?? 'stable');
    $pt = strtolower((string) ($r['productType'] ?? $r['product_type'] ?? 'agent'));
    return 'rel-' . preg_replace('/[^a-z0-9.]/i', '-', $version) . '-' . preg_replace('/[^a-z0-9]/i', '-', $channel) . '-' . $pt;
}

function downloads_format_size(int $bytes): string {
    if ($bytes >= 1073741824) {
        return number_format($bytes / 1073741824, 1) . ' GB';
    }
    if ($bytes >= 1048576) {
        return number_format($bytes / 1048576, 1) . ' MB';
    }
    if ($bytes >= 1024) {
        return number_format($bytes / 1024, 0) . ' KB';
    }
    return $bytes . ' B';
}
