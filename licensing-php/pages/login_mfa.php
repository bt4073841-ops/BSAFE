<?php
/** MFA verification page. Adapts to the session-bound method (authenticator app or email code). */
$base = $basePath ?? '';
require_once __DIR__ . '/../includes/mfa_pending.php';
$pendingMfa = bsafe_mfa_pending_get();
$mfaMethod = ($pendingMfa['method'] ?? 'email') === 'totp' ? 'totp' : 'email';
$isTotp = ($mfaMethod === 'totp');
?>
<div class="wrap wrap-auth-narrow">
  <header class="portal-page-header">
  <h1>Verify your identity</h1>
  <p class="subtitle"><?= $isTotp ? 'Enter the code from your authenticator app' : 'Enter the code sent to your email' ?></p>
  </header>
  <div class="card">
    <?php if ($isTotp): ?>
    <h3>Authenticator code</h3>
    <p class="text-muted mb-1" style="font-size:.9rem">Open your authenticator app (Google Authenticator, 1Password, Authy, etc.) and enter the current 6-digit code. Lost your device? Enter one of your one-time backup codes instead.</p>
    <label for="mfaCode">6-digit code or backup code</label>
    <input id="mfaCode" maxlength="20" autocomplete="one-time-code" inputmode="text" autofocus>
    <?php else: ?>
    <h3>Email verification code</h3>
    <p class="text-muted mb-1" style="font-size:.9rem">Enter the 6-digit code we sent to your email. If you did not receive it, check spam or sign in again to request a new code.</p>
    <label for="mfaCode">6-digit code</label>
    <input id="mfaCode" maxlength="6" autocomplete="one-time-code" inputmode="numeric" autofocus>
    <?php endif; ?>
    <button id="mfaVerifyBtn">Verify</button>
    <div id="msg-slot"></div>
  </div>
</div>
<?php
$GLOBALS['login_mfa_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var msgSlot = document.getElementById('msg-slot');
  var msgEl = null;
  if (msgSlot) {
    msgEl = document.createElement('div');
    msgEl.id = 'msg';
    msgEl.className = 'msg hidden';
    msgSlot.appendChild(msgEl);
  }
  // The MFA ticket is bound to the server session (never in the URL). The
  // verify endpoint reads it from the session, so the page does not handle it.
  var codeEl = document.getElementById('mfaCode');
  var btn = document.getElementById('mfaVerifyBtn');
  function showSpinner(){
    if (!msgEl) return;
    msgEl.className = 'msg msg-loading';
    msgEl.innerHTML = '<span class="spinner" aria-hidden="true"></span> Verifying...';
    msgEl.classList.remove('hidden');
  }
  function hideSpinner(){
    if (msgEl) { msgEl.classList.add('hidden'); msgEl.innerHTML = ''; }
  }
  async function doVerify(){
    if (!msgEl) return;
    msgEl.classList.add('hidden');
    msgEl.innerHTML = '';
    msgEl.className = 'msg hidden';
    showSpinner();
    if (btn) btn.disabled = true;
    try {
      var payload = { code: (codeEl && codeEl.value || '').trim() };
      var r = await window.api('/api/auth/mfa/verify', 'POST', payload);
      if (r.token || r.status === 'ok') {
        if (r.token) { window.setToken(r.token); if (typeof window.updateNavAuth === 'function') window.updateNavAuth(); }
        hideSpinner();
        var finalUrl = (r.allowed_redirect ? (base || '') + r.allowed_redirect : (base + '/account'));
        try { localStorage.removeItem('bsafe_login_redirect'); } catch(e){}
        window.redirect(finalUrl, 0);
        return;
      }
      hideSpinner();
      if (btn) btn.disabled = false;
      window.setMsg(r.error || 'Verification failed.', 'error');
    } catch (e) {
      hideSpinner();
      if (btn) btn.disabled = false;
      window.setMsg('Connection error.', 'error');
    }
  }
  if (codeEl) codeEl.addEventListener('keydown', function(e){ if (e.key === 'Enter') doVerify(); });
  if (btn) btn.addEventListener('click', doVerify);
})();
</script>
SCRIPT;
