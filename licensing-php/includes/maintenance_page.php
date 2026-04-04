<?php
/**
 * Maintenance page: shown when maintenance mode is on. No login.
 * Standalone (no nav). Uses same background as gate; card and wrap match site templates.
 * Expects: $basePath. Uses branding for logo and footer.
 */
$base = $basePath ?? '';
$baseUrl = $base ? rtrim($base, '/') . '/' : '/';
$n = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
require_once __DIR__ . '/branding.php';
$siteUrl = $BRANDING['siteUrl'] ?? 'https://www.bsafesoft.com';
$domain = $BRANDING['domain'] ?? 'bsafesoft.com';
$companyName = $BRANDING['companyName'] ?? 'BSAFE Software';
$productName = $BRANDING['productName'] ?? 'BSAFE';
$heroBg = $baseUrl . 'images/hero-bg-tile.jpg';
?>
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title><?= htmlspecialchars($productName) ?> – Maintenance</title>
  <meta name="robots" content="noindex, nofollow">
  <meta name="theme-color" content="#0b0f19">
  <link rel="icon" type="image/png" sizes="32x32" href="<?= htmlspecialchars($baseUrl . 'images/favicon-32x32.png') ?>">
  <link rel="icon" type="image/png" sizes="16x16" href="<?= htmlspecialchars($baseUrl . 'images/favicon-16x16.png') ?>">
  <link rel="stylesheet" href="<?= htmlspecialchars($baseUrl . 'css/style.css') ?>">
  <style<?= $n ?>>
  body.maint-page{font-family:'Segoe UI',system-ui,sans-serif;background:#0b0f19;color:#d1d5db;min-height:100vh;margin:0;overflow-x:hidden;display:flex;flex-direction:column;align-items:center;justify-content:center}
  #bsafe-bg-layer{position:fixed;inset:0;z-index:-1;pointer-events:none;background:#0b0f19}
  #bsafe-bg-layer{background:radial-gradient(1200px 600px at 20% -10%,rgba(37,99,235,.16),transparent 60%),radial-gradient(900px 500px at 90% 10%,rgba(22,163,74,.10),transparent 60%),linear-gradient(rgba(11,15,25,.75),rgba(11,15,25,.9)),url('<?= htmlspecialchars($heroBg) ?>');background-repeat:no-repeat,no-repeat,no-repeat,repeat;background-size:auto,auto,auto,512px auto;background-position:center,center,center,0 0}
  .maint-wrap{width:100%;max-width:720px;margin:0 auto;padding:2rem 1.5rem 4rem;text-align:center}
  .maint-brand{margin-bottom:1.25rem}
  .maint-brand img{max-height:52px;width:auto;display:block;margin:0 auto}
  .maint-hero-img{margin:0 auto 1.5rem;max-width:320px;width:85%}
  .maint-hero-img img{width:100%;height:auto;display:block;margin:0 auto;filter:drop-shadow(0 0 24px rgba(59,130,246,.25));image-rendering:auto}
  .maint-card{max-width:28rem;margin:0 auto}
  .maint-card .card{margin-bottom:0}
  .maint-headline{font-size:clamp(1.5rem,4.5vw,2rem);font-weight:700;color:#f9fafb;letter-spacing:.02em;margin:0 0 .75rem;line-height:1.2;text-shadow:0 0 40px rgba(96,165,250,.2)}
  .maint-message{color:#9ca3af;font-size:1rem;line-height:1.6;margin:0 0 1.5rem}
  .maint-bar-wrap{width:100%;max-width:280px;height:6px;background:rgba(30,41,59,.9);border-radius:999px;margin:0 auto .75rem;overflow:hidden}
  .maint-bar{height:100%;width:40%;border-radius:999px;background:linear-gradient(90deg,#3b82f6,#22d3ee);animation:maint-pulse 1.8s ease-in-out infinite}
  @keyframes maint-pulse{0%,100%{transform:translateX(-20%);opacity:.9}50%{transform:translateX(180%);opacity:1}}
  .maint-check{color:#6b7280;font-size:.9rem;margin:0}
  .maint-footer{margin-top:2.5rem;padding-top:1.5rem;font-size:.8rem;color:#6b7280}
  @media(max-width:600px){.maint-wrap{padding:1.5rem 1rem 3rem}.maint-brand img{max-height:44px}.maint-hero-img{max-width:260px;margin-bottom:1.25rem}.maint-headline{font-size:1.4rem}.maint-message{font-size:.95rem}}
  @media(max-width:480px){.maint-wrap{padding:1rem .75rem 2.5rem}.maint-hero-img{max-width:220px;margin-bottom:1rem}.card{padding:1rem}}
  </style>
</head>
<body class="maint-page">
<div id="bsafe-bg-layer" aria-hidden="true"></div>
<main class="maint-wrap">
  <div class="maint-brand">
    <a href="<?= htmlspecialchars($siteUrl) ?>" aria-label="<?= htmlspecialchars($productName) ?> home">
      <img src="<?= htmlspecialchars($baseUrl . 'images/banner-main.png') ?>" alt="<?= htmlspecialchars($productName) ?>">
    </a>
  </div>
  <div class="maint-hero-img" aria-hidden="true">
    <img src="<?= htmlspecialchars($baseUrl . 'images/bugfight.png') ?>" alt="" width="320" height="auto">
  </div>
  <div class="maint-card">
    <div class="card">
      <h3 class="maint-headline">We'll Be Right Back!</h3>
      <p class="maint-message text-muted">Our site is currently undergoing maintenance. We'll be back online shortly so everything runs smoothly. Thank you for your patience.</p>
      <div class="maint-bar-wrap"><div class="maint-bar" role="presentation"></div></div>
      <p class="maint-check text-muted">Please check back soon...</p>
    </div>
  </div>
  <footer class="maint-footer">
    <?= htmlspecialchars($companyName) ?> &nbsp;&ndash;&nbsp; &copy; <?= date('Y') ?> <?= htmlspecialchars($domain) ?>. All rights reserved.
  </footer>
</main>
</body>
</html>
