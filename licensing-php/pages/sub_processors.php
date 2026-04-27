<?php
/**
 * Public sub-processors page (audit W14.A).
 * Canonical URL: {siteUrl}{basePath}/legal/sub-processors
 *
 * Required by GDPR Art. 28(2) and named explicitly in our DPA section 6.
 * Customers subscribed to change-notification (Admin -> Audit -> Sub-processor
 * notifications) get an email when this page is updated; the on-page notice
 * here is the canonical record either way.
 */
$base = $basePath ?? '';
$company = $BRANDING['companyName'] ?? 'BSAFE Software';
$domain = $BRANDING['domain'] ?? 'bsafesoft.com';
$legalEmail = 'legal@' . $domain;
?>
<div class="wrap legal-page">
  <header class="portal-page-header">
    <h1>Sub-processors</h1>
    <p class="subtitle text-muted">Last reviewed: April 2026 &mdash; published in accordance with our <a href="<?= esc_attr($base . '/legal/dpa') ?>">Data Processing Agreement</a> Section 6.</p>
  </header>

  <div class="card legal-card">
    <p>
      A sub-processor is any third party we engage that processes personal
      data on behalf of our customers acting as data controllers. This page
      lists every current sub-processor, the activity each performs, the
      processing region, and the safeguard under which any cross-border
      transfer is performed.
    </p>

    <p>
      <strong>Notice of change.</strong> We will publish any addition or
      replacement of a sub-processor on this page <strong>at least 30
      calendar days before</strong> the change takes effect. Customers may
      object on reasonable data-protection grounds within those 30 days; if
      no objection is received the change takes effect on the published date.
      To receive change notifications by email, sign in and toggle
      <em>Account &rarr; Notifications &rarr; Sub-processor changes</em>.
    </p>

    <h2 class="legal-h2">Self-hosted product (default)</h2>
    <p>
      For the self-hosted BSAFE product (manager + agent + licensing portal
      installed on customer infrastructure) we engage <strong>only</strong>
      the sub-processors below. Backup payloads never leave the customer's
      own repository unless the customer explicitly chooses a third-party
      destination.
    </p>

    <table class="sp-table">
      <thead>
        <tr><th>Sub-processor</th><th>Activity</th><th>Region</th><th>Safeguard</th></tr>
      </thead>
      <tbody>
        <tr>
          <td>Stripe Payments Europe Ltd</td>
          <td>Payment processing for licensing (Card)</td>
          <td>Ireland (with US transfers under Stripe's SCCs)</td>
          <td>SCC + Stripe DPA</td>
        </tr>
        <tr>
          <td>PayPal (Europe) S.&agrave; r.l. et Cie, S.C.A</td>
          <td>Payment processing for licensing (PayPal)</td>
          <td>Luxembourg (with US transfers under PayPal's SCCs)</td>
          <td>SCC + PayPal DPA</td>
        </tr>
      </tbody>
    </table>

    <h2 class="legal-h2">SaaS-hosted product (when active)</h2>
    <p>
      The SaaS-tier hosted manager and licensing API are on the roadmap. When
      they go live, the additional sub-processors used to host them will
      appear in the table below. Customers using only the self-hosted
      product are unaffected by these rows.
    </p>

    <table class="sp-table">
      <thead>
        <tr><th>Sub-processor</th><th>Activity</th><th>Region</th><th>Safeguard</th></tr>
      </thead>
      <tbody>
        <tr>
          <td><em>Hosting provider (TBA before SaaS go-live)</em></td>
          <td>Manager + licensing API hosting (SaaS tier)</td>
          <td>EEA region of customer choice</td>
          <td>SCC + provider DPA</td>
        </tr>
        <tr>
          <td><em>Transactional email provider (TBA before SaaS go-live)</em></td>
          <td>Outbound email (license keys, password reset, alerts)</td>
          <td>EEA region of customer choice</td>
          <td>SCC + provider DPA</td>
        </tr>
      </tbody>
    </table>

    <h2 class="legal-h2">Change history</h2>
    <ul class="legal-list">
      <li><strong>April 2026.</strong> Initial publication. Active sub-processors: Stripe, PayPal. SaaS-tier providers placeholdered.</li>
    </ul>

    <h2 class="legal-h2">Contact</h2>
    <p>Objections, questions, and DPA-related correspondence: <a href="mailto:<?= esc_attr($legalEmail) ?>"><?= esc_title($legalEmail) ?></a>.</p>
  </div>
</div>
<style>
.legal-page .legal-h2{font-size:1.05rem;color:#e5e7eb;margin:1.25rem 0 .5rem}
.legal-page .legal-list{margin:.5rem 0 0;padding-left:1.25rem;color:#d1d5db;line-height:1.55}
.legal-page .legal-list li{margin-bottom:.65rem}
.legal-page .legal-card p{color:#d1d5db;line-height:1.55}
.legal-page .legal-card a{color:#93c5fd}
.sp-table{width:100%;border-collapse:collapse;margin:.75rem 0;color:#d1d5db}
.sp-table th,.sp-table td{border:1px solid #374151;padding:.45rem .6rem;text-align:left;font-size:.92rem;vertical-align:top}
.sp-table th{background:#0b1220;color:#e5e7eb;font-weight:600}
.sp-table em{color:#9ca3af}
</style>
