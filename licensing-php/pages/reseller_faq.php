<?php
/** Reseller FAQ: discount tiers, how to qualify, link to account. */
$base = $basePath ?? '';
?>
<div class="wrap wrap-wide">
  <header class="portal-page-header">
  <h1>Reseller FAQ</h1>
  <p class="subtitle">Pricing, discounts, and how to qualify for better rates</p>
  </header>

  <div class="card">
    <h3>Discount tiers</h3>
    <p>BSAFE offers volume discounts to approved resellers. Your tier is set when your account is created and can be upgraded based on performance.</p>
    <table>
      <thead><tr><th>Tier</th><th>Discount</th><th>Typical use</th></tr></thead>
      <tbody>
        <tr><td><strong>Standard</strong></td><td>25 to 30%</td><td>New partners, volume resellers, MSPs</td></tr>
        <tr><td><strong>Partner</strong></td><td>30 to 40%</td><td>Committed partners with volume or revenue targets</td></tr>
        <tr><td><strong>Strategic</strong></td><td>40 to 50%</td><td>Top-tier partners with strong commitment and volume</td></tr>
      </tbody>
    </table>
  </div>

  <div class="card">
    <h3>How to get a better discount</h3>
    <ul>
      <li><strong>Volume:</strong> Higher committed monthly volume (e.g. 50+ seats) can qualify for Partner tier.</li>
      <li><strong>Channel:</strong> MSPs and managed service providers often start at 25 to 35%.</li>
      <li><strong>Track record:</strong> Consistent sales over 3 to 6 months can unlock tier upgrades.</li>
      <li><strong>Support:</strong> Partners who handle first-line support may receive additional margin.</li>
    </ul>
    <p class="text-muted mt-1">Contact your account manager or <a href="<?= $base ?>/support">support</a> to discuss upgrading your tier.</p>
  </div>

  <div class="card">
    <h3>Your current pricing</h3>
    <p>When you log in to your account, your reseller dashboard shows your current discount and pricing. If you do not see a reseller section, you may not yet have an approved reseller account.</p>
    <p><a href="<?= $base ?>/login?redirect=<?= urlencode($base . '/account') ?>">View your account</a> (sign in required)</p>
  </div>

  <div class="card">
    <h3>API and integration</h3>
    <p>Approved resellers receive an API key to call <code>POST /api/reseller/purchase</code> from their web or mobile apps. Use the <code>X-Api-Key</code> header. See <a href="<?= $base ?>/docs/licensing">Licensing docs</a> for the full API reference.</p>
  </div>

  <p class="mt-2"><a href="<?= $base ?>/reseller-signup">Apply for reseller status</a> | <a href="<?= $base ?>/store">View plans</a></p>
</div>
