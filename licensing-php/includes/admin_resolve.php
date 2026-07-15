<?php
/**
 * Resolve admin secrets from site_settings (database). Used instead of config.php for security.
 * admin_secret: from site_settings; auto-generated on first use (CLI/cron).
 */
declare(strict_types=1);

function bsafe_resolve_admin_secret(object $store): string {
    $s = trim((string) ($store->getSiteSetting('admin_secret') ?: ''));
    if ($s === '') {
        $s = bin2hex(random_bytes(32));
        $store->upsertSiteSetting('admin_secret', $s, gmdate('Y-m-d\TH:i:s\Z'));
    }
    return $s;
}
