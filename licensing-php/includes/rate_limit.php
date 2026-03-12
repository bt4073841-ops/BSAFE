<?php
/**
 * Rate limit: max N attempts per IP per window seconds.
 * Returns true if allowed, false if limited.
 * Used by api.php and index.php (admin access blocking).
 */
declare(strict_types=1);

if (!function_exists('rate_limit')) {
    function rate_limit(string $key, string $dataDir, int $window, int $max): bool {
        $ip = $_SERVER['REMOTE_ADDR'] ?? '0.0.0.0';
        $file = $dataDir . DIRECTORY_SEPARATOR . 'rate_' . preg_replace('/[^a-z0-9_]/', '', $key) . '.json';
        $now = time();
        $fp = @fopen($file, 'c+');
        if (!$fp) {
            static $rate_limit_open_failed = false;
            if (!$rate_limit_open_failed && function_exists('app_log_error')) {
                $rate_limit_open_failed = true;
                app_log_error('rate_limit', 'Rate limit file not writable; blocking disabled for ' . $key, ['file' => $file]);
            }
            return true;
        }
        if (!flock($fp, LOCK_EX)) { fclose($fp); return true; }
        $raw = stream_get_contents($fp);
        $data = $raw ? json_decode($raw, true) : [];
        if (!is_array($data)) $data = [];
        foreach ($data as $k => $v) {
            if (is_array($v) && isset($v['t']) && $now - (int)$v['t'] > $window) unset($data[$k]);
        }
        $data[$ip] = $data[$ip] ?? ['c' => 0, 't' => $now];
        if ($now - $data[$ip]['t'] > $window) { $data[$ip] = ['c' => 0, 't' => $now]; }
        $data[$ip]['c'] = ((int)($data[$ip]['c'] ?? 0)) + 1;
        if ($data[$ip]['c'] > $max) { flock($fp, LOCK_UN); fclose($fp); return false; }
        ftruncate($fp, 0); rewind($fp); fwrite($fp, json_encode($data)); flock($fp, LOCK_UN); fclose($fp);
        return true;
    }
}
