<?php
/**
 * Public security page (audit W14.A).
 * Canonical URL: {siteUrl}{basePath}/legal/security
 *
 * Mirrors /SECURITY.md from the source repo and links to the
 * machine-readable /.well-known/security.txt.
 */
$base = $basePath ?? '';
$company = $BRANDING['companyName'] ?? 'BSAFE Software';
$domain = $BRANDING['domain'] ?? 'bsafesoft.com';
$securityEmail = 'security@' . $domain;
?>
<div class="wrap legal-page">
  <header class="portal-page-header">
    <h1>Security &amp; Disclosure Policy</h1>
    <p class="subtitle text-muted">Public mirror of <code>/SECURITY.md</code> &mdash; canonical machine-readable record at <a href="/.well-known/security.txt"><code>/.well-known/security.txt</code></a>.</p>
  </header>

  <div class="card legal-card">

    <h2 class="legal-h2">Reporting a vulnerability</h2>
    <p>
      Send a written report to
      <a href="mailto:<?= esc_attr($securityEmail) ?>"><?= esc_title($securityEmail) ?></a>.
      Encrypt sensitive material with our PGP key (linked from
      <code>/.well-known/security.txt</code>). We acknowledge receipt within
      <strong>2 business days</strong>.
    </p>

    <h2 class="legal-h2">Scope</h2>
    <ul class="legal-list">
      <li>The BSAFE Agent (<code>bsafe.exe</code>, <code>bsafe_service.exe</code>, <code>bsafe_ui.exe</code>) and its named-pipe IPC.</li>
      <li>The BSAFE Manager (<code>bsafe_manager.exe</code>) HTTP/WebSocket surface.</li>
      <li>The BSAFE PE Builder (<code>bsafe_pe_builder.exe</code>) and the recovery ISO build pipeline.</li>
      <li>The licensing portal at <code>https://www.<?= esc_title($domain) ?></code>, all <code>/api/*</code> endpoints.</li>
      <li>The recovery-Linux live ISO and the WinPE recovery image.</li>
    </ul>

    <h2 class="legal-h2">Out of scope</h2>
    <ul class="legal-list">
      <li>Findings against third-party services we depend on (Stripe, PayPal, hosting providers). Report those directly to the vendor.</li>
      <li>Self-XSS or social engineering of our employees.</li>
      <li>Denial-of-service against production endpoints. Coordinate load testing with us first.</li>
      <li>Missing security headers without a demonstrable exploit chain.</li>
    </ul>

    <h2 class="legal-h2">Triage SLA</h2>
    <ul class="legal-list">
      <li><strong>Acknowledgement:</strong> 2 business days.</li>
      <li><strong>Initial triage and severity assignment:</strong> 5 business days.</li>
      <li><strong>Patch (P0, actively exploitable):</strong> within 14 calendar days.</li>
      <li><strong>Patch (P1, high-impact):</strong> within 30 calendar days.</li>
      <li><strong>Patch (P2, lower-impact):</strong> within 90 calendar days or in the next minor release.</li>
    </ul>

    <h2 class="legal-h2">Coordinated disclosure</h2>
    <p>
      We ask for a <strong>90-day coordinated disclosure window</strong> from
      first report. We will work with you to publish a CVE and a credit when
      the patch ships, and we are happy to bring publication forward when a
      fix is available sooner.
    </p>

    <h2 class="legal-h2">Safe harbor</h2>
    <p>
      Good-faith research conducted within scope, without service degradation
      and without exfiltrating personal data, will not be subject to legal
      action by <?= esc_title($company) ?>. We will not pursue civil or
      criminal claims, and we will work with you in any required dialog with
      law enforcement.
    </p>

    <h2 class="legal-h2">Hall of fame</h2>
    <p>
      Researchers who report a valid issue may, with consent, be credited
      on our acknowledgements page. We do not currently run a paid bounty;
      cash bounties are on the SaaS-tier roadmap.
    </p>

    <h2 class="legal-h2">Related documents</h2>
    <ul class="legal-list">
      <li><a href="/.well-known/security.txt"><code>/.well-known/security.txt</code></a> &mdash; machine-readable contact + PGP key.</li>
      <li><a href="<?= esc_attr($base . '/legal/dpa') ?>">/legal/dpa</a> &mdash; Data Processing Agreement (Article 28).</li>
      <li><a href="<?= esc_attr($base . '/legal/sub-processors') ?>">/legal/sub-processors</a> &mdash; current sub-processors.</li>
      <li><a href="<?= esc_attr($base . '/privacy') ?>">Privacy Policy</a>.</li>
      <li>In the source repository: <code>SECURITY.md</code>, <code>docs/SECURITY_THREAT_MODEL.md</code>, <code>docs/AUDIT_2026_04.md</code>, and <code>docs/AUDIT_2026_04_CLOSURE.md</code>.</li>
    </ul>
  </div>
</div>
<style>
.legal-page .legal-h2{font-size:1.05rem;color:#e5e7eb;margin:1.25rem 0 .5rem}
.legal-page .legal-list{margin:.5rem 0 0;padding-left:1.25rem;color:#d1d5db;line-height:1.55}
.legal-page .legal-list li{margin-bottom:.65rem}
.legal-page .legal-card p{color:#d1d5db;line-height:1.55}
.legal-page .legal-card a{color:#93c5fd}
.legal-page code{background:#0b1220;border:1px solid #1f2937;border-radius:.25rem;padding:0 .25rem;color:#e5e7eb}
</style>
