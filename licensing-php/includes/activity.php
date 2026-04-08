<?php
/**
 * Activity recording for admin analytics.
 * Call activity_record() from API/page handlers to log downloads, attacks, errors.
 */
declare(strict_types=1);

require_once __DIR__ . '/storage_interface.php';

/**
 * Count one portal HTML page view (GET) into hourly activity_summary.requests only.
 * Does not write activity_log rows. Safe subset: called from layout after routing (excludes API, static, early exits).
 */
function activity_record_portal_page_view(LicensingStorageInterface $store): void {
    static $done = false;
    if ($done) {
        return;
    }
    $done = true;
    if (strtoupper($_SERVER['REQUEST_METHOD'] ?? 'GET') !== 'GET') {
        return;
    }
    $path = (string) ($GLOBALS['path'] ?? '');
    if ($path === '') {
        $uri = (string) ($_SERVER['REQUEST_URI'] ?? '/');
        $parsed = parse_url($uri, PHP_URL_PATH);
        $path = is_string($parsed) && $parsed !== '' ? $parsed : '/';
    }
    $path = '/' . ltrim($path, '/');
    if ($path === '//') {
        $path = '/';
    }
    $skipExact = ['/health', '/healthz'];
    if (in_array($path, $skipExact, true)) {
        return;
    }
    try {
        $period = gmdate('Y-m-d\TH', time());
        $store->upsertActivitySummary($period, ['requests' => 1, 'attacks' => 0, 'downloads' => 0, 'errors' => 0]);
    } catch (Throwable $e) {
        error_log('BSAFE activity_record_portal_page_view: ' . $e->getMessage());
    }
}

/** Per-IP cooldown for site-wide attack alerts (avoids thousands of rows from one scanner). */
function bsafe_activity_attack_alert_allowed(string $dataDir, string $ip, int $cooldownSeconds = 120): bool {
    $dataDir = rtrim($dataDir, DIRECTORY_SEPARATOR);
    if ($dataDir === '' || !is_dir($dataDir)) {
        return true;
    }
    $path = $dataDir . DIRECTORY_SEPARATOR . '.attack_alert_cooldown.json';
    $now = time();
    $ipKey = substr(preg_replace('/[^a-zA-Z0-9.:]/', '', $ip), 0, 64) ?: 'unknown';
    $fp = @fopen($path, 'c+');
    if (!$fp) {
        return true;
    }
    if (!flock($fp, LOCK_EX)) {
        fclose($fp);
        return true;
    }
    $raw = stream_get_contents($fp);
    $data = $raw ? json_decode($raw, true) : [];
    if (!is_array($data)) {
        $data = [];
    }
    foreach ($data as $k => $v) {
        if (!is_array($v) || !isset($v['t'])) {
            unset($data[$k]);
            continue;
        }
        if ($now - (int) $v['t'] > max(60, $cooldownSeconds * 4)) {
            unset($data[$k]);
        }
    }
    $last = isset($data[$ipKey]['t']) ? (int) $data[$ipKey]['t'] : 0;
    if ($last > 0 && ($now - $last) < $cooldownSeconds) {
        flock($fp, LOCK_UN);
        fclose($fp);
        return false;
    }
    $data[$ipKey] = ['t' => $now];
    ftruncate($fp, 0);
    rewind($fp);
    fwrite($fp, json_encode($data));
    flock($fp, LOCK_UN);
    fclose($fp);
    return true;
}

function activity_record(LicensingStorageInterface $store, string $eventType, string $ip, string $path, array $detail = []): void {
    try {
        $now = gmdate('Y-m-d\TH:i:s\Z');
        $detailJson = json_encode($detail, JSON_UNESCAPED_UNICODE);
        if ($detailJson === false) {
            $detailJson = '{}';
        }
        $store->addActivityLog($eventType, $ip, $path, $detailJson, $now);
        if ($eventType === 'attack') {
            $dataDir = (string) ($GLOBALS['bsafe_data_dir'] ?? '');
            $emitAlert = $dataDir === '' || bsafe_activity_attack_alert_allowed($dataDir, $ip);
            if ($emitAlert) {
                $status = (string) ($detail['status'] ?? '');
                $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site', 'attack', 'warning',
                    'Login or access attempt blocked',
                    "Blocked request from {$ip} (HTTP {$status}). Path: " . substr($path, 0, 100),
                    json_encode(['ip' => $ip, 'path' => $path, 'status' => $status]), $now, null);
            }
        }
        $period = gmdate('Y-m-d\TH', time());
        $delta = ['requests' => 0, 'attacks' => 0, 'downloads' => 0, 'errors' => 0];
        if ($eventType === 'download') {
            $delta['downloads'] = 1;
        } elseif ($eventType === 'attack') {
            $delta['attacks'] = 1;
        } elseif ($eventType === 'error') {
            $delta['errors'] = 1;
        }
        if ($delta['downloads'] || $delta['attacks'] || $delta['errors']) {
            $store->upsertActivitySummary($period, $delta);
        }
    } catch (Throwable $e) {
        error_log('BSAFE activity_record: ' . $e->getMessage());
    }
}
