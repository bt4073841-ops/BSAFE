<?php
/**
 * BSAFE Licensing Server (PHP) - copy to config.php and edit.
 * Licensing server: API + admin (CLI and web).
 *
 * Production: Copy to config.php and configure. The app will
 * refuse to run with dev defaults unless BSAFE_SKIP_CONFIG_CHECK=1 (local dev only).
 */
$root = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
return [
    'data_dir'        => $root . DIRECTORY_SEPARATOR . 'lic-data',  // Releases stored in data_dir/releases (outside web root)
    'downloads_dir'   => null,  // null = data_dir/downloads; or path for public download files
    'storage'          => null,
    'json_max_records_per_shard' => 1000,
    'issuer'          => 'BSAFE_Licensing_Server',
    'audience'        => 'BSAFE_Agent',
    'check_interval_hours' => (int)(getenv('BSAFE_CHECK_INTERVAL_HOURS') ?: 24),
    'auth_secret'     => getenv('BSAFE_AUTH_SECRET') ?: 'dev-secret-change-in-production',
    'private_key'     => null,

    // Admin CLI and cron: BSAFE_ADMIN_SECRET (min 32 chars, keep secret). Used for create-user, create-admin, /api/cron/*.
    'admin_secret'    => getenv('BSAFE_ADMIN_SECRET') ?: null,
    'admin_user'      => getenv('BSAFE_ADMIN_USER') ?: 'bsafesoft@gmail.com',

    'site_url'             => getenv('BSAFE_SITE_URL') ?: '',
    // Optional: force one hostname (e.g. www.example.com). Also set BSAFE_CANONICAL_HOST. If empty, and site_url uses www., apex hosts redirect to that www (fixes OAuth redirect_uri mismatch).
    'canonical_host'       => getenv('BSAFE_CANONICAL_HOST') ?: '',
    'site_name'            => getenv('BSAFE_SITE_NAME') ?: 'BSAFE',
    // 32-byte key for encrypting OAuth client secrets at rest. Base64 (recommended) or 64-char hex.
    // Optional: if empty, a key can be auto-generated into site settings (Admin > Site settings).
    'secret_store_key'     => getenv('BSAFE_SECRET_STORE_KEY') ?: '',
    // Optional OAuth fallback values (Admin > Site > Social login usually overrides these in DB site settings)
    'oauth_google_enabled' => getenv('BSAFE_OAUTH_GOOGLE_ENABLED') === '1',
    'oauth_google_client_id' => getenv('BSAFE_OAUTH_GOOGLE_CLIENT_ID') ?: '',
    'oauth_google_client_secret' => getenv('BSAFE_OAUTH_GOOGLE_CLIENT_SECRET') ?: '',
    'oauth_microsoft_enabled' => getenv('BSAFE_OAUTH_MICROSOFT_ENABLED') === '1',
    'oauth_microsoft_client_id' => getenv('BSAFE_OAUTH_MICROSOFT_CLIENT_ID') ?: '',
    'oauth_microsoft_client_secret' => getenv('BSAFE_OAUTH_MICROSOFT_CLIENT_SECRET') ?: '',
    'oauth_microsoft_tenant' => getenv('BSAFE_OAUTH_MICROSOFT_TENANT') ?: 'common',
    'stripe_secret_key'    => getenv('BSAFE_STRIPE_SECRET_KEY') ?: '',
    'stripe_webhook_secret'=> getenv('BSAFE_STRIPE_WEBHOOK_SECRET') ?: '',
    'paypal_client_id'     => getenv('BSAFE_PAYPAL_CLIENT_ID') ?: '',
    'paypal_client_secret' => getenv('BSAFE_PAYPAL_CLIENT_SECRET') ?: '',
    'paypal_mode'          => (getenv('BSAFE_PAYPAL_MODE') ?: 'sandbox') === 'live' ? 'live' : 'sandbox',
    // Verbose payment errors to the browser: only when Host is localhost/127.0.0.1, or set billing_allow_public_payment_errors (not for production).
    'show_payment_errors'  => false,
    'billing_allow_public_payment_errors' => false,
    // If true, Stripe/PayPal success/cancel URLs use HTTP_HOST even when it does not match site_url (host-header risk; avoid in production).
    'billing_trust_request_host' => false,
    'billing_ssl_verify'   => true,
    'billing_cafile'       => null,
    'smtp_ssl_verify'      => true,

    'smtp_host'            => getenv('BSAFE_SMTP_HOST') ?: '',
    'smtp_port'            => (int) (getenv('BSAFE_SMTP_PORT') ?: 587),
    'smtp_encryption'      => 'starttls',
    'smtp_user'            => getenv('BSAFE_SMTP_USER') ?: '',
    'smtp_pass'            => getenv('BSAFE_SMTP_PASS') ?: '',
    'smtp_from'            => getenv('BSAFE_SMTP_FROM') ?: '',

    'email_templates'      => [],
    'staging_password'     => '',

    // Password validation (signup, reset, change password, admin create-user).
    // Omit to use defaults: min 8, max 256, upper, lower, digit required.
    // 'password_rules' => [
    //     'min_length' => 8,
    //     'max_length' => 256,
    //     'require_upper' => true,
    //     'require_lower' => true,
    //     'require_digit' => true,
    //     'require_symbol' => false,
    // ],
];
