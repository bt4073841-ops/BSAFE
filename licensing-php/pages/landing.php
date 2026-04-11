<?php
/** Landing page. */
$bp = $basePath ?? '';
?>
<div class="hero hero--home">
  <div class="hero-above">
    <h1 class="hero-tagline hero-tagline--quote">Low-Cost, Enterprise Quality!</h1>
  </div>
  <img src="<?= htmlspecialchars($bp, ENT_QUOTES, 'UTF-8') ?>/images/banner-main.png" alt="BSAFE" class="hero-banner" decoding="async" fetchpriority="high">
  <div class="hero-below">
    <p class="lead">Incremental, encrypted backup and bare-metal recovery for Windows servers and fleets. Enterprise-grade protection with pricing aimed at teams of every size. Browse plans and docs anytime; sign in when you are ready to buy.</p>
    <div class="hero-below-panel">
      <ul class="hero-value-list">
        <li>Incremental forever and AES-256 encryption</li>
        <li>Bare-metal and granular file recovery</li>
        <li>Central management with BSAFE Manager</li>
      </ul>
      <div class="hero-actions">
        <a href="<?= htmlspecialchars($bp, ENT_QUOTES, 'UTF-8') ?>/store" class="btn btn-lg btn-green">View plans &amp; pricing</a>
        <a href="<?= htmlspecialchars($bp, ENT_QUOTES, 'UTF-8') ?>/docs" class="btn btn-lg btn-outline hero-btn-secondary">Documentation</a>
      </div>
    </div>
  </div>
</div>
<div class="wrap-wide">
  <div class="features-grid">
    <div class="feature-card">
      <h3>Incremental forever</h3>
      <p>After the first full backup, only changed blocks are stored. Saves storage and time without sacrificing restore speed.</p>
    </div>
    <div class="feature-card">
      <h3>AES-256 encryption</h3>
      <p>Client-side encryption with keys that never leave your machine. Your data stays private even on untrusted storage.</p>
    </div>
    <div class="feature-card">
      <h3>Bare-metal restore</h3>
      <p>Recover an entire machine from scratch, including OS, drivers, and data, straight from a BSAFE repository.</p>
    </div>
    <div class="feature-card">
      <h3>Delta backup</h3>
      <p>Block-level deduplication across snapshots keeps your repository compact without manual maintenance.</p>
    </div>
    <div class="feature-card">
      <h3>Granular file recovery</h3>
      <p>Recover any file without a full restore. Extract single files directly from the repository by path, no image mount required.</p>
    </div>
    <div class="feature-card">
      <h3>Fleet management</h3>
      <p>Manage agents from BSAFE Manager: remote commands, heartbeat monitoring, and centralized control for growing deployments.</p>
    </div>
    <div class="feature-card" style="border-style:dashed;opacity:.95">
      <h3>On the roadmap</h3>
      <p>Broader <strong>cloud storage</strong> integration is in the product plan: native object-storage destinations (for example S3-compatible and Azure Blob), clearer typed &quot;locations&quot; in the UI beyond a single path string, and stronger recovery-media support for provider-specific auth. Nothing here is a shipping promise or date; see <a href="<?= htmlspecialchars($bp, ENT_QUOTES, 'UTF-8') ?>/docs/agent">Documentation → Agent</a> for a short roadmap note.</p>
    </div>
  </div>
</div>
