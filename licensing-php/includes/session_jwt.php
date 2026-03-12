<?php
/**
 * Session JWT HS256 (createAuthToken / verifyAuthToken).
 * Payload: sub (userId), email, exp. Uses bsafe_base64url_* from jwt.php.
 */
declare(strict_types=1);

require_once __DIR__ . '/../jwt.php';

/**
 * Resolve auth secret from site_settings only. Auto-generates and saves if missing.
 */
function bsafe_resolve_auth_secret(object $store): string {
    $secret = $store->getSiteSetting('auth_secret') ?: '';
    if ($secret === '') {
        $secret = base64_encode(random_bytes(32));
        $store->upsertSiteSetting('auth_secret', $secret, gmdate('Y-m-d\TH:i:s\Z'));
    }
    return $secret;
}

/** Cookie attributes for bsafe_auth. Use SameSite=None on HTTPS so cookie is sent when returning from Stripe redirect. */
function bsafe_auth_cookie_attrs(): string {
    $isHttps = isset($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off';
    return $isHttps ? '; Secure; SameSite=None' : '; SameSite=Lax';
}

function bsafe_session_jwt_sign(string $authSecret, string $userId, string $email): string {
    $exp = time() + 12 * 3600;
    $header = ['alg' => 'HS256', 'typ' => 'JWT'];
    $payload = ['sub' => $userId, 'email' => $email, 'exp' => $exp];
    $h = bsafe_base64url_encode(json_encode($header));
    $p = bsafe_base64url_encode(json_encode($payload));
    $signInput = $h . '.' . $p;
    $sig = hash_hmac('sha256', $signInput, $authSecret, true);
    return $signInput . '.' . bsafe_base64url_encode($sig);
}

function bsafe_session_jwt_verify(string $authSecret, string $token): ?string {
    $dec = bsafe_session_jwt_verify_full($authSecret, $token);
    return $dec ? ($dec['sub'] ?? null) : null;
}

function bsafe_session_jwt_verify_full(string $authSecret, string $token): ?array {
    if ($token === '') return null;
    $parts = explode('.', $token);
    if (count($parts) !== 3) return null;
    $payloadJson = bsafe_base64url_decode($parts[1]);
    $payload = json_decode($payloadJson, true);
    if (!is_array($payload) || !isset($payload['exp']) || $payload['exp'] < time()) return null;
    $signInput = $parts[0] . '.' . $parts[1];
    $expectedSig = bsafe_base64url_encode(hash_hmac('sha256', $signInput, $authSecret, true));
    if (!hash_equals($expectedSig, $parts[2])) return null;
    return $payload;
}
