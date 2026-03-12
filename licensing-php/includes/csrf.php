<?php
/**
 * CSRF token generation and validation.
 * Use for forms and state-changing API requests.
 */
declare(strict_types=1);

function csrf_token(): string {
    if (session_status() === PHP_SESSION_NONE) {
        require_once __DIR__ . '/session_config.php';
        session_start();
    }
    if (empty($_SESSION['_csrf'])) {
        $_SESSION['_csrf'] = bin2hex(random_bytes(32));
    }
    return $_SESSION['_csrf'];
}

function csrf_field(): string {
    return '<input type="hidden" name="_csrf" value="' . htmlspecialchars(csrf_token()) . '">';
}

function csrf_meta(): string {
    return '<meta name="csrf-token" content="' . htmlspecialchars(csrf_token()) . '">';
}

function csrf_validate(): bool {
    if (session_status() === PHP_SESSION_NONE) {
        require_once __DIR__ . '/session_config.php';
        session_start();
    }
    $expected = $_SESSION['_csrf'] ?? '';
    if ($expected === '') return false;
    $got = $_POST['_csrf'] ?? $_SERVER['HTTP_X_CSRF_TOKEN'] ?? '';
    return is_string($got) && hash_equals($expected, trim($got));
}

/** Ensure session has CSRF token (for API pages that need to emit it). Call before output. */
function csrf_ensure_token(): void {
    csrf_token();
}
