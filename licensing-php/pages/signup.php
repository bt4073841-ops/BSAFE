<?php
/** Signup page. */
$base = $basePath ?? '';
$agreementVersion = 'UA-2026-02-19';
$afterSignupPath = $GLOBALS['signup_redirect_after'] ?? null;
$afterSignupPath = ($afterSignupPath !== null && $afterSignupPath !== '') ? $afterSignupPath : '/account';
$signupLoginHref = $base . '/login';
if ($afterSignupPath !== '/account') {
    $signupLoginHref .= '?redirect=' . rawurlencode(($base !== '' ? $base : '') . $afterSignupPath);
}
$afterSignupPathJson = json_encode($afterSignupPath, JSON_HEX_TAG | JSON_HEX_AMP | JSON_HEX_APOS | JSON_HEX_QUOT);
?>
<div class="wrap wrap-auth-narrow">
  <header class="portal-page-header">
  <h1>Create account</h1>
  <p class="subtitle">Sign up with your email address</p>
  </header>
  <div class="card" id="step1">
    <h3>Step 1: Your details</h3>
    <label for="email">Email</label>
    <input id="email" type="email" placeholder="you@example.com">
    <label for="fname">Full name</label>
    <input id="fname" placeholder="Optional">
    <label for="pw">Password</label>
    <div class="pw-wrap"><input id="pw" type="password" placeholder="Min 8 chars, upper, lower, digit" autocomplete="new-password" maxlength="256"></div>
    <p class="text-muted" style="font-size:.85rem;margin-top:.2rem">8+ chars, uppercase, lowercase, digit</p>
    <label class="agreement-label">
      <input id="agreementAccepted" type="checkbox">
      <span>I accept the <a href="<?= $base ?>/user-agreement" target="_blank" rel="noopener">User Agreement</a> (version <code id="agreementVersionLabel"><?= htmlspecialchars($agreementVersion) ?></code>).</span>
    </label>
    <button class="btn-green" id="signupRequestBtn">Send verification code</button>
  </div>
  <div class="card" id="step2" style="opacity:.5;pointer-events:none">
    <h3>Step 2: Verify email</h3>
    <label for="code">Enter the code sent to your email</label>
    <input id="code" placeholder="6-digit code">
    <button class="btn-green" id="signupVerifyBtn">Complete sign up</button>
  </div>
  <div id="msg" class="msg hidden"></div>
  <p class="mt-2 text-muted">Already have an account? <a href="<?= htmlspecialchars($signupLoginHref, ENT_QUOTES, 'UTF-8') ?>">Sign in</a></p>
</div>
<?php
$GLOBALS['signup_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var afterSignupPath = {$afterSignupPathJson};
  var currentAgreementVersion = '{$agreementVersion}';
  var signupTicket = '';
  function startSendCooldown(sec) {
    var btn = document.getElementById('signupRequestBtn');
    if (!btn) return;
    btn.disabled = true;
    var left = sec;
    function tick() {
      if (left <= 0) { btn.disabled = false; btn.textContent = 'Send verification code'; return; }
      btn.textContent = 'Resend in ' + left + 's';
      left--;
      setTimeout(tick, 1000);
    }
    tick();
  }
  async function requestCode(){
    window.clearMsg();
    var email = (document.getElementById('email').value || '').trim();
    if (!email) { window.setMsg('Enter your email.', 'error'); return; }
    if (email.indexOf('@') < 1 || email.indexOf('.') < 1) { window.setMsg('Enter a valid email address.', 'error'); return; }
    if (!document.getElementById('agreementAccepted').checked) {
      window.setMsg('You must accept the User Agreement to continue.', 'error');
      return;
    }
    var pw = document.getElementById('pw').value;
    var pwCheck = await window.bsafeValidatePassword(pw);
    if (!pwCheck.ok) {
      window.setMsg(pwCheck.error, 'error');
      return;
    }
    var btn = document.getElementById('signupRequestBtn');
    var msgEl = document.getElementById('msg');
    if (msgEl) { msgEl.className = 'msg msg-loading'; msgEl.innerHTML = '<span class="spinner" aria-hidden="true"></span> Attempting to send email...'; msgEl.classList.remove('hidden'); }
    if (btn) btn.disabled = true;
    var fname = document.getElementById('fname').value;
    try {
      var r = await window.api('/api/auth/signup/request-code', 'POST', {
        email: email,
        password: pw,
        fullName: fname,
        agreementAccepted: true,
        agreementVersion: currentAgreementVersion
      });
      if (r.signup_ticket) {
        signupTicket = r.signup_ticket;
        window.setMsg('Verification code sent. Check your email (or server log for testing).', 'info');
        var step2 = document.getElementById('step2');
        step2.style.opacity = '1';
        step2.style.pointerEvents = 'auto';
        document.getElementById('code').focus();
        startSendCooldown(60);
      } else {
        window.setMsg(r.error || 'Request failed.', 'error');
        if (r.httpStatus === 429) startSendCooldown(60);
        else if (btn) btn.disabled = false;
      }
    } catch(e) { window.setMsg('Connection error.', 'error'); if (btn) btn.disabled = false; }
  }
  async function verifyCode(){
    window.clearMsg();
    var code = document.getElementById('code').value;
    try {
      var r = await window.api('/api/auth/signup/verify-code', 'POST', { signupTicket: signupTicket, code: code });
      if (r.token || r.status === 'ok') {
        if (r.token) window.setToken(r.token);
        window.setMsg('Account created. Redirecting...', 'success');
        window.redirect(base + afterSignupPath);
      } else { window.setMsg(r.error || 'Verification failed.', 'error'); }
    } catch(e) { window.setMsg('Connection error.', 'error'); }
  }
  document.getElementById('signupRequestBtn').addEventListener('click', requestCode);
  document.getElementById('signupVerifyBtn').addEventListener('click', verifyCode);
})();
</script>
SCRIPT;
