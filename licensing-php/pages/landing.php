<?php
/** Landing page. */
?>
<div class="hero">
  <img src="<?= $basePath ?? '' ?>/images/banner-main.png" alt="BSAFE" class="hero-banner">
  <div class="hero-inner">
    <h1>Enterprise-grade backup.<br>Simple recovery.</h1>
    <p class="lead">BSAFE protects your Windows servers with incremental, encrypted, bare-metal-ready backups. Manage licenses, machines, and plans from one dashboard.</p>
    <a href="<?= $basePath ?? '' ?>/store" class="btn btn-lg btn-green">View plans &amp; pricing</a>
    <a href="<?= $basePath ?? '' ?>/docs" class="btn btn-lg btn-outline" style="margin-left:.5rem">Documentation</a>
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
      <p>Manage a fleet of agents from the BSAFE Manager dashboard. Remote commands, heartbeat monitoring, and centralized control for enterprise deployments.</p>
    </div>
  </div>
</div>
