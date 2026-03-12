<?php
/**
 * Manual blocklist for IPs and emails.
 * Stored in lic-data/blocklist.json. Checked before rate limits.
 */
declare(strict_types=1);

function blocklist_file(string $dataDir): string {
    return rtrim($dataDir, DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'blocklist.json';
}

function blocklist_load(string $dataDir): array {
    $file = blocklist_file($dataDir);
    if (!is_file($file)) return ['ips' => [], 'emails' => []];
    $raw = @file_get_contents($file);
    $data = $raw ? json_decode($raw, true) : [];
    if (!is_array($data)) return ['ips' => [], 'emails' => []];
    return [
        'ips' => is_array($data['ips'] ?? null) ? $data['ips'] : [],
        'emails' => is_array($data['emails'] ?? null) ? $data['emails'] : [],
    ];
}

function blocklist_save(string $dataDir, array $data): void {
    $file = blocklist_file($dataDir);
    if (!is_dir(dirname($file))) @mkdir(dirname($file), 0755, true);
    $data = ['ips' => $data['ips'] ?? [], 'emails' => $data['emails'] ?? []];
    @file_put_contents($file, json_encode($data, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES), LOCK_EX);
}

/** Check if IP is blocked. Returns block entry or null. */
function blocklist_is_ip_blocked(string $dataDir, string $ip): ?array {
    $data = blocklist_load($dataDir);
    $now = time();
    foreach ($data['ips'] as $e) {
        if (($e['ip'] ?? '') !== $ip) continue;
        $exp = $e['expires_at'] ?? null;
        if ($exp === null || $exp === '') return $e;
        if ($now < (int) $exp) return $e;
        break;
    }
    return null;
}

/** Check if email is blocked. Returns block entry or null. */
function blocklist_is_email_blocked(string $dataDir, string $email): ?array {
    $norm = strtolower(trim($email));
    if ($norm === '') return null;
    $data = blocklist_load($dataDir);
    $now = time();
    foreach ($data['emails'] as $e) {
        if (strtolower(trim($e['email'] ?? '')) !== $norm) continue;
        $exp = $e['expires_at'] ?? null;
        if ($exp === null || $exp === '') return $e;
        if ($now < (int) $exp) return $e;
        break;
    }
    return null;
}

/** Add IP to blocklist. $durationSeconds: 0 = permanent. */
function blocklist_add_ip(string $dataDir, string $ip, string $reason, int $durationSeconds = 0): void {
    $ip = trim($ip);
    if ($ip === '' || strlen($ip) > 45 || preg_match('/[\s\r\n]/', $ip)) return;
    $data = blocklist_load($dataDir);
    $now = time();
    $expiresAt = $durationSeconds > 0 ? $now + $durationSeconds : null;
    $data['ips'] = array_values(array_filter($data['ips'], fn($e) => ($e['ip'] ?? '') !== $ip));
    $data['ips'][] = [
        'ip' => $ip,
        'reason' => substr($reason, 0, 200),
        'expires_at' => $expiresAt,
        'created_at' => $now,
    ];
    blocklist_save($dataDir, $data);
}

/** Add email to blocklist. $durationSeconds: 0 = permanent. */
function blocklist_add_email(string $dataDir, string $email, string $reason, int $durationSeconds = 0): void {
    $email = strtolower(trim($email));
    if ($email === '' || !preg_match('/^.+\@.+\..+$/', $email)) return;
    $data = blocklist_load($dataDir);
    $now = time();
    $expiresAt = $durationSeconds > 0 ? $now + $durationSeconds : null;
    $data['emails'] = array_values(array_filter($data['emails'], fn($e) => strtolower(trim($e['email'] ?? '')) !== $email));
    $data['emails'][] = [
        'email' => $email,
        'reason' => substr($reason, 0, 200),
        'expires_at' => $expiresAt,
        'created_at' => $now,
    ];
    blocklist_save($dataDir, $data);
}

/** Remove IP from blocklist. */
function blocklist_remove_ip(string $dataDir, string $ip): bool {
    $ip = trim($ip);
    $data = blocklist_load($dataDir);
    $before = count($data['ips']);
    $data['ips'] = array_values(array_filter($data['ips'], fn($e) => ($e['ip'] ?? '') !== $ip));
    if (count($data['ips']) < $before) {
        blocklist_save($dataDir, $data);
        return true;
    }
    return false;
}

/** Remove email from blocklist. */
function blocklist_remove_email(string $dataDir, string $email): bool {
    $email = strtolower(trim($email));
    $data = blocklist_load($dataDir);
    $before = count($data['emails']);
    $data['emails'] = array_values(array_filter($data['emails'], fn($e) => strtolower(trim($e['email'] ?? '')) !== $email));
    if (count($data['emails']) < $before) {
        blocklist_save($dataDir, $data);
        return true;
    }
    return false;
}

/**
 * Warnings: IPs that have been shown the "forbidden area" warning. Next offense within reset window = block.
 * Structure: { "ips": { "1.2.3.4": { "warned_at": ts, "expires_at": ts } } }
 * expires_at = when the warning resets (after this time, next offense gets first message again).
 */
function blocklist_warnings_file(string $dataDir): string {
    return rtrim($dataDir, DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'blocklist_warnings.json';
}

/** Default warning reset: 24 hours. Override via site setting block_warning_reset_hours (1-168). */
function blocklist_warning_reset_seconds(?object $store = null): int {
    if ($store !== null) {
        $v = $store->getSiteSetting('block_warning_reset_hours');
        if ($v !== null && $v !== '' && is_numeric($v)) {
            $hours = max(1, min(168, (int) $v));
            return $hours * 3600;
        }
    }
    return 86400;
}

/** Add or refresh warning for IP. $resetSeconds = how long until warning expires (default from store). */
function blocklist_warning_add_ip(string $dataDir, string $ip, int $resetSeconds = 86400): void {
    $ip = trim($ip);
    if ($ip === '' || strlen($ip) > 45) return;
    $file = blocklist_warnings_file($dataDir);
    $data = ['ips' => []];
    if (is_file($file)) {
        $raw = @file_get_contents($file);
        $dec = $raw ? json_decode($raw, true) : null;
        if (is_array($dec) && isset($dec['ips']) && is_array($dec['ips'])) {
            $data['ips'] = $dec['ips'];
            foreach ($data['ips'] as $k => $v) {
                if (is_string($v)) {
                    unset($data['ips'][$k]);
                }
            }
        }
    }
    $now = time();
    $data['ips'][$ip] = [
        'warned_at' => $now,
        'expires_at' => $now + $resetSeconds,
    ];
    if (!is_dir(dirname($file))) @mkdir(dirname($file), 0755, true);
    @file_put_contents($file, json_encode($data, JSON_PRETTY_PRINT), LOCK_EX);
}

/** Returns true if IP has an active (non-expired) warning. Next offense = block. */
function blocklist_warning_is_ip_warned(string $dataDir, string $ip): bool {
    $ip = trim($ip);
    if ($ip === '') return false;
    $file = blocklist_warnings_file($dataDir);
    if (!is_file($file)) return false;
    $raw = @file_get_contents($file);
    $dec = $raw ? json_decode($raw, true) : null;
    if (!is_array($dec) || !isset($dec['ips']) || !is_array($dec['ips'])) return false;
    $entry = $dec['ips'][$ip] ?? null;
    if (!is_array($entry) || !isset($entry['expires_at'])) return false;
    return time() < (int) $entry['expires_at'];
}

function blocklist_warning_clear_ip(string $dataDir, string $ip): void {
    $ip = trim($ip);
    $file = blocklist_warnings_file($dataDir);
    if (!is_file($file)) return;
    $raw = @file_get_contents($file);
    $dec = $raw ? json_decode($raw, true) : null;
    if (!is_array($dec) || !isset($dec['ips'])) return;
    unset($dec['ips'][$ip]);
    $dec['ips'] = array_filter($dec['ips']);
    @file_put_contents($file, json_encode($dec, JSON_PRETTY_PRINT), LOCK_EX);
}

/** List active warnings (for admin display). Returns [{ip, warned_at, expires_at}]. */
function blocklist_warning_list_active(string $dataDir): array {
    $file = blocklist_warnings_file($dataDir);
    if (!is_file($file)) return [];
    $raw = @file_get_contents($file);
    $dec = $raw ? json_decode($raw, true) : null;
    if (!is_array($dec) || !isset($dec['ips'])) return [];
    $now = time();
    $out = [];
    foreach ($dec['ips'] as $ip => $e) {
        if (!is_array($e) || !isset($e['expires_at'])) continue;
        if ($now >= (int) $e['expires_at']) continue;
        $out[] = [
            'ip' => $ip,
            'warned_at' => (int) ($e['warned_at'] ?? 0),
            'expires_at' => (int) $e['expires_at'],
        ];
    }
    usort($out, fn($a, $b) => ($b['warned_at'] ?? 0) <=> ($a['warned_at'] ?? 0));
    return $out;
}

/** First message: warning page. Second message: block page (handled by caller). */
function blocklist_render_warning_page(string $basePath, string $reason = 'forbidden area', ?int $resetsAt = null): void {
    $base = $basePath ? rtrim($basePath, '/') . '/' : '/';
    $message = 'You are trying to access a ' . htmlspecialchars($reason, ENT_QUOTES, 'UTF-8') . '. For now this has been logged. If you continue, you will be blocked.';
    $extraHtml = '';
    if ($resetsAt !== null && $resetsAt > time()) {
        $resetStr = gmdate('M j, Y g:i A', $resetsAt) . ' UTC';
        $extraHtml = '<p class="oops-detail" style="color:#6b7280;font-size:.85rem;margin-bottom:.5rem">This warning resets at ' . htmlspecialchars($resetStr) . '. After that, you will see this message again before being blocked.</p>';
    }
    $extraHtml .= '<p class="oops-detail" style="color:#6b7280;font-size:.85rem;margin-bottom:1rem">Return to the site to avoid being blocked.</p>';
    header('X-Robots-Tag: noindex, nofollow');
    bsafe_standalone_page('Access warning', $message, $base, 'Return to site', $basePath, 403, $extraHtml);
}

/** List all active blocks (excluding expired). */
function blocklist_list_active(string $dataDir): array {
    $data = blocklist_load($dataDir);
    $now = time();
    $out = [];
    foreach ($data['ips'] as $e) {
        $exp = $e['expires_at'] ?? null;
        if ($exp !== null && $exp !== '' && $now >= (int) $exp) continue;
        $out[] = [
            'type' => 'ip',
            'value' => $e['ip'] ?? '',
            'reason' => $e['reason'] ?? '',
            'expires_at' => $exp,
            'created_at' => $e['created_at'] ?? 0,
            'source' => 'manual',
        ];
    }
    foreach ($data['emails'] as $e) {
        $exp = $e['expires_at'] ?? null;
        if ($exp !== null && $exp !== '' && $now >= (int) $exp) continue;
        $out[] = [
            'type' => 'email',
            'value' => $e['email'] ?? '',
            'reason' => $e['reason'] ?? '',
            'expires_at' => $exp,
            'created_at' => $e['created_at'] ?? 0,
            'source' => 'manual',
        ];
    }
    usort($out, fn($a, $b) => ($b['created_at'] ?? 0) <=> ($a['created_at'] ?? 0));
    return $out;
}
