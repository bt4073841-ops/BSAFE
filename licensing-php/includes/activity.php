<?php
/**
 * Activity recording for admin analytics.
 * Call activity_record() from API/page handlers to log downloads, attacks, errors.
 */
declare(strict_types=1);

function activity_record(LicensingStorageInterface $store, string $eventType, string $ip, string $path, array $detail = []): void {
    try {
        $now = gmdate('Y-m-d\TH:i:s\Z');
        $detailJson = json_encode($detail, JSON_UNESCAPED_UNICODE);
        if ($detailJson === false) {
            $detailJson = '{}';
        }
        $store->addActivityLog($eventType, $ip, $path, $detailJson, $now);
        if ($eventType === 'attack') {
            $status = (string) ($detail['status'] ?? '');
            $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site', 'attack', 'warning',
                'Login or access attempt blocked',
                "Blocked request from {$ip} (HTTP {$status}). Path: " . substr($path, 0, 100),
                json_encode(['ip' => $ip, 'path' => $path, 'status' => $status]), $now, null);
        }
        $period = gmdate('Y-m-d\TH', time());
        $delta = ['requests' => 0, 'attacks' => 0, 'downloads' => 0, 'errors' => 0];
        if ($eventType === 'download') $delta['downloads'] = 1;
        elseif ($eventType === 'attack') $delta['attacks'] = 1;
        elseif ($eventType === 'error') $delta['errors'] = 1;
        if ($delta['downloads'] || $delta['attacks'] || $delta['errors']) {
            $store->upsertActivitySummary($period, $delta);
        }
    } catch (Throwable $e) {
        error_log('BSAFE activity_record: ' . $e->getMessage());
    }
}
