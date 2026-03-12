<?php
/**
 * Shared email config: store settings take precedence over config.
 * Used by api.php (signup, MFA, password reset, support) and admin_handlers.php (test email).
 */
declare(strict_types=1);

if (!function_exists('get_email_cfg')) {
    function get_email_cfg(object $store, array $cfg): array {
        $siteName = $store->getSiteSetting('site_name') ?: ($cfg['site_name'] ?? 'BSAFE');
        $encryption = $store->getSiteSetting('smtp_encryption') ?: ($cfg['smtp_encryption'] ?? 'starttls');
        if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
        $siteUrl = rtrim((string) ($store->getSiteSetting('site_url') ?: ($cfg['site_url'] ?? '') ?: getenv('BSAFE_SITE_URL') ?: ''), '/');
        $smtpPassStore = $store->getSiteSetting('smtp_pass');
        $emailCfg = array_merge($cfg, [
            'smtp_host' => $store->getSiteSetting('smtp_host') ?: ($cfg['smtp_host'] ?? ''),
            'smtp_port' => (int) ($store->getSiteSetting('smtp_port') ?: ($cfg['smtp_port'] ?? 587)),
            'smtp_encryption' => $encryption,
            'smtp_user' => $store->getSiteSetting('smtp_user') ?: ($cfg['smtp_user'] ?? ''),
            'smtp_pass' => ($smtpPassStore !== null) ? $smtpPassStore : ($cfg['smtp_pass'] ?? ''),
            'smtp_from' => $store->getSiteSetting('smtp_from') ?: ($cfg['smtp_from'] ?? ''),
            'site_name' => $siteName,
            'site_url' => $siteUrl,
        ]);
        $etRaw = $store->getSiteSetting('email_templates');
        if ($etRaw !== '' && $etRaw !== null) {
            $decoded = json_decode($etRaw, true);
            if (is_array($decoded)) {
                $emailCfg['email_templates'] = array_merge($cfg['email_templates'] ?? [], $decoded);
            }
        }
        return $emailCfg;
    }
}
