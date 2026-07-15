<?php
/**
 * Production config shipped in Overwrite zip as config.php.
 * Secrets are auto-generated into lic-data on first request.
 * First admin: admin@bsafesoft.com — password in lic-data/initial_admin_credentials.txt.
 */
$root = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;

return [
    'data_dir'        => $root . DIRECTORY_SEPARATOR . 'lic-data',
    'downloads_dir'   => null,
    'downloads_url_allowed_hosts' => [],
    'storage'          => null,
    'json_max_records_per_shard' => 1000,
    'issuer'          => 'BSAFE_Licensing_Server',
    'audience'        => 'BSAFE_Agent',
    'check_interval_hours' => (int)(getenv('BSAFE_CHECK_INTERVAL_HOURS') ?: 24),
    'auth_secret'     => getenv('BSAFE_AUTH_SECRET') ?: '',
    'private_key'     => null,
    'admin_secret'    => getenv('BSAFE_ADMIN_SECRET') ?: null,
    'admin_user'      => getenv('BSAFE_ADMIN_USER') ?: 'bsafesoft@gmail.com',
    'site_url'             => getenv('BSAFE_SITE_URL') ?: 'https://www.bsafesoft.com',
    'canonical_host'       => getenv('BSAFE_CANONICAL_HOST') ?: 'www.bsafesoft.com',
    'site_name'            => getenv('BSAFE_SITE_NAME') ?: 'BSAFE',
    'secret_store_key'     => getenv('BSAFE_SECRET_STORE_KEY') ?: '',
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
    'show_payment_errors'  => false,
    'billing_allow_public_payment_errors' => false,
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
];
