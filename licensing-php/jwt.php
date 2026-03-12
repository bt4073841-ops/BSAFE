<?php
/**
 * Minimal JWT RS256 sign (no Composer). BSAFE entitlement tokens only.
 */
declare(strict_types=1);

function bsafe_base64url_encode(string $data): string {
    return rtrim(strtr(base64_encode($data), '+/', '-_'), '=');
}

function bsafe_base64url_decode(string $str): string {
    $s = $str;
    while (strlen($s) % 4 !== 0) {
        $s .= '=';
    }
    $dec = base64_decode(strtr($s, '-_', '+/'), true);
    return $dec !== false ? $dec : '';
}

function bsafe_jwt_rs256_sign(array $payload, string $privateKeyPem, string $keyId = ''): string {
    $header = ['alg' => 'RS256', 'typ' => 'JWT'];
    if ($keyId !== '') {
        $header['kid'] = $keyId;
    }
    $headerB64 = bsafe_base64url_encode(json_encode($header));
    $payloadB64 = bsafe_base64url_encode(json_encode($payload));
    $signInput = $headerB64 . '.' . $payloadB64;

    $key = openssl_pkey_get_private($privateKeyPem);
    if ($key === false) {
        throw new RuntimeException('Invalid private key');
    }
    $sig = '';
    if (!openssl_sign($signInput, $sig, $key, OPENSSL_ALGO_SHA256)) {
        throw new RuntimeException('OpenSSL sign failed');
    }
    if (is_resource($key)) {
        openssl_free_key($key);
    }
    return $signInput . '.' . bsafe_base64url_encode($sig);
}
