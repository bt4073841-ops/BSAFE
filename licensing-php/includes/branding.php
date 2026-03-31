<?php
/**
 * Branding (domain, support email, site name for portal).
 * Use env BSAFE_* to override.
 */
$BRANDING = [
    'domain'            => getenv('BSAFE_BRAND_DOMAIN') ?: 'bsafesoft.com',
    /** Public HTTPS base for this portal (use these paths in Google OAuth Branding: Privacy / Terms). */
    'siteUrl'           => getenv('BSAFE_SITE_URL') ?: getenv('BSAFE_PORTAL_URL') ?: ('https://www.' . (getenv('BSAFE_BRAND_DOMAIN') ?: 'bsafesoft.com')),
    'apiUrl'            => getenv('BSAFE_API_URL') ?: getenv('BSAFE_LICENSE_SERVER_URL') ?: ('https://www.' . (getenv('BSAFE_BRAND_DOMAIN') ?: 'bsafesoft.com')),
    'supportEmail'      => getenv('BSAFE_SUPPORT_EMAIL') ?: ('support@' . (getenv('BSAFE_BRAND_DOMAIN') ?: 'bsafesoft.com')),
    'defaultAdminEmail' => getenv('BSAFE_DEFAULT_ADMIN_EMAIL') ?: ('admin@' . (getenv('BSAFE_BRAND_DOMAIN') ?: 'bsafesoft.com')),
    'companyName'       => getenv('BSAFE_COMPANY_NAME') ?: 'BSAFE Software',
    'productName'       => getenv('BSAFE_PRODUCT_NAME') ?: 'BSAFE',
    'portalTitle'       => getenv('BSAFE_PORTAL_TITLE') ?: (getenv('BSAFE_PRODUCT_NAME') ?: 'BSAFE') . ' Licensing Portal',
];

function esc_title(?string $s): string {
    return htmlspecialchars((string) $s, ENT_QUOTES, 'UTF-8');
}
function esc_attr(?string $s): string {
    return htmlspecialchars((string) $s, ENT_QUOTES, 'UTF-8');
}
