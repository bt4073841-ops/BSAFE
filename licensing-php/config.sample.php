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
    'site_name'            => getenv('BSAFE_SITE_NAME') ?: 'BSAFE',
    'stripe_secret_key'    => getenv('BSAFE_STRIPE_SECRET_KEY') ?: '',
    'stripe_webhook_secret'=> getenv('BSAFE_STRIPE_WEBHOOK_SECRET') ?: '',
    'paypal_client_id'     => getenv('BSAFE_PAYPAL_CLIENT_ID') ?: '',
    'paypal_client_secret' => getenv('BSAFE_PAYPAL_CLIENT_SECRET') ?: '',
    'paypal_mode'          => (getenv('BSAFE_PAYPAL_MODE') ?: 'sandbox') === 'live' ? 'live' : 'sandbox',
    'show_payment_errors'  => false,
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
