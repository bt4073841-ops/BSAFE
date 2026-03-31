<?php
/** Login page. Supports JS login and server-side form fallback. */
$base = $basePath ?? '';
$oauthGoogleHref = isset($oauthGoogleHref) && is_string($oauthGoogleHref) ? $oauthGoogleHref : '';
$oauthMicrosoftHref = isset($oauthMicrosoftHref) && is_string($oauthMicrosoftHref) ? $oauthMicrosoftHref : '';
$oauthErrorMessage = '';
if (session_status() === PHP_SESSION_ACTIVE && !empty($_SESSION['oauth_error_message'])) {
    $oauthErrorMessage = substr(trim((string) $_SESSION['oauth_error_message']), 0, 220);
    unset($_SESSION['oauth_error_message']);
}
$initialLoginMessage = isset($GLOBALS['login_form_message']) ? substr(trim((string) $GLOBALS['login_form_message']), 0, 300) : '';
$initialLoginMessageType = isset($GLOBALS['login_form_message_type']) ? (string) $GLOBALS['login_form_message_type'] : 'error';
if (!in_array($initialLoginMessageType, ['error', 'success', 'info', 'warning'], true)) {
    $initialLoginMessageType = 'error';
}
$prefillEmail = isset($GLOBALS['login_prefill_email']) ? substr(trim((string) $GLOBALS['login_prefill_email']), 0, 254) : '';
$redirectRaw = isset($_GET['redirect']) ? trim((string) $_GET['redirect']) : '';
if ($redirectRaw !== '' && $base !== '' && strpos($redirectRaw, $base) === 0) {
    $redirectRaw = substr($redirectRaw, strlen($base));
    if ($redirectRaw === '') $redirectRaw = '/';
}
$serverRedirect = function_exists('validation_redirect_path') ? (validation_redirect_path($redirectRaw !== '' ? $redirectRaw : null) ?? '/account') : '/account';
?>
<div class="wrap wrap-auth-narrow">
  <h1>Sign in</h1>
  <p class="subtitle">Access your BSAFE account</p>
  <div class="card" id="login-card">
    <form id="loginForm" method="post" action="<?= htmlspecialchars($base . '/login', ENT_QUOTES, 'UTF-8') ?>">
      <?= csrf_field() ?>
      <input type="hidden" id="redirectField" name="redirect" value="<?= htmlspecialchars($serverRedirect, ENT_QUOTES, 'UTF-8') ?>">
    <h3>Email &amp; password</h3>
    <label for="email">Email</label>
    <input id="email" name="email" type="email" placeholder="you@example.com" value="<?= htmlspecialchars($prefillEmail, ENT_QUOTES, 'UTF-8') ?>" autocomplete="username">
    <label for="pw">Password</label>
    <div class="pw-wrap"><input id="pw" name="password" type="password" placeholder="Password" autocomplete="current-password"></div>
    <button type="submit" id="loginBtn">Sign in</button>
    <div id="msg-slot"></div>
    </form>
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
  </div>
  <p class="mt-2 text-muted">Don't have an account? <a href="<?= $base ?>/signup">Sign up</a> | <a href="<?= $base ?>/reset-password">Forgot password?</a></p>
</div>
<?php
$GLOBALS['login_script'] = <<<SCRIPT
<script>
(function(){
  var card = document.getElementById('login-card');
  var msgSlot = document.getElementById('msg-slot');
  var oauthErrorMessage = <?= json_encode($oauthErrorMessage) ?>;
  var initialLoginMessage = <?= json_encode($initialLoginMessage) ?>;
  var initialLoginMessageType = <?= json_encode($initialLoginMessageType) ?>;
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
  var loginForm = document.getElementById('loginForm');
  function showSpinner(text){
    if (!msgEl) return;
    msgEl.className = 'msg msg-loading';
    msgEl.innerHTML = '<span class="spinner" aria-hidden="true"></span> ' + (text || 'Signing in...');
    msgEl.classList.remove('hidden');
  }
  if (emailEl) emailEl.addEventListener('keydown', function(e){ if (e.key === 'Enter' && pwEl) pwEl.focus(); });
  if (loginForm) loginForm.addEventListener('submit', function(){
    if (msgEl) {
      msgEl.className = 'msg hidden';
      msgEl.textContent = '';
    }
    showSpinner('Signing in...');
    // Do not disable the submit button: some browsers cancel the POST if the active submitter is disabled during submit.
  });
  if (initialLoginMessage) {
    if (window.setMsg) window.setMsg(initialLoginMessage, initialLoginMessageType);
    if (msgEl) {
      msgEl.className = 'msg msg-' + initialLoginMessageType;
      msgEl.textContent = initialLoginMessage;
      msgEl.classList.remove('hidden');
    }
  }
  if (oauthErrorMessage && window.setMsg) window.setMsg(oauthErrorMessage, 'error');
})();
</script>
SCRIPT;
