<?php
/**
 * Minimal test: confirms PHP runs on the server.
 * Only runs on 127.0.0.1, ::1, or when BSAFE_DEBUG=1. Delete after debugging.
 */
$allowTest = in_array($_SERVER['REMOTE_ADDR'] ?? '', ['127.0.0.1', '::1'], true)
    || !empty(getenv('BSAFE_DEBUG'));
if (!$allowTest) {
    http_response_code(404);
    exit;
}
echo 'PHP OK';
if (function_exists('flush')) flush();
