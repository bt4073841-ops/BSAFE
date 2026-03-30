<?php
/** Login page. Message area is created by JS so no pre-rendered error can flash. */
$base = $basePath ?? '';
$oauthGoogleHref = isset($oauthGoogleHref) && is_string($oauthGoogleHref) ? $oauthGoogleHref : '';
$oauthMicrosoftHref = isset($oauthMicrosoftHref) && is_string($oauthMicrosoftHref) ? $oauthMicrosoftHref : '';
$oauthErrorMessage = '';
if (session_status() === PHP_SESSION_ACTIVE && !empty($_SESSION['oauth_error_message'])) {
    $oauthErrorMessage = substr(trim((string) $_SESSION['oauth_error_message']), 0, 220);
    unset($_SESSION['oauth_error_message']);
}
?>
<div class="wrap wrap-auth-narrow">
  <h1>Sign in</h1>
  <p class="subtitle">Access your BSAFE account</p>
  <div class="card" id="login-card">
    <h3>Email &amp; password</h3>
    <label for="email">Email</label>
    <input id="email" type="email" placeholder="you@example.com">
    <label for="pw">Password</label>
    <div class="pw-wrap"><input id="pw" type="password" placeholder="Password"></div>
    <button id="loginBtn">Sign in</button>
    <?php if ($oauthGoogleHref !== '' || $oauthMicrosoftHref !== ''): ?>
    <div class="text-muted" style="margin:.8rem 0 .55rem;text-align:center;font-size:.82rem">or continue with</div>
    <div class="row" style="gap:.5rem">
      <?php if ($oauthGoogleHref !== ''): ?>
      <div style="min-width:0"><a class="btn btn-outline" style="display:block;text-align:center" href="<?= htmlspecialchars($oauthGoogleHref, ENT_QUOTES, 'UTF-8') ?>">Google</a></div>
      <?php endif; ?>
      <?php if ($oauthMicrosoftHref !== ''): ?>
      <div style="min-width:0"><a class="btn btn-outline" style="display:block;text-align:center" href="<?= htmlspecialchars($oauthMicrosoftHref, ENT_QUOTES, 'UTF-8') ?>">Microsoft</a></div>
      <?php endif; ?>
    </div>
    <?php endif; ?>
    <div id="msg-slot"></div>
  </div>
  <p class="mt-2 text-muted">Don't have an account? <a href="<?= $base ?>/signup">Sign up</a> | <a href="<?= $base ?>/reset-password">Forgot password?</a></p>
</div>
<?php
$GLOBALS['login_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var card = document.getElementById('login-card');
  var msgSlot = document.getElementById('msg-slot');
  var oauthErrorMessage = <?= json_encode($oauthErrorMessage) ?>;
  var msgEl = null;
  if (msgSlot) {
    msgEl = document.createElement('div');
    msgEl.id = 'msg';
    msgEl.className = 'msg hidden';
    msgEl.setAttribute('aria-live', 'polite');
    msgSlot.appendChild(msgEl);
  }
  var emailEl = document.getElementById('email');
  var pwEl = document.getElementById('pw');
  var loginBtn = document.getElementById('loginBtn');
  function showSpinner(){
    if (!msgEl) return;
    msgEl.className = 'msg msg-loading';
    msgEl.innerHTML = '<span class="spinner" aria-hidden="true"></span> Signing in...';
    msgEl.classList.remove('hidden');
  }
  function hideSpinner(){
    if (msgEl) { msgEl.classList.add('hidden'); msgEl.innerHTML = ''; }
  }
  var redirectTo = (function(){
    var p = new URLSearchParams(location.search);
    var r = p.get('redirect') || '';
    if (!r || r.indexOf('//') >= 0 || r.indexOf(':') >= 0) return base + '/account';
    if (r.charAt(0) !== '/') r = '/' + r;
    return (base && r.indexOf(base) === 0) ? r : ((base || '') + r);
  })();
  function appRelativeRedirect(full) {
    if (!full) return '/account';
    return (base && full.indexOf(base) === 0) ? (full.slice(base.length) || '/') : full;
  }
  async function doLogin(){
    if (!msgEl) return;
    msgEl.classList.add('hidden');
    msgEl.innerHTML = '';
    msgEl.className = 'msg hidden';
    showSpinner();
    if (loginBtn) { loginBtn.disabled = true; }
    try {
      var payload = { email: (emailEl && emailEl.value) || '', password: (pwEl && pwEl.value) || '', redirect: appRelativeRedirect(redirectTo) };
      var r = await window.api('/api/auth/login', 'POST', payload);
      if (r.token || r.status === 'ok') {
        hideSpinner();
        var finalUrl = (r.allowed_redirect ? (base || '') + r.allowed_redirect : null) || redirectTo;
        window.redirect(finalUrl, 0);
        return;
      }
      if (r.mfa_required) {
        try { localStorage.setItem('bsafe_mfa_ticket', r.mfa_ticket || ''); localStorage.setItem('bsafe_login_redirect', redirectTo); } catch(e){}
        hideSpinner();
        if (window.setMsg) window.setMsg('Check your email for the verification code.', 'success');
        setTimeout(function(){
          window.redirect(base + '/login/mfa?ticket=' + (r.mfa_ticket || '') + '&redirect=' + encodeURIComponent(redirectTo), 0);
        }, 1500);
        return;
      }
      if (r.must_change_password) {
        hideSpinner();
        if (loginBtn) loginBtn.disabled = false;
        window.setMsg(r.message || 'You must set your password before signing in. Use the link from your welcome email or go to Forgot password?', 'error');
        return;
      }
      hideSpinner();
      if (loginBtn) loginBtn.disabled = false;
      var errMsg = r.error || 'Login failed.';
      if (r.detail && r.httpStatus >= 500) errMsg += ' (' + (r.detail || '').substring(0, 80) + ')';
      window.setMsg(errMsg, 'error');
    } catch(e) {
      hideSpinner();
      if (loginBtn) loginBtn.disabled = false;
      window.setMsg('Connection error.', 'error');
    }
  }
  if (emailEl) emailEl.addEventListener('keydown', function(e){ if (e.key === 'Enter' && pwEl) pwEl.focus(); });
  if (pwEl) pwEl.addEventListener('keydown', function(e){ if (e.key === 'Enter') doLogin(); });
  if (loginBtn) loginBtn.addEventListener('click', doLogin);
  if (oauthErrorMessage && window.setMsg) window.setMsg(oauthErrorMessage, 'error');
})();
</script>
SCRIPT;
