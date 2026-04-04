<?php
/**
 * Staging gate page: parking/coming soon design with nav and login.
 * Shown when "Require sign-in to access site" is enabled and user is not past the gate.
 * Expects: $basePath, $action (form POST URL), csrf_field() output.
 */
$base = $basePath ?? '';
$n = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
require_once __DIR__ . '/../includes/branding.php';
$siteUrl = $BRANDING['siteUrl'] ?? 'https://www.bsafesoft.com';
$domain = $BRANDING['domain'] ?? 'bsafesoft.com';
?>
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>BSAFE – Enterprise Backup and Recovery | Coming Soon</title>
  <meta name="description" content="BSAFE enterprise backup and recovery for Windows and Microsoft platforms. Encrypted storage, incremental retention, disk imaging, bare-metal recovery.">
  <meta name="robots" content="index, follow">
  <meta name="theme-color" content="#0b0f19">
  <link rel="preload" as="image" href="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/hero-bg-tile.jpg') ?>" fetchpriority="high">
  <link rel="icon" type="image/png" sizes="32x32" href="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/favicon-32x32.png') ?>">
  <link rel="icon" type="image/png" sizes="16x16" href="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/favicon-16x16.png') ?>">
  <link rel="stylesheet" href="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'css/style.css') ?>">
  <style<?= $n ?>>
  body.gate-page{font-family:'Segoe UI',system-ui,sans-serif;background:#0b0f19;color:#d1d5db;min-height:100vh;margin:0}
  #bsafe-bg-layer{position:fixed;inset:0;z-index:-1;pointer-events:none;background:#0b0f19}
  #bsafe-bg-layer{background:radial-gradient(1200px 600px at 20% -10%,rgba(37,99,235,.16),transparent 60%),radial-gradient(900px 500px at 90% 10%,rgba(22,163,74,.10),transparent 60%),linear-gradient(rgba(11,15,25,.75),rgba(11,15,25,.9)),url('<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/hero-bg-tile.jpg') ?>');background-repeat:no-repeat,no-repeat,no-repeat,repeat;background-size:auto,auto,auto,512px auto;background-position:center,center,center,0 0}
  .gate-hero{min-height:60vh;display:flex;flex-direction:column;justify-content:center;align-items:center;padding:3rem 1.5rem 4rem;text-align:center}
  .gate-hero .hero-banner{margin-bottom:2rem}
  .gate-cs-headline{font-size:clamp(1.75rem,5vw,2.75rem);font-weight:700;color:#f9fafb;letter-spacing:.02em;margin-bottom:.75rem;line-height:1.2;text-shadow:0 0 40px rgba(96,165,250,.2)}
  .gate-cs-tagline{color:#9ca3af;font-size:1.1rem;max-width:420px;margin:0 auto 2rem;line-height:1.5}
  .gate-cs-badge{display:inline-block;padding:.4rem .9rem;background:rgba(37,99,235,.2);border:1px solid rgba(59,130,246,.4);border-radius:9999px;color:#93c5fd;font-size:.85rem;font-weight:600;letter-spacing:.05em;text-transform:uppercase;margin-top:1rem;animation:gate-cs-glow 2.5s ease-in-out infinite}
  @keyframes gate-cs-glow{0%,100%{box-shadow:0 0 12px rgba(59,130,246,.15)}50%{box-shadow:0 0 24px rgba(59,130,246,.25)}}
  .gate-form-card{max-width:360px;margin:2rem auto 3rem;padding:1.5rem}
  body.gate-page{padding-bottom:5rem}
  </style>
</head>
<body class="gate-page">
<div id="bsafe-bg-layer" aria-hidden="true"></div>
<nav>
  <a href="<?= htmlspecialchars($base ? $base . '/' : '/') ?>" class="brand" aria-label="BSAFE home">
    <img src="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/banner-main.png') ?>" alt="BSAFE" class="brand-logo-img">
  </a>
  <a href="<?= htmlspecialchars($base ? $base . '/store' : '/store') ?>">Store</a>
  <a href="<?= htmlspecialchars($base ? $base . '/docs' : '/docs') ?>">Docs</a>
  <a href="<?= htmlspecialchars($base ? $base . '/downloads' : '/downloads') ?>">Downloads</a>
  <a href="#gate-form" class="nav-active">Sign in</a>
</nav>
<div class="hero gate-hero">
  <img src="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/banner-main.png') ?>" alt="BSAFE" class="hero-banner">
  <div class="hero-inner" style="background:transparent;border:none;box-shadow:none">
    <h1 class="gate-cs-headline">Coming Soon</h1>
    <p class="gate-cs-tagline">We're building enterprise-grade backup and recovery solutions for Microsoft Platforms with friendly licensing, incremental retention schemes, encrypted storage, disk images or bare-metal recovery.</p>
    <span class="gate-cs-badge">In development</span>
  </div>
</div>
<div id="gate-form" class="wrap">
  <div class="card gate-form-card">
    <h3>Sign in to continue</h3>
    <p class="text-muted mb-1" style="font-size:.9rem">Sign in with your account email and password.</p>
    <form method="post" action="<?= htmlspecialchars($action) ?>">
      <?= $gateCsrfField ?? '' ?>
      <label for="gate_email">Email</label>
      <input type="email" id="gate_email" name="gate_email" required autocomplete="username">
      <label for="gate_password">Password</label>
      <div class="pw-wrap"><input type="password" id="gate_password" name="gate_password" required autocomplete="current-password"></div>
      <button type="submit" class="btn">Continue</button>
    </form>
  </div>
</div>
<footer>
  <a href="<?= htmlspecialchars($siteUrl) ?>"><?= htmlspecialchars($BRANDING['companyName'] ?? 'BSAFE Software') ?></a> &nbsp;&ndash;&nbsp; &#169; <?= date('Y') ?> <?= htmlspecialchars($domain) ?>. &nbsp;&ndash;&nbsp; All rights reserved.
</footer>
<div id="cookie-notice" class="cookie-notice" role="status" aria-live="polite">
  <span>We use essential cookies only when you sign in. No tracking or advertising.</span>
  <button type="button" class="cookie-notice-ok" id="cookie-notice-ok" aria-label="Accept and dismiss">OK</button>
</div>
<script<?= $n ?>>
(function(){
  var eyeOn='<svg class="pw-icon-on" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>';
  var eyeOff='<svg class="pw-icon-off" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0112 20c-7 0-11-8-11-8a18.45 18.45 0 015.06-5.94M9.9 4.24A9.12 9.12 0 0112 4c7 0 11 8 11 8a18.5 18.5 0 01-2.16 3.19m-6.72-1.07a3 3 0 11-4.24-4.24"/><line x1="1" y1="1" x2="23" y2="23"/></svg>';
  document.querySelectorAll('.pw-wrap').forEach(function(w){
    if(w.querySelector('.pw-toggle-btn'))return;
    var i=w.querySelector('input[type="password"]');
    if(!i)return;
    var b=document.createElement('button');b.type='button';b.className='pw-toggle-btn';b.setAttribute('aria-label','Show password');b.setAttribute('title','Show password');b.innerHTML=eyeOn+eyeOff;
    b.addEventListener('click',function(){var v=i.type==='text';i.type=v?'password':'text';w.classList.toggle('pw-visible',!v);b.setAttribute('aria-label',v?'Show password':'Hide password');b.setAttribute('title',v?'Show password':'Hide password');});
    w.appendChild(b);
  });
})();
(function(){
  try {
    if (localStorage.getItem('bsafe_cookie_notice_seen')) {
      var el = document.getElementById('cookie-notice');
      if (el) el.classList.add('hidden');
    } else {
      var btn = document.getElementById('cookie-notice-ok');
      if (btn) btn.addEventListener('click', function() {
        try { localStorage.setItem('bsafe_cookie_notice_seen', '1'); } catch(e) {}
        var n = document.getElementById('cookie-notice');
        if (n) n.classList.add('hidden');
      });
    }
  } catch(e) {}
})();
</script>
</body>
</html>
