<?php
/**
 * Shared layout for portal pages.
 * Admin tab: shown if the signed-in user has the admin role.
 * Expects: $pageTitle, $activeNav, $bodyHtml, $basePath, $extraHead = '', $scriptHtml = ''
 */
if (!isset($basePath)) $basePath = '';
$basePathSafe = htmlspecialchars($basePath, ENT_QUOTES, 'UTF-8');
$nav = $activeNav ?? '';
$portalAuth = $GLOBALS['bsafe_portal_auth'] ?? ['authenticated' => false, 'email' => '', 'isAdmin' => false];
$portalLoggedIn = !empty($portalAuth['authenticated']);
$portalEmail = (string) ($portalAuth['email'] ?? '');
$portalIsAdmin = !empty($portalAuth['isAdmin']);
$showAdminNav = $portalIsAdmin || !empty($_SESSION['bsafe_admin_ok']);
$bsafePhpRoot = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : dirname(__DIR__);
$bsafeStoreForLayout = $GLOBALS['bsafe_store'] ?? null;
if (is_object($bsafeStoreForLayout)) {
    require_once $bsafePhpRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'activity.php';
    if ($bsafeStoreForLayout instanceof LicensingStorageInterface) {
        activity_record_portal_page_view($bsafeStoreForLayout);
    }
}
$bsafeAssetVer = (string) (@filemtime($bsafePhpRoot . DIRECTORY_SEPARATOR . 'public' . DIRECTORY_SEPARATOR . 'css' . DIRECTORY_SEPARATOR . 'style.css') ?: time());
$siteRoot = rtrim((string) ($BRANDING['siteUrl'] ?? ''), '/');
$baseSuffix = $basePath !== '' ? $basePath : '';
$ogImageUrl = esc_attr($siteRoot . $baseSuffix . '/images/banner-main.png');
$layoutMetaDesc = $layoutMetaDescription ?? '';
$defaultPortalDesc = 'BSAFE backup and recovery for Windows: encrypted incremental backups, bare-metal restore, and licensing. Public store defaults to one-time per-seat pricing.';
$metaDescriptionFinal = $layoutMetaDesc !== '' ? $layoutMetaDesc : $defaultPortalDesc;
$ogTitleFinal = isset($layoutOgTitle) && $layoutOgTitle !== '' ? $layoutOgTitle : ($pageTitle ?? 'BSAFE');
$layoutCanon = isset($layoutCanonicalPath) ? (string) $layoutCanonicalPath : '';
$ogUrlFinal = $siteRoot . $baseSuffix . ($layoutCanon !== '' ? ($layoutCanon === '/' ? '/' : $layoutCanon) : '/');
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
  <meta name="description" content="<?= esc_attr($metaDescriptionFinal) ?>">
  <meta name="robots" content="<?= esc_attr($robotsMeta ?? 'index, follow') ?>">
  <meta name="theme-color" content="#0b0f19">
  <?php require_once __DIR__ . '/session_config.php'; require_once __DIR__ . '/csrf.php'; csrf_ensure_token(); ?><meta name="csrf-token" content="<?= htmlspecialchars(csrf_token()) ?>">
  <meta property="og:title" content="<?= esc_attr($ogTitleFinal) ?>">
  <meta property="og:description" content="<?= esc_attr($metaDescriptionFinal) ?>">
  <meta property="og:type" content="website">
  <meta property="og:url" content="<?= esc_attr($ogUrlFinal) ?>">
  <meta property="og:image" content="<?= $ogImageUrl ?>">
  <meta name="twitter:card" content="summary_large_image">
  <meta name="twitter:title" content="<?= esc_attr($ogTitleFinal) ?>">
  <meta name="twitter:description" content="<?= esc_attr($metaDescriptionFinal) ?>">
  <meta name="twitter:image" content="<?= $ogImageUrl ?>">
  <?php if ($layoutCanon !== '') { ?>
  <link rel="canonical" href="<?= esc_attr($ogUrlFinal) ?>">
  <?php } ?>
  <link rel="icon" type="image/png" sizes="32x32" href="<?= $basePathSafe ?>/images/favicon-32x32.png?v=<?= htmlspecialchars($bsafeAssetVer, ENT_QUOTES, 'UTF-8') ?>">
  <link rel="icon" type="image/png" sizes="16x16" href="<?= $basePathSafe ?>/images/favicon-16x16.png?v=<?= htmlspecialchars($bsafeAssetVer, ENT_QUOTES, 'UTF-8') ?>">
  <link rel="stylesheet" href="<?= $basePathSafe ?>/css/style.css?v=<?= htmlspecialchars($bsafeAssetVer, ENT_QUOTES, 'UTF-8') ?>">
  <?= $extraHead ?? '' ?>
