<?php
/** Portal analytics page (redirects to Admin > Activity in normal routing). */
$base = $basePath ?? '';
?>
<div class="wrap wrap-wide">
  <header class="portal-page-header">
  <h1>Activity</h1>
  <p class="subtitle">Portal rollups and security events. Admin only.</p>
  </header>
  <div id="noauth" class="msg msg-error hidden">Admin access required. <a href="<?= $base ?>/login" style="color:#fca5a5">Sign in</a> first.</div>
  <div id="authed" class="hidden">
    <div class="analytics-grid">
      <div class="analytics-section">
        <div class="card">
          <h3>Activity over time</h3>
          <p class="text-muted mb-1">Page views, attacks, downloads, and errors by hour (UTC).</p>
          <div class="analytics-range">
            <button class="btn-outline btn-sm analytics-range-btn active" data-hours="24">24h</button>
            <button class="btn-outline btn-sm analytics-range-btn" data-hours="72">3 days</button>
            <button class="btn-outline btn-sm analytics-range-btn" data-hours="168">7 days</button>
          </div>
          <div id="trafficChart" class="analytics-chart hydrate-pending" aria-label="Traffic chart"><span class="bsafe-spinner"></span> Loading...</div>
        </div>
      </div>
      <div class="analytics-section">
        <div class="card">
          <h3>Summary</h3>
          <div id="analyticsSummary" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
        </div>
        <div class="card analytics-error-section">
          <h3>Recent errors</h3>
          <div id="analyticsRecentErrors" class="analytics-error-list hydrate-pending" aria-live="polite"><span class="bsafe-spinner"></span> Loading...</div>
        </div>
        <div class="card analytics-error-section">
          <h3>Recent blocked attempts</h3>
          <div id="analyticsRecentAttacks" class="analytics-error-list hydrate-pending" aria-live="polite"><span class="bsafe-spinner"></span> Loading...</div>
        </div>
        <div class="card">
          <h3>Site health</h3>
          <p class="text-muted mb-1">Full event log is in Admin &gt; Logs.</p>
          <a href="<?= htmlspecialchars(($adminBaseUrl ?? '/') . '/logs', ENT_QUOTES, 'UTF-8') ?>" class="btn-outline btn-sm mt-1">Open Admin &gt; Logs</a>
        </div>
      </div>
    </div>
  </div>
</div>
<?php
$GLOBALS['analytics_script'] = '<script src="' . htmlspecialchars($base, ENT_QUOTES, 'UTF-8') . '/js/analytics.js"></script>';
?>
