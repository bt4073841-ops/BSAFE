<?php
/**
 * RFC 6238 TOTP (time-based one-time passwords) for authenticator apps.
 *
 * Dependency-free: implements Base32 (RFC 4648), HOTP (RFC 4226) over HMAC-SHA1,
 * TOTP verification with a small clock-skew window, otpauth:// URI building, and
 * one-time backup/recovery codes.
 *
 * Secrets are Base32 strings. Callers are responsible for encrypting them at rest
 * (see includes/secret_store.php) and for rate-limiting verification attempts.
 */
declare(strict_types=1);

if (!function_exists('totp_base32_encode')) {
    function totp_base32_encode(string $bin): string {
        $alphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ234567';
        $out = '';
        $buffer = 0;
        $bitsLeft = 0;
        $len = strlen($bin);
        for ($i = 0; $i < $len; $i++) {
            $buffer = ($buffer << 8) | ord($bin[$i]);
            $bitsLeft += 8;
            while ($bitsLeft >= 5) {
                $bitsLeft -= 5;
                $out .= $alphabet[($buffer >> $bitsLeft) & 31];
            }
        }
        if ($bitsLeft > 0) {
            $out .= $alphabet[($buffer << (5 - $bitsLeft)) & 31];
        }
        return $out;
    }
}

if (!function_exists('totp_base32_decode')) {
    function totp_base32_decode(string $b32): string {
        $alphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ234567';
        $b32 = strtoupper(preg_replace('/[^A-Za-z2-7]/', '', $b32) ?? '');
        $buffer = 0;
        $bitsLeft = 0;
        $out = '';
        $len = strlen($b32);
        for ($i = 0; $i < $len; $i++) {
            $val = strpos($alphabet, $b32[$i]);
            if ($val === false) {
                continue;
            }
            $buffer = ($buffer << 5) | $val;
            $bitsLeft += 5;
            if ($bitsLeft >= 8) {
                $bitsLeft -= 8;
                $out .= chr(($buffer >> $bitsLeft) & 0xFF);
            }
        }
        return $out;
    }
}

if (!function_exists('totp_hotp')) {
    /** RFC 4226 HOTP over HMAC-SHA1. $keyRaw is the raw (decoded) secret. */
    function totp_hotp(string $keyRaw, int $counter, int $digits = 6): string {
        // 8-byte big-endian counter (two 32-bit words for 64-bit safety).
        $bin = pack('NN', ($counter >> 32) & 0xFFFFFFFF, $counter & 0xFFFFFFFF);
        $hash = hash_hmac('sha1', $bin, $keyRaw, true);
        $offset = ord($hash[strlen($hash) - 1]) & 0x0F;
        $val = ((ord($hash[$offset]) & 0x7F) << 24)
            | ((ord($hash[$offset + 1]) & 0xFF) << 16)
            | ((ord($hash[$offset + 2]) & 0xFF) << 8)
            | (ord($hash[$offset + 3]) & 0xFF);
        $mod = 10 ** $digits;
        return str_pad((string) ($val % $mod), $digits, '0', STR_PAD_LEFT);
    }
}

if (!function_exists('totp_code_at')) {
    /** The TOTP code for a Base32 secret at a given unix time. */
    function totp_code_at(string $secretB32, ?int $time = null, int $period = 30, int $digits = 6): string {
        $keyRaw = totp_base32_decode($secretB32);
        if ($keyRaw === '') {
            return '';
        }
        $counter = intdiv($time ?? time(), $period);
        return totp_hotp($keyRaw, $counter, $digits);
    }
}

if (!function_exists('totp_verify')) {
    /**
     * Constant-time TOTP verification. Accepts codes within +/-$window time steps
     * to tolerate clock skew. Returns true on match.
     */
    function totp_verify(string $secretB32, string $code, int $window = 1, ?int $time = null, int $period = 30, int $digits = 6): bool {
        $code = preg_replace('/\D/', '', $code) ?? '';
        if (strlen($code) !== $digits) {
            return false;
        }
        $keyRaw = totp_base32_decode($secretB32);
        if ($keyRaw === '') {
            return false;
        }
        $counter = intdiv($time ?? time(), $period);
        $ok = false;
        for ($i = -$window; $i <= $window; $i++) {
            $c = $counter + $i;
            if ($c < 0) {
                continue;
            }
            // Evaluate every candidate (no early return) to keep timing uniform.
            if (hash_equals(totp_hotp($keyRaw, $c, $digits), $code)) {
                $ok = true;
            }
        }
        return $ok;
    }
}

if (!function_exists('totp_generate_secret')) {
    /** A fresh Base32 secret (default 160-bit, per RFC 4226 recommendation). */
    function totp_generate_secret(int $bytes = 20): string {
        return totp_base32_encode(random_bytes(max(10, $bytes)));
    }
}

if (!function_exists('totp_build_uri')) {
    /** Build an otpauth://totp/ provisioning URI for authenticator apps. */
    function totp_build_uri(string $issuer, string $account, string $secretB32): string {
        $label = rawurlencode($issuer) . ':' . rawurlencode($account);
        $params = http_build_query([
            'secret'    => $secretB32,
            'issuer'    => $issuer,
            'algorithm' => 'SHA1',
            'digits'    => 6,
            'period'    => 30,
        ], '', '&', PHP_QUERY_RFC3986);
        return 'otpauth://totp/' . $label . '?' . $params;
    }
}

if (!function_exists('totp_format_secret')) {
    /** Group a Base32 secret into 4-char blocks for readable manual entry. */
    function totp_format_secret(string $secretB32): string {
        return trim(chunk_split($secretB32, 4, ' '));
    }
}

if (!function_exists('totp_generate_backup_codes')) {
    /** @return string[] N human-friendly one-time backup codes (format xxxxx-xxxxx). */
    function totp_generate_backup_codes(int $n = 10): array {
        // Ambiguity-free alphabet (no 0/o/1/l/i).
        $alpha = '23456789abcdefghjkmnpqrstuvwxyz';
        $max = strlen($alpha) - 1;
        $codes = [];
        for ($i = 0; $i < $n; $i++) {
            $s = '';
            for ($j = 0; $j < 10; $j++) {
                $s .= $alpha[random_int(0, $max)];
            }
            $codes[] = substr($s, 0, 5) . '-' . substr($s, 5, 5);
        }
        return $codes;
    }
}

if (!function_exists('totp_normalize_backup_code')) {
    /** Canonical form for storage/compare: lowercase alphanumerics only. */
    function totp_normalize_backup_code(string $code): string {
        return strtolower(preg_replace('/[^A-Za-z0-9]/', '', $code) ?? '');
    }
}

if (!function_exists('totp_self_test')) {
    /** RFC 6238 Appendix B test vectors (SHA-1). Returns true when all pass. */
    function totp_self_test(): bool {
        $secretB32 = totp_base32_encode('12345678901234567890');
        $vectors = [
            59          => '287082',
            1111111109  => '081804',
            1111111111  => '050471',
            1234567890  => '005924',
            2000000000  => '279037',
        ];
        foreach ($vectors as $t => $expect) {
            if (totp_code_at($secretB32, $t) !== $expect) {
                return false;
            }
            if (!totp_verify($secretB32, $expect, 0, $t)) {
                return false;
            }
        }
        return true;
    }
}