</head>
<body class="bsafe-loading bsafe-nav-pending<?= ($nav === 'admin') ? ' bsafe-admin-page' : '' ?>">
<a class="skip-link" href="#app-main">Skip to main content</a>
<div id="bsafe-bg-layer" class="<?= ($nav === 'admin') ? 'bsafe-bg-admin' : '' ?>" aria-hidden="true"></div>
<div id="bsafe-renderer-overlay" class="<?= ($nav === 'admin') ? 'bsafe-overlay-admin' : '' ?>" role="status" aria-live="polite" aria-label="Loading">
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
    <a href="<?= $basePathSafe ?>/login" id="nav-signin"<?= $portalLoggedIn ? ' style="display:none"' : '' ?>>Sign in</a>
    <a href="<?= $basePathSafe ?>/support" id="nav-support"<?= $nav === 'support' ? ' class="nav-active"' : '' ?><?= $portalLoggedIn ? '' : ' style="display:none"' ?>>Support</a>
    <a href="<?= $basePathSafe ?>/account" id="nav-account"<?= $nav === 'account' ? ' class="nav-active"' : '' ?><?= $portalLoggedIn ? '' : ' style="display:none"' ?>>Account</a>
    <a href="#" id="nav-admin"<?= $nav === 'admin' ? ' class="nav-active"' : '' ?><?= $portalIsAdmin ? '' : ' style="display:none;min-width:4.2em;visibility:hidden;pointer-events:none"' ?>>Admin</a>
    <span id="nav-user-email" class="nav-user"<?= $portalLoggedIn && $portalEmail !== '' ? '' : ' style="display:none"' ?> aria-label="Signed in as"><?= $portalLoggedIn && $portalEmail !== '' ? htmlspecialchars($portalEmail, ENT_QUOTES, 'UTF-8') : '' ?></span>
    <a href="<?= $basePathSafe ?>/alerts" id="nav-alerts" title="Alerts" class="nav-alerts-link<?= $nav === 'alerts' ? ' nav-active' : '' ?>" style="position:relative;<?= $portalLoggedIn ? '' : 'display:none;' ?>"><svg class="nav-alerts-icon" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true"><path d="M18 8A6 6 0 0 0 6 8c0 7-3 9-3 9h18s-3-2-3-9"/><path d="M13.73 21a2 2 0 0 1-3.46 0"/></svg><span id="nav-alerts-badge" class="nav-alerts-badge hidden">0</span></a>
    <a href="#" id="nav-logout"<?= $portalLoggedIn ? '' : ' style="display:none"' ?>>Sign out</a>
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
</script>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>window.BSAFE_ADMIN = <?= ($portalIsAdmin || $showAdminNav) ? 'true' : 'false' ?>;</script>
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
      .catch(function() { updateAlertsBadge(0); setUserDisplay(''); })
      .finally(function() { document.body.classList.remove('bsafe-nav-pending'); });
  } else if (alertsBadge) {
    updateAlertsBadge(0);
    document.body.classList.remove('bsafe-nav-pending');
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
<main id="app-main" role="main" tabindex="-1">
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
  &nbsp;&ndash;&nbsp; <a href="<?= $basePathSafe ?>/legal/dpa">DPA</a>
  &middot;
  <a href="<?= $basePathSafe ?>/legal/sub-processors">Sub-processors</a>
  &middot;
  <a href="<?= $basePathSafe ?>/legal/security">Security</a>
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
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?> src="<?= $basePathSafe ?>/js/renderer.js?v=<?= htmlspecialchars($bsafeAssetVer, ENT_QUOTES, 'UTF-8') ?>"></script>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?> src="<?= $basePathSafe ?>/js/app.js?v=<?= htmlspecialchars($bsafeAssetVer, ENT_QUOTES, 'UTF-8') ?>"></script>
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
