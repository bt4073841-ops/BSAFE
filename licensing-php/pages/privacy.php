<?php
/**
 * Public privacy policy (Google OAuth Branding and general use).
 * Canonical URL: {siteUrl}{basePath}/privacy
 */
$base = $basePath ?? '';
$company = $BRANDING['companyName'] ?? 'BSAFE Software';
$domain = $BRANDING['domain'] ?? 'bsafesoft.com';
$support = $BRANDING['supportEmail'] ?? ('support@' . $domain);
$homeHref = ($base !== '' ? rtrim($base, '/') . '/' : '/');
$homeLabel = rtrim($BRANDING['siteUrl'] ?? ('https://www.' . $domain), '/') . ($base !== '' ? $base : '');
?>
<div class="wrap legal-page">
  <header class="portal-page-header">
  <h1>Privacy Policy</h1>
  <p class="subtitle text-muted">Last updated: March 29, 2026</p>
  </header>
  <div class="card legal-card">
    <p>This policy describes how <strong><?= esc_title($company) ?></strong> (&ldquo;we&rdquo;, &ldquo;us&rdquo;) handles information when you use the BSAFE licensing and account website at <a href="<?= esc_attr($homeHref) ?>"><?= esc_title($homeLabel) ?></a> (the &ldquo;Portal&rdquo;).</p>

    <h2 class="legal-h2">Information we collect</h2>
    <ul class="legal-list">
      <li><strong>Account and contact data.</strong> When you create an account we collect the information you provide, such as your email address and name. We use this to operate your account, send service-related messages, and respond to support requests sent through the Portal.</li>
      <li><strong>License and subscription data.</strong> We store data needed to issue and manage licenses and entitlements (for example plan identifiers, machine counts, and related metadata you or your organization configure).</li>
      <li><strong>Payment processing.</strong> Payments are processed by our payment provider (Stripe). We do not store full payment card numbers on our servers. Stripe processes card data under its own terms and privacy policy. We may receive limited billing identifiers and receipt information from Stripe to fulfill your purchase.</li>
      <li><strong>Technical and security data.</strong> We may log IP addresses, timestamps, user-agent strings, and similar data for security, abuse prevention, audit trails, and troubleshooting. We may use rate limiting and similar controls to protect the service.</li>
      <li><strong>Sign-in with Google.</strong> If you choose to sign in with Google, Google processes authentication on their side under <a href="https://policies.google.com/privacy" rel="noopener noreferrer" target="_blank">Google&rsquo;s Privacy Policy</a>. We receive profile information that Google makes available to our application (for example your email address) as needed to create or link your Portal account.</li>
    </ul>

    <h2 class="legal-h2">Cookies and similar technologies</h2>
    <p>We use cookies and similar mechanisms that are strictly necessary to operate the Portal, including to keep you signed in and to protect against cross-site request forgery. We do not use third-party advertising or analytics cookies on this Portal. See the cookie notice in the site footer for a short summary.</p>

    <h2 class="legal-h2">How we use information</h2>
    <p>We use the information above to provide, secure, and improve the Portal; process purchases and licenses; communicate with you about your account; comply with law; and enforce our terms.</p>

    <h2 class="legal-h2">Sharing</h2>
    <p>We do not sell your personal information. We share data with service providers who assist us (such as payment processing and hosting) under appropriate contracts, and when required by law or to protect our rights and users.</p>

    <h2 class="legal-h2">Retention</h2>
    <p>We retain account and license records as long as needed to provide the service and for legitimate business and legal purposes (for example tax, accounting, and dispute resolution). You may contact us to request deletion of your account where applicable law allows.</p>

    <h2 class="legal-h2">Your rights</h2>
    <p>Depending on where you live, you may have rights to access, correct, delete, or export certain personal data, or to object to or restrict some processing. To exercise these rights, contact us at the email below. We may need to verify your identity before fulfilling a request.</p>

    <h2 class="legal-h2">Contact</h2>
    <p>Questions about this policy: <a href="mailto:<?= esc_attr($support) ?>"><?= esc_title($support) ?></a>.</p>
  </div>
</div>
<style>
.legal-page .legal-h2{font-size:1.05rem;color:#e5e7eb;margin:1.25rem 0 .5rem}
.legal-page .legal-list{margin:.5rem 0 0;padding-left:1.25rem;color:#d1d5db;line-height:1.55}
.legal-page .legal-list li{margin-bottom:.65rem}
.legal-page .legal-card p{color:#d1d5db;line-height:1.55}
.legal-page .legal-card a{color:#93c5fd}
</style>
