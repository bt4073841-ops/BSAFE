<?php
/**
 * Public terms of service (Google OAuth Branding and general use).
 * Canonical URL: {siteUrl}{basePath}/terms
 * Software license terms also remain in /user-agreement (plain text).
 */
$base = $basePath ?? '';
$company = $BRANDING['companyName'] ?? 'BSAFE Software';
$domain = $BRANDING['domain'] ?? 'bsafesoft.com';
$support = $BRANDING['supportEmail'] ?? ('support@' . $domain);
$homeHref = ($base !== '' ? rtrim($base, '/') . '/' : '/');
$homeLabel = rtrim($BRANDING['siteUrl'] ?? ('https://www.' . $domain), '/') . ($base !== '' ? $base : '');
$uaUrl = ($base !== '' ? $base : '') . '/user-agreement';
?>
<div class="wrap legal-page">
  <header class="portal-page-header">
  <h1>Terms of Service</h1>
  <p class="subtitle text-muted">Last updated: March 29, 2026</p>
  </header>
  <div class="card legal-card">
    <p>These Terms of Service (&ldquo;Terms&rdquo;) govern your use of the BSAFE licensing and account website and related online services offered by <strong><?= esc_title($company) ?></strong> at <a href="<?= esc_attr($homeHref) ?>"><?= esc_title($homeLabel) ?></a> (the &ldquo;Portal&rdquo;). By creating an account, signing in, or using the Portal, you agree to these Terms.</p>

    <h2 class="legal-h2">Software and products</h2>
    <p>Use of BSAFE desktop, server, or other downloadable software is governed by our separate <strong>End User Agreement</strong>. The current text is available at <a href="<?= esc_attr($uaUrl) ?>"><?= esc_title($uaUrl) ?></a> (plain text). If you purchase or activate software through the Portal, those license terms apply in addition to these Terms where applicable.</p>

    <h2 class="legal-h2">Accounts</h2>
    <p>You are responsible for maintaining the confidentiality of your credentials and for activity under your account. You agree to provide accurate information and to keep it updated. We may suspend or terminate accounts that violate these Terms or that present security or abuse risk.</p>

    <h2 class="legal-h2">Orders and billing</h2>
    <p>Fees, taxes, and renewal terms are presented at checkout where applicable. Payments are processed by our payment provider. You authorize us and our payment provider to charge your selected payment method for approved purchases.</p>

    <h2 class="legal-h2">Acceptable use</h2>
    <p>You will not misuse the Portal, including by attempting unauthorized access, interfering with other users, or using the service in violation of law. We may investigate and cooperate with authorities regarding abuse.</p>

    <h2 class="legal-h2">Disclaimer and limitation</h2>
    <p>The Portal is provided on an &ldquo;as is&rdquo; basis to the extent permitted by law. To the maximum extent permitted by applicable law, <?= esc_title($company) ?> is not liable for indirect or consequential damages arising from your use of the Portal. Some jurisdictions do not allow certain limitations; in those cases our liability is limited to the fullest extent permitted.</p>

    <h2 class="legal-h2">Changes</h2>
    <p>We may update these Terms from time to time. We will post the revised date at the top of this page. Continued use of the Portal after changes constitutes acceptance of the updated Terms where permitted by law.</p>

    <h2 class="legal-h2">Privacy</h2>
    <p>Our <a href="<?= esc_attr(($base !== '' ? $base : '') . '/privacy') ?>">Privacy Policy</a> describes how we handle personal information.</p>

    <h2 class="legal-h2">Contact</h2>
    <p>Questions about these Terms: <a href="mailto:<?= esc_attr($support) ?>"><?= esc_title($support) ?></a>.</p>
  </div>
</div>
<style>
.legal-page .legal-h2{font-size:1.05rem;color:#e5e7eb;margin:1.25rem 0 .5rem}
.legal-page .legal-card p{color:#d1d5db;line-height:1.55;margin-bottom:.75rem}
.legal-page .legal-card a{color:#93c5fd}
</style>
