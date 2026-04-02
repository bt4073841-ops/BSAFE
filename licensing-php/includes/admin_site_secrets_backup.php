<?php
/**
 * Build a plain-text document of site-critical secrets for offline backup (Admin download).
 */
declare(strict_types=1);

require_once __DIR__ . '/secret_store.php';

function bsafe_site_secrets_backup_block(string $title, string $body): string {
    $body = trim($body);
    return "\n===== {$title} =====\n" . ($body === '' ? "(not set)\n" : $body . "\n");
}

/**
 * @return string Plain UTF-8 text; contains live secrets.
 */
function bsafe_format_site_secrets_backup(object $store, array $cfg): string {
    $parts = [];
    $parts[] = '# BSAFE licensing server: offline secrets backup';
    $parts[] = '# Generated (UTC): ' . gmdate('Y-m-d\TH:i:s\Z');
    $parts[] = '# WARNING: This file contains live credentials. Store only on offline or encrypted media.';
    $parts[] = '# Delete copies on internet-connected machines after you save it safely.';
    $parts[] = '# This is not an automatic restore format. Use the values to re-enter Admin or config after data loss.';

    $siteUrl = trim((string) ($store->getSiteSetting('site_url') ?: ($cfg['site_url'] ?? '')));
    $siteName = trim((string) ($store->getSiteSetting('site_name') ?: ($cfg['site_name'] ?? '')));
    $parts[] = bsafe_site_secrets_backup_block('Site URL (reference)', $siteUrl);
    $parts[] = bsafe_site_secrets_backup_block('Site name (reference)', $siteName);

    $parts[] = "\n# --- Stored in site settings (database / JSON store) ---\n";

    $parts[] = bsafe_site_secrets_backup_block(
        'admin_secret (CLI, cron token fallback)',
        (string) ($store->getSiteSetting('admin_secret') ?: '')
    );
    $parts[] = bsafe_site_secrets_backup_block(
        'auth_secret (portal session JWT signing)',
        (string) ($store->getSiteSetting('auth_secret') ?: '')
    );
    $parts[] = bsafe_site_secrets_backup_block(
        'secret_store_key (encrypts OAuth client secrets at rest)',
        (string) ($store->getSiteSetting('secret_store_key') ?: '')
    );

    $gId = trim((string) ($store->getSiteSetting('oauth_google_client_id') ?: ''));
    $gStored = (string) ($store->getSiteSetting('oauth_google_client_secret') ?: '');
    $gPlain = '';
    if ($gStored !== '') {
        try {
            $gPlain = secret_store_decrypt_value($gStored, $store, $cfg);
        } catch (Throwable $e) {
            $gPlain = '(decrypt failed)';
        }
    }
    $parts[] = bsafe_site_secrets_backup_block('oauth_google_client_id', $gId);
    $parts[] = bsafe_site_secrets_backup_block('oauth_google_client_secret (decrypted)', $gPlain);

    $mId = trim((string) ($store->getSiteSetting('oauth_microsoft_client_id') ?: ''));
    $mTenant = trim((string) ($store->getSiteSetting('oauth_microsoft_tenant') ?: ''));
    $mStored = (string) ($store->getSiteSetting('oauth_microsoft_client_secret') ?: '');
    $mPlain = '';
    if ($mStored !== '') {
        try {
            $mPlain = secret_store_decrypt_value($mStored, $store, $cfg);
        } catch (Throwable $e) {
            $mPlain = '(decrypt failed)';
        }
    }
    $parts[] = bsafe_site_secrets_backup_block('oauth_microsoft_client_id', $mId);
    $parts[] = bsafe_site_secrets_backup_block('oauth_microsoft_tenant', $mTenant);
    $parts[] = bsafe_site_secrets_backup_block('oauth_microsoft_client_secret (decrypted)', $mPlain);

    $fId = trim((string) ($store->getSiteSetting('oauth_facebook_client_id') ?: ''));
    $fStored = (string) ($store->getSiteSetting('oauth_facebook_client_secret') ?: '');
    $fPlain = '';
    if ($fStored !== '') {
        try {
            $fPlain = secret_store_decrypt_value($fStored, $store, $cfg);
        } catch (Throwable $e) {
            $fPlain = '(decrypt failed)';
        }
    }
    $parts[] = bsafe_site_secrets_backup_block('oauth_facebook_client_id', $fId);
    $parts[] = bsafe_site_secrets_backup_block('oauth_facebook_client_secret (decrypted)', $fPlain);

    $parts[] = bsafe_site_secrets_backup_block('smtp_pass', (string) ($store->getSiteSetting('smtp_pass') ?? ''));

    $parts[] = bsafe_site_secrets_backup_block(
        'stripe_secret_key',
        (string) ($store->getSiteSetting('stripe_secret_key') ?: '')
    );
    $parts[] = bsafe_site_secrets_backup_block(
        'stripe_webhook_secret',
        (string) ($store->getSiteSetting('stripe_webhook_secret') ?: '')
    );
    $parts[] = bsafe_site_secrets_backup_block(
        'paypal_client_secret',
        (string) ($store->getSiteSetting('paypal_client_secret') ?: '')
    );

    $parts[] = "\n# --- config.php (loaded values; omit empty) ---\n";
    $cfgSecretKeys = [
        'admin_secret' => 'admin_secret',
        'auth_secret' => 'auth_secret',
        'secret_store_key' => 'secret_store_key',
        'stripe_secret_key' => 'stripe_secret_key',
        'stripe_webhook_secret' => 'stripe_webhook_secret',
        'paypal_client_secret' => 'paypal_client_secret',
        'smtp_pass' => 'smtp_pass',
        'staging_password' => 'staging_password',
    ];
    foreach ($cfgSecretKeys as $key => $label) {
        $v = $cfg[$key] ?? null;
        if (!is_string($v)) {
            continue;
        }
        $v = trim($v);
        if ($v === '' || $v === 'dev-secret-change-in-production') {
            continue;
        }
        $parts[] = bsafe_site_secrets_backup_block('config.php: ' . $label, $v);
    }

    $pk = $cfg['private_key'] ?? null;
    if (is_string($pk) && $pk !== '') {
        if (strpos($pk, 'BEGIN') !== false) {
            if (strlen($pk) <= 65536) {
                $parts[] = bsafe_site_secrets_backup_block('config.php: private_key (PEM inline)', $pk);
            } else {
                $parts[] = bsafe_site_secrets_backup_block(
                    'config.php: private_key',
                    '(PEM in config exceeds export limit; copy manually from config.php)'
                );
            }
        } else {
            $parts[] = bsafe_site_secrets_backup_block('config.php: private_key (path or opaque)', $pk);
        }
    }

    $parts[] = "\n# --- Environment variables (only if set in this PHP process) ---\n";
    $envKeys = [
        'BSAFE_AUTH_SECRET',
        'BSAFE_ADMIN_SECRET',
        'BSAFE_SECRET_STORE_KEY',
        'BSAFE_CRON_TOKEN',
        'BSAFE_STRIPE_SECRET_KEY',
        'BSAFE_STRIPE_WEBHOOK_SECRET',
        'BSAFE_PAYPAL_CLIENT_SECRET',
        'BSAFE_SMTP_PASS',
    ];
    $anyEnv = false;
    foreach ($envKeys as $ek) {
        $ev = getenv($ek);
        if ($ev === false || $ev === '') {
            continue;
        }
        $anyEnv = true;
        $parts[] = bsafe_site_secrets_backup_block($ek, $ev);
    }
    if (!$anyEnv) {
        $parts[] = bsafe_site_secrets_backup_block('(no listed env vars set in this request)', '');
    }

    return implode("\n", $parts);
}
