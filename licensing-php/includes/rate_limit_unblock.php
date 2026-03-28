<?php
/**
 * Admin unblock for rate-limited users or IPs.
 * Clears entries from rate_*.json files so verified users can retry.
 */
declare(strict_types=1);

/** Get configured window and max for a rate limit key. Uses site_settings if set, else defaults. */
function rate_limit_config(object $store, string $baseKey): array {
    $defaults = RATE_LIMIT_FILES[$baseKey] ?? [10, 3600];
    $max = (int)($store->getSiteSetting("rate_limit_{$baseKey}_max") ?: $defaults[0]);
    $window = (int)($store->getSiteSetting("rate_limit_{$baseKey}_window") ?: $defaults[1]);
    return [$window, $max];
}

/** File config: baseKey => [max, window, reason, idType]. idType: 'ip' | 'email' | 'user' for display. */
const RATE_LIMIT_FILES = [
    'admin_access_ip' => [0, 999999999, 'Admin access attempts per IP (0=instant permanent block)', 'ip'],
    'login_ip' => [3, 900, 'Login attempts per IP (3/15min)', 'ip'],
    'login_email' => [3, 86400, 'Login attempts exceeded (3/day per email)', 'email'],
    'pw_reset_ip' => [5, 900, 'Password reset requests per IP (5/15min)', 'ip'],
    'pw_reset_email' => [3, 86400, 'Password reset requests exceeded (3/day per email)', 'email'],
    'signup_ip' => [5, 60, 'Signup requests per IP (5/min)', 'ip'],
    'signup_email' => [1, 60, 'Signup code requests (1/min per email)', 'email'],
    'support_user' => [5, 3600, 'Support messages exceeded (5/hour)', 'user'],
    'support_ip' => [10, 60, 'Support requests per IP (10/min)', 'ip'],
    'checkout' => [10, 60, 'Checkout attempts per IP (10/min)', 'ip'],
    'emergency_token' => [10, 60, 'Emergency token requests per IP (10/min)', 'ip'],
    'emergency_token_upload' => [20, 60, 'Emergency token uploads per IP (20/min)', 'ip'],
    'unsafe_url' => [5, 3600, 'Unsanitized or dangerous URL in request', 'ip'],
    'reseller_apply' => [5, 3600, 'Reseller applications per IP (5/hour)', 'ip'],
    'nonprofit_apply' => [5, 3600, 'Nonprofit applications per IP (5/hour)', 'ip'],
    'account_pw_change' => [5, 60, 'Account password change attempts per user (5/min)', 'user'],
    'manager_token_create' => [10, 3600, 'Manager connection key creation per user (10/hour)', 'user'],
];

/** Convert seconds to human-friendly (value, unit). Forever = 999999999. */
function rate_limit_window_to_display(int $seconds): array {
    $forever = 999999999;
    if ($seconds >= $forever - 1) return [1, 'forever'];
    $units = ['years' => 31536000, 'months' => 2592000, 'weeks' => 604800, 'days' => 86400, 'hours' => 3600, 'minutes' => 60];
    foreach ($units as $unit => $secs) {
        if ($seconds >= $secs && $seconds % $secs === 0) {
            return [(int)($seconds / $secs), $unit];
        }
    }
    return [max(1, (int)ceil($seconds / 60)), 'minutes'];
}

/** Convert (value, unit) to seconds. */
function rate_limit_display_to_seconds(int $value, string $unit): int {
    if ($unit === 'forever' || $value <= 0) return 999999999;
    $mult = ['minutes' => 60, 'hours' => 3600, 'days' => 86400, 'weeks' => 604800, 'months' => 2592000, 'years' => 31536000][$unit] ?? 60;
    return min(999999999, max(60, $value * $mult));
}

