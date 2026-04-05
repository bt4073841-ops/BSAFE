<?php
/** MFA verification page. */
$base = $basePath ?? '';
?>
<div class="wrap wrap-auth-narrow">
  <header class="portal-page-header">
  <h1>Verify your identity</h1>
  <p class="subtitle">Enter the code sent to your email</p>
  </header>
  <div class="card">
    <h3>Email verification code</h3>
    <p class="text-muted mb-1" style="font-size:.9rem">Enter the 6-digit code we sent to your email. If you did not receive it, check spam or sign in again to request a new code.</p>
    <label for="mfaCode">6-digit code</label>
    <input id="mfaCode" maxlength="6" autofocus>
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
  var ticket = new URLSearchParams(location.search).get('ticket') || (typeof localStorage !== 'undefined' ? localStorage.getItem('bsafe_mfa_ticket') : '') || '';
  var codeEl = document.getElementById('mfaCode');
  var btn = document.getElementById('mfaVerifyBtn');
  var redirectTo = (function(){
    var p = new URLSearchParams(location.search);
    var r = p.get('redirect');
    if (!r) try { r = localStorage.getItem('bsafe_login_redirect'); } catch(e){}
    if (!r || r.indexOf('//') >= 0 || r.indexOf(':') >= 0) return base + '/account';
    if (r.charAt(0) !== '/') r = '/' + r;
    return (base && r.indexOf(base) === 0) ? r : ((base || '') + r);
  })();
  function appRelativeRedirect(full) {
    if (!full) return '/account';
    return (base && full.indexOf(base) === 0) ? (full.slice(base.length) || '/') : full;
  }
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
      var payload = { mfaTicket: ticket, code: (codeEl && codeEl.value) || '', redirect: appRelativeRedirect(redirectTo) };
      var r = await window.api('/api/auth/mfa/verify', 'POST', payload);
      if (r.token || r.status === 'ok') {
        if (r.token) { window.setToken(r.token); if (typeof window.updateNavAuth === 'function') window.updateNavAuth(); }
        hideSpinner();
        var finalUrl = (r.allowed_redirect ? (base || '') + r.allowed_redirect : null) || redirectTo;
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
