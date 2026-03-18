<?php
/**
 * BSAFE Oops - custom error page shown when something goes wrong.
 * Logs out admin and portal sessions, clears auth tokens.
 */
$base = $basePath ?? '';
$homeUrl = $base ? $base . '/' : '/';
$loginUrl = $base ? $base . '/login' : '/login';
$adminUrl = $base ? $base . '/badmin' : '/badmin';
?>
<div class="wrap oops-wrap">
  <div class="card oops-card">
    <h1 class="oops-title">BSAFE Oops</h1>
    <p class="oops-lead">Something went wrong. We have logged you out for security.</p>
    <p class="oops-detail"><?= isset($oopsMessage) ? htmlspecialchars($oopsMessage) : 'Please try again or contact support if the problem persists.' ?></p>
    <div class="oops-actions">
      <a href="<?= htmlspecialchars($homeUrl) ?>" class="btn">Go home</a>
      <a href="<?= htmlspecialchars($loginUrl) ?>" class="btn btn-outline">Sign in again</a>
      <a href="<?= htmlspecialchars($adminUrl) ?>" class="btn btn-outline">Admin</a>
    </div>
  </div>
</div>
<script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
(function(){
  document.cookie = 'bsafe_auth=; path=/; expires=Thu, 01 Jan 1970 00:00:00 GMT; SameSite=Lax';
})();
</script>
