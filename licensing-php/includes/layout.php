<?php
/**
 * Shared layout for portal pages.
 * Admin tab: shown if the signed-in user has the admin role.
 * Expects: $pageTitle, $activeNav, $bodyHtml, $basePath, $extraHead = '', $scriptHtml = ''
 */
if (!isset($basePath)) $basePath = '';
$basePathSafe = htmlspecialchars($basePath, ENT_QUOTES, 'UTF-8');
$nav = $activeNav ?? '';
$showAdminNav = !empty($_SESSION['bsafe_admin_ok']);
$link = function ($href, $label, $key) use ($basePath, $nav) {
    $cls = ($key === $nav) ? ' class="nav-active"' : '';
    return '<a href="' . $basePath . $href . '"' . $cls . '>' . esc_title($label) . '</a>';
};
?>
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <link rel="preload" as="image" href="<?= $basePathSafe ?>/images/hero-bg-tile.jpg" fetchpriority="high">
  <title><?= esc_title($pageTitle ?? 'BSAFE') ?></title>
  <meta name="description" content="BSAFE enterprise backup and recovery portal. Manage licenses, machines, and plans.">
  <meta name="robots" content="<?= esc_attr($robotsMeta ?? 'index, follow') ?>">
  <meta name="theme-color" content="#0b0f19">
  <?php require_once __DIR__ . '/session_config.php'; require_once __DIR__ . '/csrf.php'; csrf_ensure_token(); ?><meta name="csrf-token" content="<?= htmlspecialchars(csrf_token()) ?>">
  <meta property="og:title" content="<?= esc_attr($BRANDING['portalTitle']) ?>">
  <meta property="og:description" content="Enterprise backup and recovery, account, and admin portal.">
  <meta property="og:type" content="website">
  <meta property="og:url" content="<?= esc_attr($BRANDING['siteUrl']) ?>">
  <link rel="icon" type="image/png" sizes="32x32" href="<?= $basePathSafe ?>/images/favicon-32x32.png">
  <link rel="icon" type="image/png" sizes="16x16" href="<?= $basePathSafe ?>/images/favicon-16x16.png">
  <link rel="stylesheet" href="<?= $basePathSafe ?>/css/style.css">
  <style<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
  /* Critical fallback so admin and portal render correctly if external CSS is slow or blocked */
  body{font-family:'Segoe UI',system-ui,sans-serif;background:#0b0f19;color:#d1d5db;min-height:100vh;margin:0}
  #bsafe-bg-layer{position:fixed;inset:0;z-index:-1;pointer-events:none;background:#0b0f19}
  #bsafe-bg-layer:not(.bsafe-bg-admin){background:radial-gradient(1200px 600px at 20% -10%,rgba(37,99,235,.16),transparent 60%),radial-gradient(900px 500px at 90% 10%,rgba(22,163,74,.10),transparent 60%),linear-gradient(rgba(11,15,25,.75),rgba(11,15,25,.9)),url('<?= $basePathSafe ?>/images/hero-bg-tile.jpg');background-repeat:no-repeat,no-repeat,no-repeat,repeat;background-size:auto,auto,auto,512px auto;background-position:center,center,center,0 0}
  nav{background:#111827;border-bottom:1px solid #1f2937;padding:.75rem 2rem;display:flex;align-items:center;gap:1.5rem;flex-wrap:wrap;min-height:52px}
  nav .nav-links{display:flex;align-items:center;gap:1.5rem;flex-wrap:wrap}
  .nav-toggle{display:none;background:transparent;border:0;cursor:pointer;padding:.5rem;flex-direction:column;gap:5px;align-items:center;justify-content:center;color:#9ca3af}
  .nav-toggle-bar{display:block;width:22px;height:2px;background:currentColor;border-radius:1px}
  @media(max-width:768px){.nav-toggle{display:flex;order:2;margin-left:auto}.nav-mobile-backdrop{display:none;position:fixed;inset:0;background:rgba(0,0,0,.6);z-index:10000}.nav-links{display:flex;position:fixed;top:0;left:0;bottom:0;width:min(280px,85vw);background:#111827;flex-direction:column;align-items:stretch;gap:0;padding:2rem 0;z-index:10001;overflow-y:auto;box-shadow:4px 0 24px rgba(0,0,0,.5);visibility:hidden;transform:translateX(-100%);pointer-events:none}nav.nav-open .nav-mobile-backdrop{display:block}nav.nav-open .nav-links{visibility:visible;transform:translateX(0);pointer-events:auto}.nav-links a,.nav-links .nav-user{padding:1rem 1.5rem;border-bottom:1px solid #1f2937;font-size:1.05rem;min-height:44px;display:flex;align-items:center}.nav-links > *:last-child{border-bottom:0}}
  nav a{color:#9ca3af;text-decoration:none}
  nav a:hover{color:#fff}
  .wrap,.wrap-wide{max-width:960px;margin:0 auto;padding:2rem 1.5rem}
  .card{background:#111827;border:1px solid #1f2937;border-radius:.75rem;padding:1.25rem;margin-bottom:1rem}
  .card h3{font-size:1rem;color:#e5e7eb;margin-bottom:.75rem}
  label{display:block;margin:.5rem 0 .2rem;color:#9ca3af}
  input,select,textarea{display:block;width:100%;padding:.55rem;background:#1f2937;border:1px solid #374151;border-radius:.4rem;color:#e5e7eb;margin-bottom:.25rem;box-sizing:border-box}
  .btn,button{padding:.6rem 1.25rem;background:#2563eb;color:#fff;border:0;border-radius:.4rem;cursor:pointer;font-size:.9rem}
  .admin-tabs{display:flex;gap:.5rem;margin-bottom:1rem;flex-wrap:wrap}
  .admin-tabs a{padding:.4rem .75rem;background:#1f2937;color:#9ca3af;text-decoration:none;border-radius:.4rem}
  .admin-tabs a:hover,.admin-tab-active{background:#374151;color:#fff}
  nav .nav-user{color:#9ca3af;font-size:.85rem;margin-right:.25rem}
  .row{display:flex;gap:.75rem;flex-wrap:wrap}
  .row>*{flex:1;min-width:0}
  .text-muted{color:#6b7280;font-size:.85rem}
  .mb-1{margin-bottom:.5rem}
  .subtitle{color:#6b7280;margin-bottom:1.5rem;font-size:.9rem}
  table{width:100%;border-collapse:collapse}
  table th,table td{padding:.4rem .5rem;text-align:left;border-bottom:1px solid #1f2937}
  .oops-wrap{min-height:60vh;display:flex;align-items:center;justify-content:center;padding:2rem}
  .oops-card{max-width:420px;text-align:center}
  .oops-title{font-size:1.75rem;color:#7aa2f7;margin-bottom:.5rem}
  .oops-lead{color:#a9b1d6;margin-bottom:.75rem}
  .oops-detail{color:#6b7280;font-size:.9rem;margin-bottom:1.5rem}
  .oops-actions{display:flex;flex-wrap:wrap;gap:.5rem;justify-content:center}
  #bsafe-renderer-overlay{position:fixed;inset:0;background:rgba(11,15,25,.92);z-index:9999;display:flex;align-items:center;justify-content:center;transition:opacity .25s}
  #bsafe-renderer-overlay .bsafe-overlay-hero{position:absolute;width:0;height:0;opacity:0;pointer-events:none}
  #bsafe-renderer-overlay .bsafe-overlay-shade{display:none}
  #bsafe-renderer-overlay .bsafe-spinner{position:relative;z-index:2;width:24px;height:24px;border-width:2px}
  #bsafe-renderer-overlay.bsafe-overlay-admin{background-image:none;background:#0b0f19}
  #bsafe-renderer-overlay.bsafe-overlay-admin .bsafe-overlay-hero{display:none}
  #bsafe-renderer-overlay.bsafe-hidden{opacity:0;pointer-events:none}
  .bsafe-spinner{display:inline-block;width:32px;height:32px;border:3px solid #1f2937;border-top-color:#60a5fa;border-radius:50%;animation:bsafe-spin .7s linear infinite}
  .hydrate-pending .bsafe-spinner{display:inline-block;width:20px;height:20px;border:2px solid #374151;border-top-color:#60a5fa;border-radius:50%;animation:bsafe-spin .7s linear infinite;vertical-align:middle;margin-right:.5rem}
  @keyframes bsafe-spin{to{transform:rotate(360deg)}}
  </style>
  <?= $extraHead ?? '' ?>
</head>
<body class="bsafe-loading<?= ($nav === 'admin') ? ' bsafe-admin-page' : '' ?>">
<div id="bsafe-bg-layer" class="<?= ($nav === 'admin') ? 'bsafe-bg-admin' : '' ?>" aria-hidden="true"></div>
<div id="bsafe-renderer-overlay" class="<?= ($nav === 'admin') ? 'bsafe-overlay-admin' : '' ?>" role="status" aria-live="polite" aria-label="Loading">
  <img src="<?= $basePathSafe ?>/images/hero-bg-tile.jpg" alt="" class="bsafe-overlay-hero" fetchpriority="high">
  <div class="bsafe-spinner"></div>
</div>
<nav class="nav-bar" role="navigation">
  <a href="<?= $basePathSafe ?>/" class="brand" aria-label="BSAFE home">
    <img src="<?= $basePathSafe ?>/images/banner-main.png" alt="BSAFE" id="brand-logo" class="brand-logo-img">
  </a>
  <button type="button" class="nav-toggle" id="nav-toggle" aria-label="Toggle menu" aria-expanded="false" aria-controls="nav-links">
    <span class="nav-toggle-bar"></span>
    <span class="nav-toggle-bar"></span>
    <span class="nav-toggle-bar"></span>
  </button>
  <div class="nav-mobile-backdrop" id="nav-mobile-backdrop" aria-hidden="true"></div>
  <div class="nav-links" id="nav-links">
    <?= $link('/store', 'Store', 'store') ?>
    <?= $link('/docs', 'Docs', 'docs') ?>
    <?= $link('/downloads', 'Downloads', 'downloads') ?>
    <a href="<?= $basePathSafe ?>/login" id="nav-signin">Sign in</a>
    <a href="<?= $basePathSafe ?>/support" id="nav-support"<?= $nav === 'support' ? ' class="nav-active"' : '' ?> style="display:none">Support</a>
    <a href="<?= $basePathSafe ?>/account" id="nav-account"<?= $nav === 'account' ? ' class="nav-active"' : '' ?> style="display:none">Account</a>
    <a href="#" id="nav-admin"<?= $nav === 'admin' ? ' class="nav-active"' : '' ?> style="display:none;min-width:4.2em;">Admin</a>
    <span id="nav-user-email" class="nav-user" style="display:none" aria-label="Signed in as"></span>
    <a href="<?= $basePathSafe ?>/alerts" id="nav-alerts" title="Alerts"<?= $nav === 'alerts' ? ' class="nav-active"' : '' ?> style="display:none;position:relative"><span class="nav-alerts-icon" aria-hidden="true">&#x1F514;</span><span id="nav-alerts-badge" class="nav-alerts-badge hidden">0</span></a>
    <a href="#" id="nav-logout" style="display:none">Sign out</a>
  </div>
</nav>
<div id="bsafe-toast-container" class="bsafe-toast-container" role="status" aria-live="polite" aria-label="Notification"></div>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
window.BSAFE_BASE_PATH = <?= json_encode($basePath) ?>;
(function(){
  var TOAST_DURATION = 5000;
  var container = document.getElementById('bsafe-toast-container');
  function toast(text, type) {
    if (!container) return;
    var prev = container.querySelector('.bsafe-toast');
    if (prev) prev.remove();
    type = (type === 'success' || type === 'error' || type === 'info' || type === 'warning') ? type : 'info';
    var el = document.createElement('div');
    el.className = 'bsafe-toast bsafe-toast-' + type;
    el.setAttribute('role', 'alert');
    el.textContent = text;
    var tid = window.setTimeout(function(){ el.classList.add('bsafe-toast-out'); window.setTimeout(function(){ el.remove(); }, 300); }, TOAST_DURATION);
    el.addEventListener('click', function(){ window.clearTimeout(tid); el.classList.add('bsafe-toast-out'); window.setTimeout(function(){ el.remove(); }, 300); });
    container.appendChild(el);
  }
  window.bsafeToast = toast;
  window.setMsg = toast;
  window.clearMsg = function(){};
})();
</script>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
window.BSAFE_BASE_PATH = <?= json_encode($basePath) ?>;
(function(){
  var toggle=document.getElementById('nav-toggle');
  var nav=document.querySelector('.nav-bar');
  if(toggle&&nav){
    var backdrop=document.getElementById('nav-mobile-backdrop');
    var links=document.getElementById('nav-links');
    function closeMenu(){ nav.classList.remove('nav-open'); toggle.setAttribute('aria-expanded','false'); }
    toggle.addEventListener('click',function(){
      nav.classList.toggle('nav-open');
      toggle.setAttribute('aria-expanded',nav.classList.contains('nav-open'));
    });
    if(backdrop) backdrop.addEventListener('click',closeMenu);
    if(links) links.addEventListener('click',function(e){ if(e.target.closest('a')) closeMenu(); });
  }
})();
</script>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>window.BSAFE_ADMIN = <?= $showAdminNav ? 'true' : 'false' ?>;</script>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>window.BSAFE_DEVELOPER_DOCS = <?= $showAdminNav ? 'true' : 'false' ?>;</script>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var signIn = document.getElementById('nav-signin');
  var accountEl = document.getElementById('nav-account');
  var supportEl = document.getElementById('nav-support');
  var alertsEl = document.getElementById('nav-alerts');
  if (signIn) signIn.style.display = '';
  if (accountEl) accountEl.style.display = 'none';
  if (supportEl) supportEl.style.display = 'none';
  if (alertsEl) alertsEl.style.display = 'none';
  var alertsBadge = document.getElementById('nav-alerts-badge');
  function updateAlertsBadge(n) {
    if (!alertsBadge) return;
    if (n > 0) {
      alertsBadge.textContent = n > 99 ? '99+' : String(n);
      alertsBadge.classList.remove('hidden');
    } else {
      alertsBadge.classList.add('hidden');
    }
  }
  window.bsafeUpdateAlertsBadge = updateAlertsBadge;
  var adminEl = document.getElementById('nav-admin');
  var userEl = document.getElementById('nav-user-email');
  function setUserDisplay(email) {
    if (!userEl) return;
    if (email) {
      userEl.textContent = email;
      userEl.style.display = '';
    } else {
      userEl.textContent = '';
      userEl.style.display = 'none';
    }
  }
  if (adminEl || alertsEl || userEl) {
    if (adminEl) { adminEl.style.display = 'none'; adminEl.style.visibility = 'hidden'; adminEl.style.pointerEvents = 'none'; }
    fetch(base + '/api/account/me', { credentials: 'same-origin' })
      .then(function(r) {
        if (r.status === 401) return {};
        return r.json();
      })
      .then(function(d) {
        var loggedIn = d && d.email;
        if (loggedIn) {
          if (signIn) signIn.style.display = 'none';
          if (accountEl) accountEl.style.display = '';
          if (supportEl) supportEl.style.display = '';
          if (alertsEl) alertsEl.style.display = '';
        }
        if (d && d.unreadAlerts !== undefined) updateAlertsBadge(d.unreadAlerts || 0);
        if (d && d.email) setUserDisplay(d.email);
        if (d) { window.__bsafeTz = d.timezone || 'UTC'; window.__bsafeLocale = d.dateLocale || ''; }
        if (typeof document.dispatchEvent === 'function') {
          document.dispatchEvent(new CustomEvent('bsafe-profile-ready'));
        }
        var isAdmin = d && d.isAdmin === true;
        if (isAdmin && adminEl) {
          window.BSAFE_ADMIN = true;
          adminEl.href = '#';
          adminEl.style.display = '';
          adminEl.style.visibility = 'visible';
          adminEl.style.pointerEvents = 'auto';
          window.BSAFE_DEVELOPER_DOCS = true;
          document.dispatchEvent(new CustomEvent('bsafe-admin-ready'));
        }
        var logoutEl = document.getElementById('nav-logout');
        if (logoutEl) logoutEl.style.display = loggedIn ? '' : 'none';
      })
      .catch(function() { updateAlertsBadge(0); setUserDisplay(''); });
  } else if (alertsBadge) {
    updateAlertsBadge(0);
  }
  var logoutEl = document.getElementById('nav-logout');
  if (adminEl) {
    adminEl.addEventListener('click', function(e) {
      e.preventDefault();
      var csrfEl = document.querySelector('meta[name="csrf-token"]');
      var headers = {};
      if (csrfEl && csrfEl.content) headers['X-CSRF-Token'] = csrfEl.content;
      fetch(base + '/api/admin/launch', { method: 'POST', credentials: 'same-origin', headers: headers })
        .then(function(r) { return r.json().then(function(d) { return { r: r, d: d }; }); })
        .then(function(x) {
          if (x.r.ok && x.d && x.d.launchPath) {
            window.location.href = base + x.d.launchPath;
            return;
          }
          window.location.href = base + '/login?redirect=' + encodeURIComponent(base + '/account');
        })
        .catch(function() {
          window.location.href = base + '/login';
        });
    });
  }
  if (logoutEl) {
    logoutEl.addEventListener('click', function(e) {
      e.preventDefault();
      if (typeof logout === 'function') logout();
    });
  }
  var logo = document.getElementById('brand-logo');
  if (logo) logo.addEventListener('error', function() { logo.style.display = 'none'; });
})();
</script>
<main id="app-main" role="main">
<?php
$bh = $bodyHtml ?? '';
if ($bh !== '' && function_exists('bsafe_csp_nonce_attr')) {
  $n = bsafe_csp_nonce_attr();
  $bh = preg_replace('/<script(?![^>]*\bnonce=)(?=\s|>)/i', '<script' . $n, $bh);
  $bh = preg_replace('/<style(?![^>]*\bnonce=)(?=\s|>)/i', '<style' . $n, $bh);
}
echo $bh;
?>
</main>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
(function(){
  document.getElementById('app-main').classList.add('app-ready');
})();
</script>
<footer>
  <a href="<?= esc_attr($BRANDING['siteUrl']) ?>">BSAFE Software</a>
  &nbsp;&ndash;&nbsp;
  <a href="<?= $basePathSafe ?>/privacy">Privacy</a>
  &middot;
  <a href="<?= $basePathSafe ?>/terms">Terms</a>
  &nbsp;&ndash;&nbsp;
  &#169; <?= date('Y') ?> <?= esc_title($BRANDING['domain']) ?>. &nbsp;&ndash;&nbsp; All rights reserved.
  &nbsp;&ndash;&nbsp; <a href="<?= $basePathSafe ?>/refund-policy">Refund policy</a>
  &nbsp;&ndash;&nbsp; <a href="<?= $basePathSafe ?>/user-agreement">User agreement</a>
</footer>
<div id="cookie-notice" class="cookie-notice" role="status" aria-live="polite">
  <span>We use essential cookies only when you sign in. No tracking or advertising.</span>
  <button type="button" class="cookie-notice-ok" id="cookie-notice-ok" aria-label="Accept and dismiss">OK</button>
</div>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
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
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?> src="<?= $basePathSafe ?>/js/renderer.js"></script>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?> src="<?= $basePathSafe ?>/js/app.js"></script>
<?php
$sh = $scriptHtml ?? '';
if ($sh !== '' && function_exists('bsafe_csp_nonce_attr')) {
    $n = bsafe_csp_nonce_attr();
    $sh = preg_replace('/<script(?![^>]*\bnonce=)(?=\s|>)/i', '<script' . $n, $sh);
    $sh = preg_replace('/<style(?![^>]*\bnonce=)(?=\s|>)/i', '<style' . $n, $sh);
}
echo $sh;
?>
</body>
</html>
