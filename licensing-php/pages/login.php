<?php
/** Login page. Supports JS login and server-side form fallback. */
$base = $basePath ?? '';
$oauthGoogleHref = isset($oauthGoogleHref) && is_string($oauthGoogleHref) ? $oauthGoogleHref : '';
$oauthMicrosoftHref = isset($oauthMicrosoftHref) && is_string($oauthMicrosoftHref) ? $oauthMicrosoftHref : '';
$oauthFacebookHref = isset($oauthFacebookHref) && is_string($oauthFacebookHref) ? $oauthFacebookHref : '';
$oauthErrorMessage = '';
if (isset($_GET['oauth_error']) && is_string($_GET['oauth_error']) && trim($_GET['oauth_error']) !== '') {
    $oauthErrorMessage = substr(strip_tags(trim($_GET['oauth_error'])), 0, 220);
} elseif (session_status() === PHP_SESSION_ACTIVE && !empty($_SESSION['oauth_error_message'])) {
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
$sessionExpiredReason = isset($_GET['reason']) && (string) $_GET['reason'] === 'session_expired';
?>
<div class="wrap wrap-auth-narrow">
  <header class="portal-page-header">
  <h1>Sign in</h1>
  <p class="subtitle">Access your BSAFE account</p>
  </header>
  <div class="card" id="login-card">
    <?php if ($initialLoginMessage !== ''): ?>
    <div id="login-top-banner" class="msg msg-<?= htmlspecialchars($initialLoginMessageType, ENT_QUOTES, 'UTF-8') ?>" role="alert" style="margin-bottom:1rem"><?= htmlspecialchars($initialLoginMessage, ENT_QUOTES, 'UTF-8') ?></div>
    <?php endif; ?>
    <?php
    $hasOAuth = ($oauthGoogleHref !== '' || $oauthMicrosoftHref !== '' || $oauthFacebookHref !== '');
    $revealEmailPanel = !$hasOAuth
        || $initialLoginMessage !== ''
        || $oauthErrorMessage !== ''
        || $prefillEmail !== ''
        || $sessionExpiredReason;
    ?>
    <?php if ($hasOAuth): ?>
    <div class="login-oauth-stack" role="group" aria-label="Sign in with a provider">
      <?php if ($oauthGoogleHref !== ''): ?>
      <a class="btn-oauth btn-oauth-google" href="<?= htmlspecialchars($oauthGoogleHref, ENT_QUOTES, 'UTF-8') ?>">
        <svg class="btn-oauth-icon" viewBox="0 0 24 24" width="20" height="20" aria-hidden="true"><path fill="#4285F4" d="M22.56 12.25c0-.78-.07-1.53-.2-2.25H12v4.26h5.92c-.26 1.37-1.04 2.53-2.21 3.31v2.77h3.57c2.08-1.92 3.28-4.74 3.28-8.09z"/><path fill="#34A853" d="M12 23c2.97 0 5.46-.98 7.28-2.66l-3.57-2.77c-.98.66-2.23 1.06-3.71 1.06-2.86 0-5.29-1.93-6.16-4.53H2.18v2.84C3.99 20.53 7.7 23 12 23z"/><path fill="#FBBC05" d="M5.84 14.09c-.22-.66-.35-1.36-.35-2.09s.13-1.43.35-2.09V7.07H2.18C1.43 8.55 1 10.22 1 12s.43 3.45 1.18 4.93l2.85-2.22.81-.62z"/><path fill="#EA4335" d="M12 5.38c1.62 0 3.06.56 4.21 1.64l3.15-3.15C17.45 2.09 14.97 1 12 1 7.7 1 3.99 3.47 2.18 7.07l3.66 2.84c.87-2.6 3.3-4.53 6.16-4.53z"/></svg>
        <span>Sign in with Google</span>
      </a>
      <?php endif; ?>
      <?php if ($oauthMicrosoftHref !== ''): ?>
      <a class="btn-oauth btn-oauth-microsoft" href="<?= htmlspecialchars($oauthMicrosoftHref, ENT_QUOTES, 'UTF-8') ?>">
        <svg class="btn-oauth-icon" viewBox="0 0 21 21" width="20" height="20" aria-hidden="true"><path fill="#f25022" d="M1 1h9v9H1z"/><path fill="#7fba00" d="M11 1h9v9h-9z"/><path fill="#00a4ef" d="M1 11h9v9H1z"/><path fill="#ffb900" d="M11 11h9v9h-9z"/></svg>
        <span>Sign in with Microsoft</span>
      </a>
      <?php endif; ?>
      <?php if ($oauthFacebookHref !== ''): ?>
      <a class="btn-oauth btn-oauth-facebook" href="<?= htmlspecialchars($oauthFacebookHref, ENT_QUOTES, 'UTF-8') ?>">
        <svg class="btn-oauth-icon" viewBox="0 0 24 24" width="20" height="20" aria-hidden="true"><path fill="#1877F2" d="M24 12.073C24 5.405 18.627 0 12 0S0 5.405 0 12.073C0 18.1 4.388 23.094 10.125 24v-8.437H7.078v-3.49h3.047v-2.66c0-3.025 1.792-4.697 4.533-4.697 1.313 0 2.686.236 2.686.236v2.971h-1.513c-1.491 0-1.956.93-1.956 1.886v2.264h3.328l-.532 3.49h-2.796V24C19.612 23.094 24 18.1 24 12.073z"/></svg>
        <span>Sign in with Facebook</span>
      </a>
      <?php endif; ?>
      <button type="button" class="btn-oauth btn-oauth-bsafe" id="btnSigninBsafe" aria-controls="loginEmailReveal" aria-expanded="<?= $revealEmailPanel ? 'true' : 'false' ?>">
        <img class="btn-oauth-icon btn-oauth-icon-img" src="<?= htmlspecialchars($base, ENT_QUOTES, 'UTF-8') ?>/images/favicon-32x32.png" width="20" height="20" alt="" decoding="async">
        <span>Sign in with BSAFE</span>
      </button>
    </div>
    <div id="loginEmailReveal" class="login-email-reveal<?= $revealEmailPanel ? '' : ' login-email-reveal-collapsed' ?>">
    <p class="login-oauth-divider"><span>or with email</span></p>
    <?php else: ?>
    <div class="login-bsafe-only-header">
      <img src="<?= htmlspecialchars($base, ENT_QUOTES, 'UTF-8') ?>/images/favicon-32x32.png" width="28" height="28" alt="" class="login-bsafe-mark" decoding="async">
      <div class="login-bsafe-only-text">
        <span class="login-bsafe-brand">BSAFE</span>
        <span class="login-bsafe-sub">Sign in with your bsafesoft.com account</span>
      </div>
    </div>
    <h3>Email &amp; password</h3>
    <?php endif; ?>
    <form id="loginForm" method="post" action="<?= htmlspecialchars($base . '/login', ENT_QUOTES, 'UTF-8') ?>">
      <?= csrf_field() ?>
      <input type="hidden" id="redirectField" name="redirect" value="<?= htmlspecialchars($serverRedirect, ENT_QUOTES, 'UTF-8') ?>">
    <?php if ($hasOAuth): ?>
    <h3>Email &amp; password</h3>
    <?php endif; ?>
    <label for="email">Email</label>
    <input id="email" name="email" type="email" placeholder="you@example.com" value="<?= htmlspecialchars($prefillEmail, ENT_QUOTES, 'UTF-8') ?>" autocomplete="username">
    <label for="pw">Password</label>
    <div class="pw-wrap"><input id="pw" name="password" type="password" placeholder="Password" autocomplete="current-password"></div>
    <button type="submit" id="loginBtn">Sign in</button>
    <div id="msg-slot"></div>
    </form>
    <?php if ($hasOAuth): ?>
    </div>
    <?php endif; ?>
  </div>
  <?php if ($hasOAuth): ?>
  <div id="loginAuthFooterWrap" class="login-auth-footer-wrap<?= $revealEmailPanel ? '' : ' login-auth-footer-collapsed' ?>">
  <?php endif; ?>
  <p class="mt-2 text-muted">Don't have an account? <a href="<?= htmlspecialchars($base, ENT_QUOTES, 'UTF-8') ?>/signup">Sign up</a> | <a href="<?= htmlspecialchars($base, ENT_QUOTES, 'UTF-8') ?>/reset-password">Forgot password?</a></p>
  <?php if ($hasOAuth): ?>
  </div>
  <?php endif; ?>
  <?php if ($hasOAuth): ?>
  <noscript>
  <style>
  .login-email-reveal-collapsed,
  .login-auth-footer-collapsed { display: block !important; }
  </style>
  </noscript>
  <?php endif; ?>
</div>
<?php
$GLOBALS['login_script'] = <<<SCRIPT
<script>
(function(){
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
  if (oauthErrorMessage) {
    if (window.setMsg) window.setMsg(oauthErrorMessage, 'error');
    if (msgEl) {
      msgEl.className = 'msg msg-error';
      msgEl.textContent = oauthErrorMessage;
      msgEl.classList.remove('hidden');
    }
  }
})();
</script>
SCRIPT;
