<?php
/**
 * Resolve admin secrets from site_settings (database). Used instead of config.php for security.
 * admin_secret: from site_settings; null if not set (CLI/cron disabled until set in Admin > Site).
 */
declare(strict_types=1);

function bsafe_resolve_admin_secret(object $store): ?string {
    $s = $store->getSiteSetting('admin_secret') ?: '';
    return $s !== '' ? $s : null;
}
