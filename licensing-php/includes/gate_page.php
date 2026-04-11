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
  body.gate-page{font-family:'Segoe UI',system-ui,sans-serif;background:transparent;color:#d1d5db;min-height:100vh;margin:0;isolation:isolate}
  #bsafe-bg-layer{position:fixed;inset:0;z-index:0;pointer-events:none;background:#0b0f19}
  #bsafe-bg-layer{background:radial-gradient(1200px 600px at 20% -10%,rgba(37,99,235,.16),transparent 60%),radial-gradient(900px 500px at 90% 10%,rgba(22,163,74,.10),transparent 60%),url('<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/hero-bg-tile.jpg') ?>');background-repeat:no-repeat,no-repeat,repeat;background-size:auto,auto,2048px auto;background-position:center,center,0 0}
  body.gate-page{padding-bottom:5rem}
  </style>
</head>
<body class="gate-page">
<div id="bsafe-bg-layer" aria-hidden="true"></div>
<nav class="nav-bar" role="navigation">
  <a href="<?= htmlspecialchars($base ? $base . '/' : '/') ?>" class="brand" aria-label="BSAFE home">
    <img src="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/banner-main.png') ?>" alt="BSAFE" class="brand-logo-img">
  </a>
  <button type="button" class="nav-toggle" id="nav-toggle" aria-label="Toggle menu" aria-expanded="false" aria-controls="nav-links">
    <span class="nav-toggle-bar"></span>
    <span class="nav-toggle-bar"></span>
    <span class="nav-toggle-bar"></span>
  </button>
  <div class="nav-mobile-backdrop" id="nav-mobile-backdrop" aria-hidden="true"></div>
  <div class="nav-links" id="nav-links">
    <a href="<?= htmlspecialchars($base ? $base . '/store' : '/store') ?>">Store</a>
    <a href="<?= htmlspecialchars($base ? $base . '/docs' : '/docs') ?>">Docs</a>
    <a href="<?= htmlspecialchars($base ? $base . '/downloads' : '/downloads') ?>">Downloads</a>
    <a href="#gate-form" class="nav-active">Sign in</a>
  </div>
</nav>
<div class="hero gate-hero">
  <img src="<?= htmlspecialchars(($base ? $base . '/' : '/') . 'images/banner-main.png') ?>" alt="BSAFE" class="hero-banner">
  <div class="hero-inner gate-hero-copy">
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
  var toggle=document.getElementById('nav-toggle');
  var nav=document.querySelector('.nav-bar');
  if(toggle&&nav){
    var backdrop=document.getElementById('nav-mobile-backdrop');
    var links=document.getElementById('nav-links');
    function syncMenuUi(){
      var open=nav.classList.contains('nav-open');
      toggle.setAttribute('aria-expanded',open?'true':'false');
      if(backdrop) backdrop.setAttribute('aria-hidden',open?'false':'true');
      document.body.style.overflow=open?'hidden':'';
    }
    function closeMenu(){ nav.classList.remove('nav-open'); syncMenuUi(); }
    toggle.addEventListener('click',function(){
      nav.classList.toggle('nav-open');
      syncMenuUi();
    });
    if(backdrop) backdrop.addEventListener('click',closeMenu);
    if(links) links.addEventListener('click',function(e){ if(e.target.closest('a')) closeMenu(); });
    document.addEventListener('keydown',function(e){ if(e.key==='Escape'&&nav.classList.contains('nav-open')) closeMenu(); });
  }
})();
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