/** Hover descriptions for each rate limit rule. Shown as title attribute. */
const RATE_LIMIT_DESCRIPTIONS = [
    'admin_access_ip' => 'Unauthenticated or non-admin attempts to access /admin. Set to 0 for instant permanent IP block on first attempt.',
    'login_ip' => 'Failed login attempts per IP. Blocks brute force from a single IP.',
    'login_email' => 'Failed login attempts per email address. Blocks credential stuffing on specific accounts.',
    'unsafe_url' => 'Requests with dangerous or unsanitized URLs (e.g. path traversal, script injection).',
    'pw_reset_ip' => 'Password reset requests per IP. Blocks mass reset abuse from one IP.',
    'pw_reset_email' => 'Password reset code requests per email. Prevents abuse of reset flow.',
    'signup_ip' => 'Signup code requests per IP. Limits new account creation from one IP.',
    'signup_email' => 'Signup code requests per email. One code per minute per address.',
    'support_ip' => 'Support form submissions per IP. Prevents spam.',
    'support_user' => 'Support messages per logged-in user. Limits abuse by authenticated users.',
    'checkout' => 'Checkout session creation attempts per IP. Prevents checkout abuse.',
    'reseller_apply' => 'Reseller program applications per IP.',
    'nonprofit_apply' => 'Nonprofit discount applications per IP.',
    'emergency_token' => 'Emergency token generation requests per IP. Limits offline recovery abuse.',
    'emergency_token_upload' => 'Emergency token uploads per IP. Limits token sync abuse.',
    'account_pw_change' => 'Account password change attempts per logged-in user.',
    'manager_token_create' => 'BSAFE Manager connection keys created per account (revoke old keys if you hit the limit).',
];

/** List blocked entries from rate_*.json files. Returns array of {identifier, identifierType, reason, hitCount, maxHits}. */
function rate_limit_list_blocked(string $dataDir, object $store): array {
    $blocked = [];
    $now = time();
    foreach (RATE_LIMIT_FILES as $baseKey => $cfg) {
        [$window, $max] = rate_limit_config($store, $baseKey);
        [, , $reason, $idType] = $cfg;
        $file = $dataDir . DIRECTORY_SEPARATOR . 'rate_' . preg_replace('/[^a-z0-9_]/', '', $baseKey) . '.json';
        if (!is_file($file)) continue;
        $raw = @file_get_contents($file);
        $data = $raw ? json_decode($raw, true) : [];
        if (!is_array($data)) continue;
        foreach ($data as $k => $v) {
            if (!is_array($v) || !isset($v['c']) || !isset($v['t'])) continue;
            $c = (int) $v['c'];
            $t = (int) $v['t'];
            if ($c <= $max) continue;
            if ($now - $t > $window) continue;
            $expiresAt = $t + $window;
            $identifier = $k;
            $unblockType = null;
            $unblockValue = null;
            if ($idType === 'ip') {
                $unblockType = 'ip';
                $unblockValue = $k;
            } elseif ($idType === 'email' || $idType === 'user') {
                $identifier = substr($k, 0, 16) . '... (hashed)';
                if (strlen($k) === 64 && ctype_xdigit($k)) {
                    $users = $store->listUsers();
                    if ($idType === 'email' && in_array($baseKey, ['login_email', 'pw_reset_email', 'signup_email'], true)) {
                        foreach ($users as $u) {
                            $em = strtolower(trim((string) ($u['email'] ?? '')));
                            if ($em !== '' && bin2hex(hash('sha256', $em, true)) === $k) {
                                $identifier = $em;
                                $unblockType = 'email';
                                $unblockValue = $em;
                                break;
                            }
                        }
                    } elseif ($idType === 'user') {
                        foreach ($users as $u) {
                            $uid = (string) ($u['id'] ?? '');
                            if ($uid !== '' && bin2hex(hash('sha256', $uid, true)) === $k) {
                                $identifier = $uid . ' (' . ($u['email'] ?? '') . ')';
                                $unblockType = 'email';
                                $unblockValue = $u['email'] ?? '';
                                break;
                            }
                        }
                    }
                }
            }
            $blocked[] = [
                'identifier' => $identifier,
                'identifierType' => $idType,
                'reason' => $reason,
                'hitCount' => $c,
                'maxHits' => $max,
                'expiresAt' => $expiresAt,
                'source' => 'rate_limit',
                'unblockType' => $unblockType,
                'unblockValue' => $unblockValue,
            ];
        }
    }
    usort($blocked, fn($a, $b) => ($b['hitCount'] ?? 0) <=> ($a['hitCount'] ?? 0));
    return array_slice($blocked, 0, 200);
}

