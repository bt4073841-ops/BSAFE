<?php
/**
 * Config validation for production safety.
 * Call after loading config. Exits with error if production-unsafe defaults detected.
 */
declare(strict_types=1);

/**
 * Config validation for production safety. auth_secret is not checked here: the app auto-generates
 * and saves it to the store on first use (bsafe_resolve_auth_secret). No .htaccess or env required.
 *
 * @param array $cfg Config array from config.php
 * @param string $configPath Path to config file (for sample check)
 * @param string|null $basePath Optional base path for URLs. If set and request is not API, validation failure redirects to /oops.
 * @param bool $isApiRequest If true, validation failure returns JSON 500. If false and $basePath is set, redirects to oops page.
 */
function config_validate_production(array $cfg, string $configPath, ?string $basePath = null, bool $isApiRequest = true): void
{
    $isSampleConfig = (strpos($configPath, 'config.sample') !== false);

    if ($isSampleConfig) {
        $msg = 'Production requires config.php. Copy config.sample.php to config.php and configure.';
        if (php_sapi_name() === 'cli') {
            fwrite(STDERR, "ERROR: $msg\n");
            exit(2);
        }
        http_response_code(500);
        header('Content-Type: application/json; charset=utf-8');
        echo json_encode(['error' => $msg]);
        exit;
    }

    $unsafe = [];

    // auth_secret: not validated here. App auto-generates and saves to store on first use (bsafe_resolve_auth_secret).

    $adminSecret = $cfg['admin_secret'] ?? null;
    if ($adminSecret !== null && $adminSecret !== '') {
        $as = (string) $adminSecret;
        $weak = ['dev', 'secret', 'test', 'admin', 'changeme', 'password', '123456'];
        if (strlen($as) < 32 || in_array(strtolower($as), $weak, true)) {
            $unsafe[] = 'admin_secret (BSAFE_ADMIN_SECRET) must be at least 32 chars and not a common value';
        }
    }

    $siteUrl = (string) ($cfg['site_url'] ?? '');
    if ($siteUrl !== '' && stripos($siteUrl, 'https://') !== 0) {
        $unsafe[] = 'site_url should use https:// in production';
    }

    if (empty($unsafe) || getenv('BSAFE_SKIP_CONFIG_CHECK') === '1') {
        return;
    }

    $msg = 'Production config unsafe: ' . implode('; ', $unsafe) . '. Set BSAFE_SKIP_CONFIG_CHECK=1 only for local dev.';

    if (php_sapi_name() === 'cli') {
        fwrite(STDERR, "ERROR: $msg\n");
        exit(2);
    }

    if ($basePath !== null && !$isApiRequest) {
        if (!function_exists('bsafe_oops_output')) {
            require_once dirname($configPath) . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'error_handler.php';
        }
        if (function_exists('app_log_error')) {
            app_log_error('config_validate', $msg, ['path' => $_SERVER['REQUEST_URI'] ?? '']);
        }
        if (ob_get_level()) {
            ob_end_clean();
        }
        http_response_code(500);
        bsafe_oops_output('Something went wrong. Please try again or contact support.', $basePath, false);
        exit;
    }

    http_response_code(500);
    header('Content-Type: application/json; charset=utf-8');
    echo json_encode(['error' => $msg]);
    exit;
}
