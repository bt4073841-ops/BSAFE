<?php
/** Reset password: request code or verify code + set new password. */
$base = $basePath ?? '';
$segments = $GLOBALS['path'] ?? '/';
$segments = array_values(array_filter(explode('/', trim($segments, '/')), function ($s) { return $s !== ''; }));
$sub = $segments[1] ?? '';
$isVerify = ($sub === 'verify');
?>
<?php if (!$isVerify): ?>
<div class="wrap wrap-auth-narrow">
  <header class="portal-page-header">
  <h1>Reset password</h1>
  <p class="subtitle">We'll send a verification code to your email</p>
  </header>
  <div class="card">
    <label for="email">Email</label>
    <input id="email" type="email" placeholder="you@example.com">
    <button type="button" id="resetReqBtn">Send reset code</button>
    <div id="reset-msg-slot"></div>
  </div>
  <p class="mt-2 text-muted"><a href="<?= $base ?>/login">Back to sign in</a></p>
</div>
<?php
$GLOBALS['reset_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var msgSlot = document.getElementById('reset-msg-slot');
  var msgEl = null;
  if (msgSlot) {
    msgEl = document.createElement('div');
    msgEl.className = 'msg hidden';
    msgEl.setAttribute('aria-live', 'polite');
    msgSlot.appendChild(msgEl);
  }
  function setInlineMsg(text, type) {
    if (!msgEl) return;
    msgEl.className = 'msg msg-' + (type || 'info');
    msgEl.textContent = text || '';
    msgEl.classList.remove('hidden');
  }
  async function doRequest(){
    if (window.clearMsg) window.clearMsg();
    var emailEl = document.getElementById('email');
    var email = (emailEl && emailEl.value || '').trim();
    if (msgEl) { msgEl.className = 'msg hidden'; msgEl.textContent = ''; }
    if (!email) { window.setMsg('Enter your email.', 'error'); setInlineMsg('Enter your email.', 'error'); return; }
    if (email.indexOf('@') < 1 || email.indexOf('.') < 1) { window.setMsg('Enter a valid email address.', 'error'); setInlineMsg('Enter a valid email address.', 'error'); return; }
    try {
      var r = await window.api('/api/auth/reset-password/request', 'POST', { email: email });
      if (r.reset_ticket) {
        try { localStorage.setItem('bsafe_reset_ticket', r.reset_ticket); } catch(e){}
        window.setMsg('Code sent! Redirecting...', 'success');
        setInlineMsg('Code sent. Redirecting to verification...', 'success');
        window.redirect(base + '/reset-password/verify');
      } else if (r.status === 'ok') {
        window.setMsg('If that email exists, a code has been sent. Check your inbox.', 'info');
        setInlineMsg('If that email exists, a code has been sent. Check your inbox.', 'info');
      } else {
        var reqErr = r.error || 'Request failed.';
        window.setMsg(reqErr, 'error');
        setInlineMsg(reqErr, 'error');
      }
    } catch(ex) {
      window.setMsg('Connection error.', 'error');
      setInlineMsg('Connection error.', 'error');
    }
  }
  var emailInput = document.getElementById('email');
  if (emailInput) emailInput.addEventListener('keydown', function(e){ if (e.key === 'Enter') doRequest(); });
  var reqBtn = document.getElementById('resetReqBtn');
  if (reqBtn) reqBtn.addEventListener('click', doRequest);
})();
</script>
SCRIPT;
?>
<?php else: ?>
<div class="wrap wrap-auth-narrow">
  <header class="portal-page-header">
  <h1>Set new password</h1>
  <p class="subtitle">Enter the code from your email and your new password</p>
  </header>
  <div class="card">
    <label for="code">6-digit code</label>
    <input id="code" maxlength="6" inputmode="numeric" autofocus>
    <label for="npw">New password</label>
    <div class="pw-wrap"><input id="npw" type="password" placeholder="Min 8 chars, upper, lower, digit" autocomplete="new-password" maxlength="256"></div>
    <label for="npw2">Confirm password</label>
    <div class="pw-wrap"><input id="npw2" type="password" placeholder="Repeat new password"></div>
    <button type="button" id="resetBtn">Reset password</button>
    <div id="reset-verify-msg-slot"></div>
  </div>
  <p class="mt-2 text-muted"><a href="<?= $base ?>/login">Back to sign in</a></p>
</div>
<?php
$GLOBALS['reset_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var ticket = (typeof localStorage !== 'undefined' ? localStorage.getItem('bsafe_reset_ticket') : '') || new URLSearchParams(location.search).get('ticket') || '';
  var msgSlot = document.getElementById('reset-verify-msg-slot');
  var msgEl = null;
  if (msgSlot) {
    msgEl = document.createElement('div');
    msgEl.className = 'msg hidden';
    msgEl.setAttribute('aria-live', 'polite');
    msgSlot.appendChild(msgEl);
  }
  function setInlineMsg(text, type) {
    if (!msgEl) return;
    msgEl.className = 'msg msg-' + (type || 'info');
    msgEl.textContent = text || '';
    msgEl.classList.remove('hidden');
  }
  async function doReset(){
    if (window.clearMsg) window.clearMsg();
    if (msgEl) { msgEl.className = 'msg hidden'; msgEl.textContent = ''; }
    if (!ticket) { window.setMsg('No reset ticket found. Start over from the reset page or use the link from your email.', 'error'); setInlineMsg('No reset ticket found. Start over from the reset page or use the link from your email.', 'error'); return; }
    var npw = document.getElementById('npw');
    var npw2 = document.getElementById('npw2');
    if (!npw) { window.setMsg('Form unavailable. Refresh the page.', 'error'); setInlineMsg('Form unavailable. Refresh the page.', 'error'); return; }
    if (npw2 && npw.value !== npw2.value) { window.setMsg('Passwords do not match.', 'error'); setInlineMsg('Passwords do not match.', 'error'); return; }
    var pwCheck = await window.bsafeValidatePassword(npw.value || '');
    if (!pwCheck.ok) { window.setMsg(pwCheck.error, 'error'); setInlineMsg(pwCheck.error, 'error'); return; }
    var codeEl = document.getElementById('code');
    try {
      var r = await window.api('/api/auth/reset-password/verify', 'POST', { resetTicket: ticket, code: (codeEl && codeEl.value) || '', newPassword: npw.value || '' });
      if (r.status === 'ok') {
        try { localStorage.removeItem('bsafe_reset_ticket'); } catch(e){}
        window.setMsg('Password reset. Redirecting...', 'success');
        setInlineMsg('Password reset. Redirecting to sign in...', 'success');
        window.redirect(base + '/login');
      } else {
        var resetErr = r.error || 'Reset failed.';
        window.setMsg(resetErr, 'error');
        setInlineMsg(resetErr, 'error');
      }
    } catch(ex) {
      window.setMsg('Connection error.', 'error');
      setInlineMsg('Connection error.', 'error');
    }
  }
  var npw2El = document.getElementById('npw2');
  if (npw2El) npw2El.addEventListener('keydown', function(e){ if (e.key === 'Enter') doReset(); });
  var resetBtn = document.getElementById('resetBtn');
  if (resetBtn) resetBtn.addEventListener('click', doReset);
})();
</script>
SCRIPT;
?>
<?php endif; ?>