function rate_limit_unblock_by_email(string $dataDir, object $store, string $email): int {
    $norm = strtolower(trim($email));
    if ($norm === '' || !preg_match('/^.+\@.+\..+$/', $norm)) return 0;
    $count = 0;
    $idHex = bin2hex(hash('sha256', $norm, true));
    foreach (['login_email', 'pw_reset_email', 'signup_email'] as $baseKey) {
        $file = $dataDir . DIRECTORY_SEPARATOR . 'rate_' . $baseKey . '.json';
        if (is_file($file)) {
            $fp = @fopen($file, 'c+');
            if ($fp && flock($fp, LOCK_EX)) {
                $raw = stream_get_contents($fp);
                $data = $raw ? json_decode($raw, true) : [];
                if (is_array($data) && isset($data[$idHex])) {
                    unset($data[$idHex]);
                    $count++;
                    ftruncate($fp, 0);
                    rewind($fp);
                    fwrite($fp, json_encode($data));
                }
                flock($fp, LOCK_UN);
                fclose($fp);
            }
        }
    }
    $user = $store->findUserByEmail($norm);
    if ($user) {
        $userId = (string) ($user['id'] ?? '');
        if ($userId !== '') {
            $uidHex = bin2hex(hash('sha256', $userId, true));
            foreach (['support_user', 'account_pw_change'] as $userKey) {
                $file = $dataDir . DIRECTORY_SEPARATOR . 'rate_' . $userKey . '.json';
                if (is_file($file)) {
                    $fp = @fopen($file, 'c+');
                    if ($fp && flock($fp, LOCK_EX)) {
                        $raw = stream_get_contents($fp);
                        $data = $raw ? json_decode($raw, true) : [];
                        if (is_array($data) && isset($data[$uidHex])) {
                            unset($data[$uidHex]);
                            $count++;
                            ftruncate($fp, 0);
                            rewind($fp);
                            fwrite($fp, json_encode($data));
                        }
                        flock($fp, LOCK_UN);
                        fclose($fp);
                    }
                }
            }
        }
    }
    return $count;
}

function rate_limit_unblock_by_ip(string $dataDir, string $ip): int {
    $clean = trim($ip);
    if ($clean === '' || strlen($clean) > 45 || preg_match('/[\s\r\n]/', $clean)) return 0;
    $count = 0;
    $ipBasedFiles = ['admin_access_ip', 'login_ip', 'pw_reset_ip', 'signup_ip', 'support_ip', 'checkout', 'emergency_token', 'emergency_token_upload', 'unsafe_url', 'reseller_apply', 'nonprofit_apply'];
    foreach ($ipBasedFiles as $baseKey) {
        $file = $dataDir . DIRECTORY_SEPARATOR . 'rate_' . preg_replace('/[^a-z0-9_]/', '', $baseKey) . '.json';
        if (is_file($file)) {
            $fp = @fopen($file, 'c+');
            if ($fp && flock($fp, LOCK_EX)) {
                $raw = stream_get_contents($fp);
                $data = $raw ? json_decode($raw, true) : [];
                if (is_array($data) && isset($data[$clean])) {
                    unset($data[$clean]);
                    $count++;
                    ftruncate($fp, 0);
                    rewind($fp);
                    fwrite($fp, json_encode($data));
                }
                flock($fp, LOCK_UN);
                fclose($fp);
            }
        }
    }
    return $count;
}
