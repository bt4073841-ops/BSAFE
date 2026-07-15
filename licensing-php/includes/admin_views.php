<?php
/**
 * Admin panel view partials. Included by admin.php inside ob_start().
 * Expects: $store, $cfg, $dataDir, $adminBaseUrl, $adminSection, $adminAction, $basePath, $message,
 *          $licenses, $users, $allReleases, $plans.
 * Optional: $adminCronStatus (array of last-run timestamps for cron-related site settings) when $adminSection === 'logs'.
 */
require_once __DIR__ . '/csrf.php';
require_once __DIR__ . '/secret_store.php';
$adminCsrfField = csrf_field();
if (!isset($adminSubTabs)) {
    $adminSubTabs = [];
}
if (!isset($adminSub)) {
    $adminSub = '';
}
if (!isset($message)) {
    $message = '';
}
if (isset($_GET['msg']) && $_GET['msg'] !== '') {
    $message = substr(trim((string) $_GET['msg']), 0, 500);
}
if (!isset($adminBaseUrl) || $adminBaseUrl === '') {
    $adminBaseUrl = '/';
}
if (!isset($adminSection)) {
    $adminSection = 'products';
}
if (!isset($adminAction)) {
    $adminAction = $adminBaseUrl . '/' . $adminSection;
}
if (!isset($basePath)) {
    $basePath = '';
}
$hideAdminTabs = false;
?>
<div class="wrap wrap-wide">
  <header class="portal-page-header">
  <h1>Admin</h1>
  <p class="subtitle">Licensing server configuration.</p>
  </header>
  <div id="admin-msg" class="msg <?= $message !== '' ? 'msg-info' : 'hidden' ?>" role="status"><?= htmlspecialchars($message) ?></div>
  <?php if ($message !== ''): ?>
  <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
  (function(){ var m = document.getElementById('admin-msg'); if (m && m.textContent.trim() && window.bsafeToast) { window.bsafeToast(m.textContent.trim(), 'info'); m.classList.add('hidden'); m.textContent = ''; } })();
  </script>
  <?php endif; ?>

  <?php if (!$hideAdminTabs): ?>
  <nav class="admin-tabs" aria-label="Admin sections">
    <a href="<?= $adminBaseUrl ?>/licenses"<?= $adminSection === 'licenses' ? ' class="admin-tab-active"' : '' ?>>Licencing</a>
    <a href="<?= $adminBaseUrl ?>/users"<?= $adminSection === 'users' ? ' class="admin-tab-active"' : '' ?>>Users</a>
    <a href="<?= $adminBaseUrl ?>/site"<?= $adminSection === 'site' ? ' class="admin-tab-active"' : '' ?>>Site</a>
    <a href="<?= $adminBaseUrl ?>/email"<?= $adminSection === 'email' ? ' class="admin-tab-active"' : '' ?>>Email</a>
    <a href="<?= $adminBaseUrl ?>/logs"<?= $adminSection === 'logs' ? ' class="admin-tab-active"' : '' ?>>Logs</a>
    <a href="<?= $adminBaseUrl ?>/resellers"<?= $adminSection === 'resellers' ? ' class="admin-tab-active"' : '' ?>>Resellers</a>
    <a href="<?= $adminBaseUrl ?>/intrusion"<?= $adminSection === 'intrusion' ? ' class="admin-tab-active"' : '' ?>>Intrusion</a>
    <a href="<?= $adminBaseUrl ?>/products"<?= $adminSection === 'products' ? ' class="admin-tab-active"' : '' ?>>Products</a>
    <a href="<?= $adminBaseUrl ?>/analytics"<?= $adminSection === 'analytics' ? ' class="admin-tab-active"' : '' ?>>Activity</a>
  </nav>
  <?php if (!empty($adminSubTabs)): ?>
  <nav class="admin-sub-tabs" aria-label="Section sub-navigation">
    <?php foreach ($adminSubTabs as $subId => $subLabel): ?>
    <a href="<?= $adminBaseUrl ?>/<?= htmlspecialchars($adminSection) ?>?sub=<?= rawurlencode($subId) ?>"<?= ($adminSub ?? '') === $subId ? ' class="admin-tab-active"' : '' ?>><?= htmlspecialchars($subLabel) ?></a>
    <?php endforeach; ?>
  </nav>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'licenses'): ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'check-interval'): ?>
  <div class="card">
    <h3>License check interval</h3>
    <p class="text-muted mb-1">How often clients must check again (hours). Default 24. Increase to reduce server load under high traffic (e.g. 48).</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-license-settings">
      <label for="check_interval_hours">Check interval (hours)</label>
      <input type="number" id="check_interval_hours" name="check_interval_hours" min="1" max="168" value="<?= htmlspecialchars((string)($store->getSiteSetting('check_interval_hours') ?? $cfg['check_interval_hours'] ?? '24')) ?>" placeholder="24" style="max-width:8em">
      <button type="submit" class="btn">Save license settings</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'create-license'): ?>
  <div class="card">
    <h3>Create license</h3>
    <p class="text-muted mb-1">If the user does not exist, they will be created with a random password. Optionally send them a welcome email with license details and a password reset link.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="create-license">
      <label>User email</label>
      <input type="text" name="email" required placeholder="user@example.com">
      <label>Plan</label>
      <select name="plan_id">
        <?php foreach ($plans as $p): ?>
        <option value="<?= htmlspecialchars((string) ($p['id'] ?? '')) ?>"><?= htmlspecialchars((string) ($p['name'] ?? '')) ?></option>
        <?php endforeach; ?>
      </select>
      <label>Seats</label>
      <input type="number" name="seats" value="1" min="1" max="5000">
      <label>License type</label>
      <select name="license_type" id="create-license-type">
        <option value="perpetual">Perpetual (no expiry)</option>
        <option value="subscription">Subscription (with expiry)</option>
      </select>
      <div id="create-license-expiry-wrap" style="display:none">
        <label>Expiry</label>
        <select name="expiry_preset" id="create-license-expiry-preset">
          <option value="">Custom date</option>
          <option value="30">30 days</option>
          <option value="90">90 days</option>
          <option value="365">1 year</option>
        </select>
        <input type="date" name="expires_at" id="create-license-expires-at" min="<?= date('Y-m-d', strtotime('+1 day')) ?>" style="margin-top:.5rem">
      </div>
      <div class="mt-1">
        <label><input type="checkbox" name="send_email" value="1"> Send welcome email (if user is created)</label>
        <p class="text-muted mb-0" style="font-size:.9rem">When checked and the email is not yet a user, creates the account and emails license details plus a password reset link with their temporary password.</p>
      </div>
      <button type="submit" class="btn">Create license</button>
    </form>
    <script>
    (function(){
      var typeSel = document.getElementById('create-license-type');
      var wrap = document.getElementById('create-license-expiry-wrap');
      var preset = document.getElementById('create-license-expiry-preset');
      var dateInp = document.getElementById('create-license-expires-at');
      function toggle(){
        wrap.style.display = typeSel.value === 'subscription' ? 'block' : 'none';
      }
      typeSel.addEventListener('change', toggle);
      toggle();
      preset.addEventListener('change', function(){
        if (preset.value === '') return;
        var d = new Date();
        d.setDate(d.getDate() + parseInt(preset.value, 10));
        dateInp.value = d.toISOString().slice(0, 10);
      });
    })();
    </script>
  </div>
  <?php endif; ?>
  <?php // Audit W14.C: enterprise_eval issuance UI. Calls the W13.D admin API.
  if (($adminSub ?? '') === 'enterprise-eval'): ?>
  <div class="card">
    <h3>Issue enterprise evaluation license</h3>
    <p class="text-muted mb-1">
      Sales-issued 30-day enterprise evaluation. Recipient must already have a portal account (they register first, then we attach the license to their email). Storage cap is uncapped, single machine, full features. Use this when a prospect asks for an evaluation longer than the public 7-day trial. The standard self-service trial path is at <code>/api/store/checkout-trial</code>; this admin path bypasses the trial-once-per-email cap and the storage cap.
    </p>
    <p class="text-muted mb-1">
      Action is logged as <code>license.enterprise_eval_issued</code> in the audit log; a duplicate request for an account that already has an open enterprise_eval license will be refused (409). Maximum term is 90 days; leave the days field at 30 unless sales has agreed otherwise.
    </p>
    <div id="ent-eval-status" role="status" aria-live="polite" class="text-muted" style="margin-bottom:.6rem"></div>
    <form id="ent-eval-form" autocomplete="off">
      <label for="ent-eval-email">User email</label>
      <input id="ent-eval-email" name="email" type="email" required placeholder="customer@example.com">
      <label for="ent-eval-days">Days</label>
      <input id="ent-eval-days" name="days" type="number" min="1" max="90" value="30" required>
      <label for="ent-eval-notes">Notes (optional, audit only)</label>
      <input id="ent-eval-notes" name="notes" type="text" maxlength="500" placeholder="e.g. opportunity #4421, evaluating for ACME GmbH">
      <button type="submit" class="btn">Issue evaluation license</button>
    </form>
    <div id="ent-eval-result" style="margin-top:.75rem"></div>
    <script>
    (function(){
      var form = document.getElementById('ent-eval-form');
      var status = document.getElementById('ent-eval-status');
      var result = document.getElementById('ent-eval-result');
      if (!form) return;
      function setStatus(text, ok){
        status.textContent = text || '';
        status.style.color = ok === false ? '#fca5a5' : (ok === true ? '#86efac' : '');
      }
      form.addEventListener('submit', function(ev){
        ev.preventDefault();
        var btn = form.querySelector('button[type="submit"]');
        if (btn) btn.disabled = true;
        setStatus('Issuing...', null);
        result.innerHTML = '';
        var body = {
          email: form.email.value.trim().toLowerCase(),
          days: parseInt(form.days.value, 10) || 30,
          notes: form.notes.value.trim()
        };
        var headers = {'Content-Type':'application/json','Accept':'application/json'};
        var meta = document.querySelector('meta[name="csrf-token"]');
        if (meta) headers['X-CSRF-Token'] = meta.getAttribute('content') || '';
        fetch('/api/admin/issue-enterprise-eval', {
          method: 'POST',
          credentials: 'same-origin',
          headers: headers,
          body: JSON.stringify(body)
        }).then(function(r){
          return r.json().then(function(j){ return {status:r.status, body:j}; });
        }).then(function(res){
          if (res.status === 201 && res.body && res.body.licenseKey) {
            setStatus('Issued. License key shown once below; copy it now and email it to the customer.', true);
            var keyEl = document.createElement('div');
            keyEl.style.background = '#0b1220';
            keyEl.style.border = '1px solid #374151';
            keyEl.style.padding = '.6rem';
            keyEl.style.borderRadius = '.35rem';
            keyEl.innerHTML = '<strong>License key:</strong> <code style="user-select:all">' +
              String(res.body.licenseKey).replace(/[<>&"]/g, function(c){ return ({'<':'&lt;','>':'&gt;','&':'&amp;','"':'&quot;'})[c]; }) +
              '</code><br><span style="color:#9ca3af;font-size:.85rem">Expires ' +
              String(res.body.expiresAt || '') + ' &middot; license id ' + String(res.body.licenseId || '') + '</span>';
            result.appendChild(keyEl);
            form.reset();
            form.days.value = '30';
          } else {
            var msg = (res.body && res.body.error) ? res.body.error : ('Failed (' + res.status + ').');
            setStatus(msg, false);
          }
        }).catch(function(){
          setStatus('Network error. Try again.', false);
        }).then(function(){
          if (btn) btn.disabled = false;
        });
      });
    })();
    </script>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'list'): ?>
  <?php
    $licByUser = [];
    foreach ($licenses as $r) {
        $userId = (string) ($r['user_id'] ?? $r['userId'] ?? '');
        $licUser = $userId !== '' ? $store->findUserById($userId) : null;
        $email = $licUser ? (string) ($licUser['profile']['email'] ?? $licUser['email'] ?? '') : '';
        if ($email === '') $email = $userId !== '' ? $userId : '(unassigned)';
        $licByUser[$email][] = $r;
    }
    ksort($licByUser, SORT_STRING | SORT_FLAG_CASE);
    $userKeys = array_keys($licByUser);
  ?>
  <div class="card">
    <h3>Licenses</h3>
    <p class="text-muted mb-1">Select a user to view their licenses, or show all.</p>
    <?php if (empty($licenses)): ?>
    <p class="text-muted">No licenses yet. Create one above or use the store.</p>
    <?php else: ?>
    <div class="lic-user-pills">
      <button type="button" class="lic-user-pill lic-user-pill-active" data-lic-filter="__all__">All (<?= count($licenses) ?>)</button>
      <?php foreach ($userKeys as $ue): ?>
      <button type="button" class="lic-user-pill" data-lic-filter="<?= htmlspecialchars($ue) ?>"><?= htmlspecialchars($ue) ?> (<?= count($licByUser[$ue]) ?>)</button>
      <?php endforeach; ?>
    </div>
    <div id="lic-cards-container">
    <?php foreach ($licenses as $r):
        $licId = (string) ($r['id'] ?? '');
        $licKey = (string) ($r['license_key'] ?? $r['licenseKey'] ?? '');
        $seatLimit = (int) ($r['seat_limit'] ?? $r['seatLimit'] ?? 0);
        $expAt = (string) ($r['expires_at'] ?? $r['expiresAt'] ?? '');
        $isPerpetual = $expAt === '';
        $userId = (string) ($r['user_id'] ?? $r['userId'] ?? '');
        $licUser2 = $userId !== '' ? $store->findUserById($userId) : null;
        $userEmail2 = $licUser2 ? (string) ($licUser2['profile']['email'] ?? $licUser2['email'] ?? '') : '';
        if ($userEmail2 === '') $userEmail2 = $userId !== '' ? $userId : '(unassigned)';
        $userUrl = $userId !== '' ? $adminBaseUrl . '/users?user=' . rawurlencode($userId) : '';
        $activationCount = $licId !== '' ? $store->countActivationsForLicense($licId) : 0;
        $isUsed = $activationCount > 0;
        $planName = (string) ($r['plan_id'] ?? $r['planId'] ?? '');
        $status = (string) ($r['status'] ?? '');
        if ($isPerpetual) {
            $expDisplay = 'Permanent';
        } else {
            $expTs = strtotime($expAt);
            $expDisplay = $expTs ? date('M j, Y', $expTs) : $expAt;
            if ($expTs && $expTs < time()) $expDisplay .= ' (expired)';
        }
    ?>
      <div class="lic-card" data-lic-user="<?= htmlspecialchars($userEmail2) ?>">
        <div class="lic-card-header">
          <span class="lic-card-badge <?= $isUsed ? 'lic-badge-used' : 'lic-badge-unused' ?>"><?= $isUsed ? 'Used' : 'Unused' ?></span>
          <?php if ($isUsed): ?><span class="lic-card-seats"><?= $activationCount ?>/<?= $seatLimit ?> seats</span><?php endif; ?>
          <span class="lic-card-plan"><?= htmlspecialchars($planName) ?></span>
          <?php if ($status === 'revoked'): ?><span class="lic-card-badge lic-badge-revoked">Revoked</span><?php endif; ?>
        </div>
        <div class="lic-card-key">
          <code class="mono"><?= htmlspecialchars($licKey) ?></code>
          <button type="button" class="btn-outline btn-sm license-copy-btn" data-key="<?= htmlspecialchars($licKey) ?>" title="Copy">Copy</button>
        </div>
        <div class="lic-card-meta">
          <span class="lic-card-meta-item"><span class="lic-meta-label">User</span> <?php if ($userUrl !== ''): ?><a href="<?= htmlspecialchars($userUrl) ?>"><?php endif; ?><?= htmlspecialchars($userEmail2) ?><?php if ($userUrl !== ''): ?></a><?php endif; ?></span>
          <span class="lic-card-meta-item"><span class="lic-meta-label">Expires</span> <?= htmlspecialchars($expDisplay) ?></span>
          <span class="lic-card-meta-item"><span class="lic-meta-label">Seats</span> <?= $seatLimit ?></span>
        </div>
        <?php if ($licId !== ''): ?>
        <div class="lic-card-actions">
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="lic-seats-form">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="update-license-seats">
            <input type="hidden" name="license_id" value="<?= htmlspecialchars($licId) ?>">
            <input type="number" name="seats" value="<?= (string) $seatLimit ?>" min="1" max="5000" class="lic-seats-input">
            <button type="submit" class="btn btn-sm">Update seats</button>
          </form>
          <button type="button" class="btn-outline btn-sm change-plan-btn" data-lic-id="<?= htmlspecialchars($licId) ?>" data-plan="<?= htmlspecialchars($planName) ?>" data-perpetual="<?= $isPerpetual ? '1' : '0' ?>">Change plan</button>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm('Delete this license permanently? Activations and payment links will be removed. This cannot be undone.');">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="delete-license">
            <input type="hidden" name="license_id" value="<?= htmlspecialchars($licId) ?>">
            <button type="submit" class="btn-outline btn-sm lic-btn-delete">Delete</button>
          </form>
        </div>
        <?php endif; ?>
      </div>
    <?php endforeach; ?>
    </div>
    <?php endif; ?>

    <div id="change-plan-modal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.6);display:none;align-items:center;justify-content:center;z-index:1000">
      <div class="card" style="max-width:28rem;margin:1rem">
        <h3>Change license plan</h3>
        <p class="text-muted mb-1">Update plan or convert subscription to perpetual. Cannot change perpetual back to subscription.</p>
        <form method="post" action="<?= htmlspecialchars($adminAction) ?>" id="change-plan-form">
          <?= $adminCsrfField ?>
          <input type="hidden" name="action" value="change-license-plan">
          <input type="hidden" name="license_id" id="change-plan-license-id">
          <label for="change-plan-new-plan">New plan</label>
          <select name="new_plan_id" id="change-plan-new-plan" required>
            <?php foreach ($plans as $p): ?>
            <option value="<?= htmlspecialchars((string) ($p['id'] ?? '')) ?>"><?= htmlspecialchars((string) ($p['name'] ?? '')) ?></option>
            <?php endforeach; ?>
          </select>
          <label for="change-plan-new-type">License type</label>
          <select name="new_type" id="change-plan-new-type">
            <option value="perpetual">Perpetual (no expiry)</option>
            <option value="subscription">Subscription (with expiry)</option>
          </select>
          <div id="change-plan-expiry-wrap" style="display:none;margin-top:.5rem">
            <label for="change-plan-expiry-preset">Expiry</label>
            <select name="expiry_preset" id="change-plan-expiry-preset">
              <option value="">Custom date</option>
              <option value="30">30 days</option>
              <option value="90">90 days</option>
              <option value="365">1 year</option>
            </select>
            <input type="date" name="expires_at" id="change-plan-expires-at" style="margin-top:.25rem">
          </div>
          <div style="margin-top:1rem;display:flex;gap:.5rem">
            <button type="submit" class="btn">Update license</button>
            <button type="button" class="btn-outline" id="change-plan-cancel">Cancel</button>
          </div>
        </form>
      </div>
    </div>
    <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
    (function(){
      var pills = document.querySelectorAll('.lic-user-pill');
      var cards = document.querySelectorAll('.lic-card');
      pills.forEach(function(pill){
        pill.onclick = function(){
          pills.forEach(function(p){ p.classList.remove('lic-user-pill-active'); });
          pill.classList.add('lic-user-pill-active');
          var filter = pill.getAttribute('data-lic-filter');
          cards.forEach(function(c){
            c.style.display = (filter === '__all__' || c.getAttribute('data-lic-user') === filter) ? '' : 'none';
          });
        };
      });
      document.querySelectorAll('.license-copy-btn').forEach(function(btn){
        btn.onclick=function(){ var k=this.getAttribute('data-key'); if(k){ try{ navigator.clipboard.writeText(k); if(window.bsafeToast) window.bsafeToast('License copied to clipboard.','success'); }catch(e){ if(window.bsafeToast) window.bsafeToast('Copy failed','error'); else alert('Copy failed'); } } };
      });
      var modal = document.getElementById('change-plan-modal');
      var form = document.getElementById('change-plan-form');
      var typeSel = document.getElementById('change-plan-new-type');
      var expiryWrap = document.getElementById('change-plan-expiry-wrap');
      var preset = document.getElementById('change-plan-expiry-preset');
      var dateInp = document.getElementById('change-plan-expires-at');
      function toggleExpiry(){ expiryWrap.style.display = (typeSel && typeSel.value === 'subscription') ? 'block' : 'none'; }
      if (typeSel) typeSel.addEventListener('change', toggleExpiry);
      if (preset && dateInp) preset.addEventListener('change', function(){ if(preset.value){ var d=new Date(); d.setDate(d.getDate()+parseInt(preset.value,10)); dateInp.value=d.toISOString().slice(0,10); } });
      document.querySelectorAll('.change-plan-btn').forEach(function(btn){
        btn.onclick=function(){
          var licId = this.getAttribute('data-lic-id');
          var plan = this.getAttribute('data-plan');
          var perpetual = this.getAttribute('data-perpetual') === '1';
          if (!licId || !form) return;
          document.getElementById('change-plan-license-id').value = licId;
          var planSel = document.getElementById('change-plan-new-plan');
          if (planSel) planSel.value = plan || planSel.options[0].value;
          if (typeSel) {
            typeSel.value = perpetual ? 'perpetual' : 'subscription';
            typeSel.options[1].disabled = perpetual;
          }
          toggleExpiry();
          if (modal) { modal.classList.remove('hidden'); modal.style.display = 'flex'; }
        };
      });
      var cancelBtn = document.getElementById('change-plan-cancel');
      if (cancelBtn && modal) cancelBtn.onclick = function(){ modal.classList.add('hidden'); modal.style.display = 'none'; };
      if (modal) modal.onclick = function(e){ if (e.target === modal) { modal.classList.add('hidden'); modal.style.display = 'none'; } };
    })();
    </script>
  </div>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'users'): ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'create-user'): ?>
  <div class="card">
    <h3>Create user</h3>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="create-user">
      <label>Email</label>
      <?php $createUserEmail = $_SESSION['admin_form_create_user']['email'] ?? ''; unset($_SESSION['admin_form_create_user']); ?>
      <input type="text" name="email" required placeholder="user@example.com" value="<?= htmlspecialchars($createUserEmail) ?>">
      <label>Password (min 8 chars)</label>
      <div class="pw-wrap"><input type="password" name="password" required minlength="8" maxlength="256" autocomplete="new-password"></div>
      <button type="submit" class="btn">Create user</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'create-admin'): ?>
  <?php
  $oneShotToken = isset($_GET['oneshot']) ? trim((string) $_GET['oneshot']) : '';
  $oneShotData = $_SESSION['admin_create_admin_oneshot'] ?? null;
  $showOneShot = false;
  $oneShotEmail = '';
  $oneShotPw = '';
  if ($oneShotToken !== '' && is_array($oneShotData)
      && hash_equals((string) ($oneShotData['token'] ?? ''), $oneShotToken)
      && (int) ($oneShotData['expires_at'] ?? 0) > time()) {
      $showOneShot = true;
      $oneShotEmail = (string) ($oneShotData['email'] ?? '');
      $oneShotPw = (string) ($oneShotData['password'] ?? '');
      unset($_SESSION['admin_create_admin_oneshot']);
  } elseif (is_array($oneShotData) && (int) ($oneShotData['expires_at'] ?? 0) <= time()) {
      unset($_SESSION['admin_create_admin_oneshot']);
  }
  ?>
  <?php if ($showOneShot): ?>
  <div class="card" style="border:1px solid #f59e0b;background:#451a03;color:#fef3c7">
    <h3>Generated admin password (shown once)</h3>
    <p>This password will not be shown again. Copy it now and deliver it to the admin out-of-band (e.g. password manager, signal). Reload this page and it will be gone.</p>
    <p><strong>Email:</strong> <?= htmlspecialchars($oneShotEmail) ?></p>
    <p><strong>Password:</strong> <code style="background:#0b0f19;padding:.25rem .5rem;border-radius:.25rem;font-size:1.1em;user-select:all"><?= htmlspecialchars($oneShotPw) ?></code></p>
    <p class="text-muted" style="font-size:0.9em">The admin should sign in and change this password immediately. The grant has been recorded in the audit log; the password itself is NOT logged.</p>
  </div>
  <?php endif; ?>
  <div class="card">
    <h3>Create admin</h3>
    <p class="text-muted">Set a password yourself, OR leave it blank to have a strong one generated. Generated passwords are shown only once on the next page; they are never written to flash messages, logs, or stored anywhere except hashed in the database.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="create-admin">
      <label>Email (optional; default admin@localhost)</label>
      <input type="text" name="email" placeholder="admin@example.com">
      <label>Password (optional; random if empty)</label>
      <div class="pw-wrap"><input type="password" name="password" placeholder="leave empty to generate" autocomplete="new-password"></div>
      <button type="submit" class="btn">Create or update admin</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'create-reseller'): ?>
  <div class="card">
    <h3>Create reseller</h3>
    <p class="text-muted mb-1">Create a reseller account and portal user. They will see discounted pricing when signed in. For applications from the signup page, use <a href="<?= htmlspecialchars($adminBaseUrl) ?>/resellers?sub=applications">Resellers &gt; Applications</a>.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="create-reseller-account">
      <input type="hidden" name="redirect_section" value="users">
      <label>Email</label>
      <?php $fr = $_SESSION['admin_form_create_reseller'] ?? []; unset($_SESSION['admin_form_create_reseller']); ?>
      <input type="text" name="email" required placeholder="reseller@example.com" value="<?= htmlspecialchars($fr['email'] ?? '') ?>">
      <label>Company name</label>
      <input type="text" name="company_name" placeholder="Company" value="<?= htmlspecialchars($fr['company_name'] ?? '') ?>">
      <label>Price override (cents/seat, optional)</label>
      <input type="number" name="price_cents_override" placeholder="e.g. 559">
      <button type="submit" class="btn">Create reseller account</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'create-nonprofit'): ?>
  <div class="card">
    <h3>Create nonprofit</h3>
    <p class="text-muted mb-1">Create or approve a nonprofit user. They will see 50% off pricing when signed in. For applications from the signup page, use <a href="<?= htmlspecialchars($adminBaseUrl) ?>/resellers?sub=nonprofit-apps">Resellers &gt; Nonprofit applications</a>.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="approve-nonprofit">
      <input type="hidden" name="redirect_section" value="users">
      <label>Email</label>
      <?php $fnp = $_SESSION['admin_form_approve_nonprofit'] ?? []; unset($_SESSION['admin_form_approve_nonprofit']); ?>
      <input type="text" name="email" required placeholder="contact@nonprofit.org" value="<?= htmlspecialchars($fnp['email'] ?? '') ?>">
      <label>Organization name</label>
      <input type="text" name="org_name" placeholder="Nonprofit Inc" value="<?= htmlspecialchars($fnp['org_name'] ?? '') ?>">
      <button type="submit" class="btn">Create or approve nonprofit</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'list'): ?>
  <?php
  $userFilter = isset($_GET['user_filter']) ? trim((string) $_GET['user_filter']) : 'all';
  if (!in_array($userFilter, ['all', 'users', 'admins', 'resellers', 'nonprofits'], true)) $userFilter = 'all';
  $usersFiltered = $users;
  if ($userFilter === 'admins') {
    $usersFiltered = array_filter($users, fn($u) => in_array($u['id'] ?? '', $adminUserIds ?? [], true));
  } elseif ($userFilter === 'users') {
    $usersFiltered = array_filter($users, fn($u) => (($u['user_type'] ?? 'user') === 'user') && !in_array($u['id'] ?? '', $adminUserIds ?? [], true));
  } elseif ($userFilter === 'resellers') {
    $usersFiltered = array_filter($users, fn($u) => ($u['user_type'] ?? 'user') === 'reseller');
  } elseif ($userFilter === 'nonprofits') {
    $usersFiltered = array_filter($users, fn($u) => ($u['user_type'] ?? 'user') === 'nonprofit');
  }
  $listBaseUrl = $adminBaseUrl . '/users?sub=list';
  ?>
  <div class="card">
    <h3>Users</h3>
    <p class="text-muted mb-1">Click a user to edit or delete.</p>
    <p class="user-filter-row" style="margin:0.5rem 0 1rem;font-size:0.95rem">
      <label for="userFilter">Show </label>
      <select id="userFilter" aria-label="Filter by type" onchange="location.href='<?= htmlspecialchars($listBaseUrl) ?>&user_filter='+this.value">
        <option value="all"<?= $userFilter === 'all' ? ' selected' : '' ?>>All</option>
        <option value="users"<?= $userFilter === 'users' ? ' selected' : '' ?>>Users</option>
        <option value="admins"<?= $userFilter === 'admins' ? ' selected' : '' ?>>Admins</option>
        <option value="resellers"<?= $userFilter === 'resellers' ? ' selected' : '' ?>>Resellers</option>
        <option value="nonprofits"<?= $userFilter === 'nonprofits' ? ' selected' : '' ?>>NonProfits</option>
      </select>
    </p>
    <table>
      <thead><tr><th>Email</th><th>User ID</th><th>Type</th><th>Created</th></tr></thead>
      <tbody>
      <?php foreach ($usersFiltered as $r):
        $uid = $r['id'] ?? '';
        $userUrl = $adminBaseUrl . '/users?user=' . rawurlencode($uid) . ($userFilter !== 'all' ? '&user_filter=' . rawurlencode($userFilter) : '');
        $isAdmin = in_array($uid, $adminUserIds ?? [], true);
        $ut = $r['user_type'] ?? 'user';
        $userTypeDisplay = $isAdmin ? 'Admin' : '';
        if ($ut === 'reseller') $userTypeDisplay .= ($userTypeDisplay ? ', ' : '') . 'Reseller';
        elseif ($ut === 'nonprofit') $userTypeDisplay .= ($userTypeDisplay ? ', ' : '') . 'Nonprofit';
        else $userTypeDisplay = $userTypeDisplay ?: 'User';
      ?>
      <tr>
        <td><a href="<?= htmlspecialchars($userUrl) ?>&sub=user-detail"><?= htmlspecialchars((string) ($r['email'] ?? '')) ?></a></td>
        <td class="mono"><a href="<?= htmlspecialchars($userUrl) ?>&sub=user-detail"><?= htmlspecialchars((string) $uid) ?></a></td>
        <td><?= htmlspecialchars($userTypeDisplay) ?></td>
        <td data-created-at="<?= htmlspecialchars((string) ($r['created_at'] ?? '')) ?>"><?= htmlspecialchars((string) ($r['created_at'] ?? '')) ?></td>
      </tr>
      <?php endforeach; ?>
      </tbody>
    </table>
  </div>
  <?php endif; ?>
  <?php if (!empty($selectedUser) && (empty($adminSubTabs) || ($adminSub ?? '') === 'user-detail')): ?>
  <div class="card">
    <h3>User: <?= htmlspecialchars($selectedUser['profile']['email'] ?? $selectedUser['email'] ?? '') ?></h3>
    <?php $backUrl = $adminBaseUrl . '/users' . (!empty($adminSubTabs) ? '?sub=list' : '') . (isset($_GET['user_filter']) && $_GET['user_filter'] !== '' ? '&user_filter=' . rawurlencode($_GET['user_filter']) : ''); ?>
    <p class="text-muted mb-1"><a href="<?= htmlspecialchars($backUrl) ?>">Back to users</a></p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="update-user">
      <input type="hidden" name="user_id" value="<?= htmlspecialchars((string) ($selectedUser['id'] ?? '')) ?>">
      <label>Email (read-only)</label>
      <input type="text" value="<?= htmlspecialchars($selectedUser['profile']['email'] ?? $selectedUser['email'] ?? '') ?>" readonly>
      <label>Full name</label>
      <input type="text" name="full_name" value="<?= htmlspecialchars($selectedUser['profile']['full_name'] ?? '') ?>" placeholder="Full name">
      <label>Company</label>
      <input type="text" name="company_name" value="<?= htmlspecialchars($selectedUser['profile']['company_name'] ?? '') ?>" placeholder="Company">
      <label>User type</label>
      <select name="user_type">
        <option value="user"<?= ($selectedUser['user_type'] ?? 'user') === 'user' ? ' selected' : '' ?>>User</option>
        <option value="reseller"<?= ($selectedUser['user_type'] ?? '') === 'reseller' ? ' selected' : '' ?>>Reseller</option>
        <option value="nonprofit"<?= ($selectedUser['user_type'] ?? '') === 'nonprofit' ? ' selected' : '' ?>>Nonprofit</option>
      </select>
      <label>Account status</label>
      <select name="account_status">
        <option value="active"<?= ($selectedUser['account_status'] ?? 'active') === 'active' ? ' selected' : '' ?>>Active</option>
        <option value="hold"<?= ($selectedUser['account_status'] ?? '') === 'hold' ? ' selected' : '' ?>>Hold (account blocked)</option>
      </select>
      <?php if (($selectedUser['account_status'] ?? 'active') === 'hold'): ?>
      <p class="text-muted mb-1"><strong>User is blocked by account status.</strong> Set to Active above and click Save to restore access.</p>
      <?php endif; ?>
      <button type="submit" class="btn">Save</button>
    </form>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="mt-2">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="reset-password">
      <input type="hidden" name="user_id" value="<?= htmlspecialchars((string) ($selectedUser['id'] ?? '')) ?>">
      <label>New password</label>
      <div class="pw-wrap"><input type="password" name="new_password" placeholder="Min 8 chars, upper, lower, digit" minlength="8" autocomplete="new-password"></div>
      <label>Confirm password</label>
      <div class="pw-wrap"><input type="password" name="confirm_password" placeholder="Repeat password" minlength="8"></div>
      <button type="submit" class="btn btn-outline">Reset password</button>
    </form>
    <div class="mt-2">
      <?php if (in_array($selectedUser['id'] ?? '', $adminUserIds ?? [], true)): ?>
      <?php $canRevokeAdmin = count($adminUserIds ?? []) > 1; ?>
      <?php if ($canRevokeAdmin): ?>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm(<?= htmlspecialchars(json_encode('Revoke admin rights for ' . ($selectedUser['profile']['email'] ?? $selectedUser['email'] ?? '') . '?'), ENT_QUOTES, 'UTF-8') ?>);">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="revoke-admin">
        <input type="hidden" name="user_id" value="<?= htmlspecialchars((string) ($selectedUser['id'] ?? '')) ?>">
        <button type="submit" class="btn btn-outline">Revoke admin</button>
      </form>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm('Delete this admin account completely? This cannot be undone.');">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="delete-admin-user">
        <input type="hidden" name="user_id" value="<?= htmlspecialchars((string) ($selectedUser['id'] ?? '')) ?>">
        <button type="submit" class="btn btn-red">Delete account</button>
      </form>
      <?php else: ?>
      <span class="text-muted">Last admin (cannot revoke or delete)</span>
      <?php endif; ?>
      <?php else: ?>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm('Delete this user and all their licenses? This cannot be undone.');">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="delete-user">
        <input type="hidden" name="user_id" value="<?= htmlspecialchars((string) ($selectedUser['id'] ?? '')) ?>">
        <button type="submit" class="btn btn-red">Delete user</button>
      </form>
      <?php endif; ?>
    </div>
    <?php if (!empty($selectedUser['licenses'])): ?>
    <h4 class="mt-2">Licenses</h4>
    <ul>
    <?php foreach ($selectedUser['licenses'] as $lic): ?>
    <li><?= htmlspecialchars((string) ($lic['licenseKey'] ?? $lic['license_key'] ?? '')) ?> (<?= htmlspecialchars((string) ($lic['planId'] ?? $lic['plan_id'] ?? '')) ?>)</li>
    <?php endforeach; ?>
    </ul>
    <?php endif; ?>
  </div>
  <?php endif; ?>
  <p class="text-muted mb-1">To unblock rate-limited users or IPs, go to <a href="<?= $adminBaseUrl ?>/intrusion">Intrusion</a>.</p>
  <?php endif; ?>

  <?php if ($adminSection === 'site'): ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'admin-secret'): ?>
  <div class="card">
    <h3>Admin secret (CLI / cron)</h3>
    <p class="text-muted mb-1">Secret for CLI commands (create-user, create-admin, etc.) and cron token. Stored in site settings. Set or regenerate here.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" onsubmit="return confirm('Regenerate admin secret? Update any cron jobs or scripts that use it.');">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="regenerate-admin-secret">
      <label class="text-muted" style="font-size:.85rem;display:block;margin-top:.5rem">Confirm with your admin password</label>
      <input type="password" name="_admin_reauth_password" autocomplete="current-password" required style="max-width:18rem">
      <button type="submit" class="btn btn-outline mt-1"><?= $store->getSiteSetting('admin_secret') ? 'Regenerate' : 'Generate' ?> admin secret</button>
    </form>
    <?php if ($store->getSiteSetting('admin_secret')): ?><span class="text-muted" style="font-size:.85rem">Configured</span><?php endif; ?>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'auth-secret'): ?>
  <div class="card">
    <h3>Regenerate auth secret</h3>
    <p class="text-muted mb-1">Generate a new session signing key. All users will be logged out and must sign in again. Use periodically for security. The new secret is stored in site settings.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" onsubmit="return confirm('Regenerate auth secret? All users will be logged out.');">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="regenerate-auth-secret">
      <label class="text-muted" style="font-size:.85rem;display:block;margin-top:.5rem">Confirm with your admin password</label>
      <input type="password" name="_admin_reauth_password" autocomplete="current-password" required style="max-width:18rem">
      <button type="submit" class="btn btn-outline mt-1">Regenerate auth secret</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'site-settings'): ?>
  <div class="card">
    <h3>Site settings</h3>
    <p class="text-muted mb-1">Site name, URL, and support email. These appear in emails and user-facing pages.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-site-settings">
      <label>Site name</label>
      <input type="text" name="site_name" value="<?= htmlspecialchars((string)($store->getSiteSetting('site_name') ?: ($cfg['site_name'] ?? 'BSAFE'))) ?>" placeholder="BSAFE">
      <label>Site URL (e.g. https://license.example.com)</label>
      <input type="url" name="site_url" value="<?= htmlspecialchars((string)($store->getSiteSetting('site_url') ?: ($cfg['site_url'] ?? ''))) ?>" placeholder="https://...">
      <label>Support email</label>
      <input type="email" name="support_email" value="<?= htmlspecialchars((string)($store->getSiteSetting('support_email') ?: ($cfg['support_email'] ?? ''))) ?>" placeholder="support@example.com">
      <button type="submit" class="btn">Save site settings</button>
    </form>
  </div>
  <div class="card">
    <h3>Encryption and OAuth readiness</h3>
    <p class="text-muted mb-1">Quick check for the secret-store key and how OAuth client secrets are stored. For production, prefer setting <code>BSAFE_SECRET_STORE_KEY</code> in the environment so the encryption key is not only in the database.</p>
    <?php
    $healthGStored = (string) ($store->getSiteSetting('oauth_google_client_secret') ?: '');
    $healthMStored = (string) ($store->getSiteSetting('oauth_microsoft_client_secret') ?: '');
    $healthFStored = (string) ($store->getSiteSetting('oauth_facebook_client_secret') ?: '');
    $healthGStat = secret_store_oauth_secret_status($healthGStored);
    $healthMStat = secret_store_oauth_secret_status($healthMStored);
    $healthFStat = secret_store_oauth_secret_status($healthFStored);
    $healthSsConfigured = secret_store_get_configured_key_bytes($store, $cfg ?? []) !== '';
    $healthSsSource = secret_store_key_source($store, $cfg ?? []);
    $healthStatLabel = static function (string $s): string {
        if ($s === 'encrypted') return 'Encrypted at rest (AES-256-GCM)';
        if ($s === 'plaintext') return 'Legacy plaintext (save Social login to encrypt)';
        return 'Not set';
    };
    ?>
    <table class="admin-readiness-table" style="width:100%;max-width:36rem;border-collapse:collapse;font-size:.9rem">
      <tbody>
      <tr><th scope="row" style="text-align:left;padding:.35rem .5rem .35rem 0;color:#9ca3af;font-weight:600">Secret-store key</th><td style="padding:.35rem 0"><?= $healthSsConfigured ? '<span style="color:#86efac">Present</span>' : '<span style="color:#fcd34d">Not in config/env/site yet</span>' ?> <span class="text-muted">(<?= htmlspecialchars($healthSsSource) ?>)</span></td></tr>
      <tr><th scope="row" style="text-align:left;padding:.35rem .5rem .35rem 0;color:#9ca3af;font-weight:600">Google client secret</th><td style="padding:.35rem 0"><?= htmlspecialchars($healthStatLabel($healthGStat)) ?></td></tr>
      <tr><th scope="row" style="text-align:left;padding:.35rem .5rem .35rem 0;color:#9ca3af;font-weight:600">Microsoft client secret</th><td style="padding:.35rem 0"><?= htmlspecialchars($healthStatLabel($healthMStat)) ?></td></tr>
      <tr><th scope="row" style="text-align:left;padding:.35rem .5rem .35rem 0;color:#9ca3af;font-weight:600">Facebook client secret</th><td style="padding:.35rem 0"><?= htmlspecialchars($healthStatLabel($healthFStat)) ?></td></tr>
      </tbody>
    </table>
    <p class="text-muted mb-1 mt-1" style="font-size:.85rem">Configure providers under <a href="<?= htmlspecialchars($adminBaseUrl) ?>/site?sub=social-login">Social login</a>. For a plain-text backup of critical secrets (USB or vault), use <a href="<?= htmlspecialchars($adminBaseUrl) ?>/site?sub=secrets-backup">Offline secrets backup</a>. For a ZIP of the whole data directory (DB, releases, logs), use <a href="<?= htmlspecialchars($adminBaseUrl) ?>/site?sub=site-archive">Full site backup</a>.</p>
    <?php if (!$healthSsConfigured): ?>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="mt-1">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="ensure-secret-store-key">
      <button type="submit" class="btn btn-outline">Generate secret-store key now</button>
      <span class="text-muted" style="font-size:.82rem;margin-left:.5rem">Saves a random key to site settings (same as first OAuth save).</span>
    </form>
    <?php endif; ?>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'social-login'):
    require_once __DIR__ . '/oauth_social.php';
    $oauthBp = $basePath ?? '';
    $oauthGoogleCb = (string) (oauth_social_provider_config($store, $cfg, 'google', $oauthBp)['callback_uri'] ?? '');
    $oauthMicrosoftCb = (string) (oauth_social_provider_config($store, $cfg, 'microsoft', $oauthBp)['callback_uri'] ?? '');
    $oauthFacebookCb = (string) (oauth_social_provider_config($store, $cfg, 'facebook', $oauthBp)['callback_uri'] ?? '');
    $secretStoreReady = secret_store_has_key($store, $cfg ?? []);
    $gEnabled = $store->getSiteSetting('oauth_google_enabled') === '1';
    $gIdVal = (string) ($store->getSiteSetting('oauth_google_client_id') ?: '');
    $gSecStored = (string) ($store->getSiteSetting('oauth_google_client_secret') ?: '');
    $gSecSet = false;
    try { $gSecSet = secret_store_decrypt_value($gSecStored, $store, $cfg ?? []) !== ''; } catch (Throwable $e) { $gSecSet = false; }
    $mEnabled = $store->getSiteSetting('oauth_microsoft_enabled') === '1';
    $mIdVal = (string) ($store->getSiteSetting('oauth_microsoft_client_id') ?: '');
    $mSecStored = (string) ($store->getSiteSetting('oauth_microsoft_client_secret') ?: '');
    $mSecSet = false;
    try { $mSecSet = secret_store_decrypt_value($mSecStored, $store, $cfg ?? []) !== ''; } catch (Throwable $e) { $mSecSet = false; }
    $mTenantVal = (string) ($store->getSiteSetting('oauth_microsoft_tenant') ?: 'common');
    if ($mTenantVal === '') {
        $mTenantVal = 'common';
    }
    $fEnabled = $store->getSiteSetting('oauth_facebook_enabled') === '1';
    $fIdVal = (string) ($store->getSiteSetting('oauth_facebook_client_id') ?: '');
    $fSecStored = (string) ($store->getSiteSetting('oauth_facebook_client_secret') ?: '');
    $fSecSet = false;
    try { $fSecSet = secret_store_decrypt_value($fSecStored, $store, $cfg ?? []) !== ''; } catch (Throwable $e) { $fSecSet = false; }
  ?>
  <div class="card">
    <h3>Social login (Google / Microsoft / Facebook)</h3>
    <p class="text-muted mb-1">Store OAuth client IDs and secrets here. Set <strong>Site URL</strong> on <a href="<?= htmlspecialchars($adminBaseUrl) ?>/site?sub=site-settings">Site settings</a> first so the redirect addresses below are correct. Linking rules for existing accounts follow <strong>verified email</strong> policy (see <code>docs/developer/licensing-php/OAUTH_EMAIL_MERGE_POLICY.md</code> in the BSAFE repository).</p>
    <?php if (!$secretStoreReady): ?>
    <p class="text-muted mb-1" style="font-size:.85rem;color:#fca5a5">Secret store is unavailable (no storage). With a normal install, a key is created in site settings when you save OAuth secrets, or use <a href="<?= htmlspecialchars($adminBaseUrl) ?>/site?sub=site-settings">Site settings</a> to generate it early.</p>
    <?php else: ?>
    <p class="text-muted mb-1" style="font-size:.85rem">Optional: set <code>BSAFE_SECRET_STORE_KEY</code> (32-byte base64 or 64-char hex) in the environment so the key is not only in the database. See readiness on <a href="<?= htmlspecialchars($adminBaseUrl) ?>/site?sub=site-settings">Site settings</a>.</p>
    <?php endif; ?>
    <p class="text-muted mb-2" style="font-size:.85rem">OAuth endpoints are <code>/oauth/google/start</code>, <code>/oauth/google/callback</code>, <code>/oauth/microsoft/start</code>, <code>/oauth/microsoft/callback</code>, <code>/oauth/facebook/start</code>, and <code>/oauth/facebook/callback</code> (with your site base path in front when the app is not at the domain root, for example <code>/index.php/oauth/…</code>). Login buttons are shown only when provider is enabled and credentials are complete. If Google shows <strong>redirect_uri_mismatch</strong>, add <strong>every</strong> redirect URI you use (with and without <code>www</code>, and exactly <code>https</code> vs <code>http</code>) to the provider console; the values below are what this server sends.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-oauth-social-login">

      <h4 class="mt-2" style="font-size:1rem;color:#e5e7eb;border-bottom:1px solid #374151;padding-bottom:.35rem">Google (Gmail / Google account)</h4>
      <details class="admin-oauth-help mb-1" style="margin:.5rem 0 1rem">
        <summary style="cursor:pointer;color:#93c5fd;font-size:.9rem">What to do in Google Cloud Console</summary>
        <ol class="text-muted mt-1" style="font-size:.88rem;line-height:1.65;padding-left:1.25rem;max-width:52rem">
          <li>Open <a href="https://console.cloud.google.com/" target="_blank" rel="noopener noreferrer">Google Cloud Console</a> and select or create a project.</li>
          <li>Go to <strong>APIs &amp; Services</strong> &rarr; <strong>OAuth consent screen</strong>. Choose <strong>External</strong> (unless you use Google Workspace only internally). Fill app name, support email, and authorized domains if required.</li>
          <li>Go to <strong>APIs &amp; Services</strong> &rarr; <strong>Credentials</strong> &rarr; <strong>Create credentials</strong> &rarr; <strong>OAuth client ID</strong>.</li>
          <li>Application type: <strong>Web application</strong>.</li>
          <li>Under <strong>Authorized redirect URIs</strong>, click <strong>Add URI</strong> and paste <strong>exactly</strong> the value shown below (no trailing slash unless it is part of your Site URL).</li>
          <li>Copy the <strong>Client ID</strong> and <strong>Client secret</strong> into the fields below, enable the checkbox, and save this page.</li>
        </ol>
      </details>
      <?php if ($oauthGoogleCb !== ''): ?>
      <label>Google redirect URI (paste into Google &quot;Authorized redirect URIs&quot;)</label>
      <input type="text" readonly class="oauth-redirect-readonly" value="<?= htmlspecialchars($oauthGoogleCb) ?>" onclick="this.select()" style="width:100%;max-width:48rem;font-family:ui-monospace,monospace;font-size:.82rem;margin-bottom:.75rem">
      <?php else: ?>
      <p class="text-muted mb-1" style="font-size:.88rem"><strong>Set Site URL</strong> in Site settings to generate the redirect URI for Google.</p>
      <?php endif; ?>
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:.5rem">
        <input type="checkbox" name="oauth_google_enabled" value="1" <?= $gEnabled ? 'checked' : '' ?> style="width:auto;margin:0">
        Enable Google sign-in (after portal OAuth is implemented)
      </label>
      <label>Google Client ID</label>
      <input type="text" name="oauth_google_client_id" value="<?= htmlspecialchars($gIdVal) ?>" placeholder="xxxxx.apps.googleusercontent.com" autocomplete="off" maxlength="512" style="max-width:48rem">
      <label>Google Client secret</label>
      <div class="pw-wrap" style="max-width:48rem"><input type="password" name="oauth_google_client_secret" autocomplete="off" placeholder="<?= $gSecSet ? '•••••••• (leave blank to keep)' : '' ?>" maxlength="512"></div>
      <?php if ($gSecSet): ?><span class="text-muted" style="font-size:.85rem">Secret on file</span><?php endif; ?>
      <?php if ($gSecSet): ?>
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:.5rem">
        <input type="checkbox" name="oauth_google_clear_secret" value="1" style="width:auto;margin:0">
        Clear stored Google client secret
      </label>
      <?php endif; ?>

      <h4 class="mt-3" style="font-size:1rem;color:#e5e7eb;border-bottom:1px solid #374151;padding-bottom:.35rem">Microsoft (work, school, or personal account)</h4>
      <details class="admin-oauth-help mb-1" style="margin:.5rem 0 1rem">
        <summary style="cursor:pointer;color:#93c5fd;font-size:.9rem">What to do in Microsoft Entra admin center</summary>
        <ol class="text-muted mt-1" style="font-size:.88rem;line-height:1.65;padding-left:1.25rem;max-width:52rem">
          <li>Open <a href="https://entra.microsoft.com/" target="_blank" rel="noopener noreferrer">Microsoft Entra admin center</a> (or Azure Portal &rarr; Microsoft Entra ID).</li>
          <li>Go to <strong>Identity</strong> &rarr; <strong>Applications</strong> &rarr; <strong>App registrations</strong> &rarr; <strong>New registration</strong>.</li>
          <li>Name your app (e.g. BSAFE Licensing). For <strong>Supported account types</strong>, choose <strong>Accounts in any organizational directory and personal Microsoft accounts</strong> if you want both work and personal logins (matches tenant <code>common</code> below), or a stricter option for one tenant only.</li>
          <li>Set <strong>Redirect URI</strong>: platform <strong>Web</strong>, URL = the value shown below (exact match).</li>
          <li>If sign-in fails with <strong>invalid_request</strong> / redirect URI not valid (often on mobile), Entra rejected the URI: add <strong>every</strong> variant you use here under <strong>Authentication</strong> &rarr; <strong>Web</strong> &rarr; <strong>Redirect URIs</strong> (with and without <code>www</code>, exact <code>https</code>, and any <code>/index.php</code> or subpath shown in the field below). Microsoft requires a character-for-character match.</li>
          <li>After creation, copy the <strong>Application (client) ID</strong> into <strong>Microsoft Client ID</strong> below.</li>
          <li>Go to <strong>Certificates &amp; secrets</strong> &rarr; <strong>New client secret</strong>. Copy the secret <strong>value</strong> immediately into <strong>Microsoft Client secret</strong> below (it is shown only once).</li>
          <li>Optional: under <strong>Authentication</strong>, enable <strong>ID tokens</strong> if the OAuth library requests OpenID scope (often required for sign-in).</li>
          <li>Under <strong>API permissions</strong>, ensure delegated <strong>Microsoft Graph</strong> includes <strong>openid</strong>, <strong>email</strong>, <strong>profile</strong>, and <strong>User.Read</strong>. Without <strong>User.Read</strong>, some work or school accounts may not return an email from Microsoft Graph, and sign-in can fail. Grant admin consent for your organization if Entra requires it.</li>
          <li><strong>Tenant</strong> field: use <code>common</code> for multi-tenant + personal Microsoft accounts; or your <strong>Directory (tenant) ID</strong> for a single organization only.</li>
        </ol>
      </details>
      <?php if ($oauthMicrosoftCb !== ''): ?>
      <label>Microsoft redirect URI (paste into app registration &rarr; Authentication &rarr; Web redirect)</label>
      <input type="text" readonly class="oauth-redirect-readonly" value="<?= htmlspecialchars($oauthMicrosoftCb) ?>" onclick="this.select()" style="width:100%;max-width:48rem;font-family:ui-monospace,monospace;font-size:.82rem;margin-bottom:.75rem">
      <?php else: ?>
      <p class="text-muted mb-1" style="font-size:.88rem"><strong>Set Site URL</strong> in Site settings to generate the redirect URI for Microsoft.</p>
      <?php endif; ?>
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:.5rem">
        <input type="checkbox" name="oauth_microsoft_enabled" value="1" <?= $mEnabled ? 'checked' : '' ?> style="width:auto;margin:0">
        Enable Microsoft sign-in (after portal OAuth is implemented)
      </label>
      <label>Microsoft Client ID</label>
      <input type="text" name="oauth_microsoft_client_id" value="<?= htmlspecialchars($mIdVal) ?>" placeholder="xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" autocomplete="off" maxlength="512" style="max-width:48rem">
      <label>Microsoft Client secret</label>
      <div class="pw-wrap" style="max-width:48rem"><input type="password" name="oauth_microsoft_client_secret" autocomplete="off" placeholder="<?= $mSecSet ? '•••••••• (leave blank to keep)' : '' ?>" maxlength="512"></div>
      <?php if ($mSecSet): ?><span class="text-muted" style="font-size:.85rem">Secret on file</span><?php endif; ?>
      <?php if ($mSecSet): ?>
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:.5rem">
        <input type="checkbox" name="oauth_microsoft_clear_secret" value="1" style="width:auto;margin:0">
        Clear stored Microsoft client secret
      </label>
      <?php endif; ?>
      <label>Microsoft authority tenant</label>
      <input type="text" name="oauth_microsoft_tenant" value="<?= htmlspecialchars($mTenantVal) ?>" placeholder="common" maxlength="64" style="max-width:24rem" title="Usually common, or your tenant GUID for one org only">
      <p class="text-muted mb-1" style="font-size:.82rem">Login URL uses <code>https://login.microsoftonline.com/&lt;tenant&gt;/oauth2/v2.0/authorize</code>. Use <code>common</code> unless you restrict to one directory.</p>

      <h4 class="mt-3" style="font-size:1rem;color:#e5e7eb;border-bottom:1px solid #374151;padding-bottom:.35rem">Facebook (personal account)</h4>
      <details class="admin-oauth-help mb-1" style="margin:.5rem 0 1rem">
        <summary style="cursor:pointer;color:#93c5fd;font-size:.9rem">What to do in Meta for Developers</summary>
        <ol class="text-muted mt-1" style="font-size:.88rem;line-height:1.65;padding-left:1.25rem;max-width:52rem">
          <li>Open <a href="https://developers.facebook.com/" target="_blank" rel="noopener noreferrer">Meta for Developers</a> and create or select an app (type: <strong>Consumer</strong> or <strong>Business</strong>).</li>
          <li>Under <strong>App settings</strong> &rarr; <strong>Basic</strong>, note the <strong>App ID</strong> and <strong>App Secret</strong>.</li>
          <li>Add the <strong>Facebook Login</strong> product. Go to <strong>Facebook Login</strong> &rarr; <strong>Settings</strong>.</li>
          <li>Under <strong>Valid OAuth Redirect URIs</strong>, paste <strong>exactly</strong> the redirect URI shown below.</li>
          <li>Ensure <strong>Client OAuth Login</strong> and <strong>Web OAuth Login</strong> are turned on.</li>
          <li>Copy the <strong>App ID</strong> into <strong>Facebook App ID</strong> below and the <strong>App Secret</strong> into <strong>Facebook App secret</strong>.</li>
          <li>For production, submit your app for <strong>App Review</strong> with the <strong>email</strong> and <strong>public_profile</strong> permissions.</li>
        </ol>
      </details>
      <?php if ($oauthFacebookCb !== ''): ?>
      <label>Facebook redirect URI (paste into Facebook Login &quot;Valid OAuth Redirect URIs&quot;)</label>
      <input type="text" readonly class="oauth-redirect-readonly" value="<?= htmlspecialchars($oauthFacebookCb) ?>" onclick="this.select()" style="width:100%;max-width:48rem;font-family:ui-monospace,monospace;font-size:.82rem;margin-bottom:.75rem">
      <?php else: ?>
      <p class="text-muted mb-1" style="font-size:.88rem"><strong>Set Site URL</strong> in Site settings to generate the redirect URI for Facebook.</p>
      <?php endif; ?>
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:.5rem">
        <input type="checkbox" name="oauth_facebook_enabled" value="1" <?= $fEnabled ? 'checked' : '' ?> style="width:auto;margin:0">
        Enable Facebook sign-in
      </label>
      <label>Facebook App ID</label>
      <input type="text" name="oauth_facebook_client_id" value="<?= htmlspecialchars($fIdVal) ?>" placeholder="123456789012345" autocomplete="off" maxlength="512" style="max-width:48rem">
      <label>Facebook App secret</label>
      <div class="pw-wrap" style="max-width:48rem"><input type="password" name="oauth_facebook_client_secret" autocomplete="off" placeholder="<?= $fSecSet ? '•••••••• (leave blank to keep)' : '' ?>" maxlength="512"></div>
      <?php if ($fSecSet): ?><span class="text-muted" style="font-size:.85rem">Secret on file</span><?php endif; ?>
      <?php if ($fSecSet): ?>
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:.5rem">
        <input type="checkbox" name="oauth_facebook_clear_secret" value="1" style="width:auto;margin:0">
        Clear stored Facebook app secret
      </label>
      <?php endif; ?>

      <button type="submit" class="btn mt-2">Save social login settings</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'secrets-backup'): ?>
  <div class="card">
    <h3>Offline secrets backup</h3>
    <p class="text-muted mb-1">Download a single plain-text file with site-critical secrets: admin and auth keys, secret-store key, decrypted OAuth client secrets, SMTP password, Stripe and PayPal secrets from site settings, plus non-empty matching entries from <code>config.php</code> and environment variables visible to PHP.</p>
    <p class="text-muted mb-1" style="color:#fca5a5;font-size:.9rem"><strong>Risk:</strong> Anyone with this file can impersonate your services or decrypt stored data. Save it only on an encrypted drive, USB stick, or paper vault. Remove the download from Downloads and clear browser history after use.</p>
    <p class="text-muted mb-1" style="font-size:.85rem">Some values may appear in more than one section (database vs config vs env). Environment values only appear if PHP-FPM or the server passes them to this process.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="mt-2">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="download-site-secrets-backup">
      <label style="display:flex;align-items:flex-start;gap:.5rem;cursor:pointer;max-width:40rem">
        <input type="checkbox" name="confirm_secrets_backup" value="1" required style="width:auto;margin:.15rem 0 0 0;flex-shrink:0">
        <span>I understand this download contains live secrets and I will store it offline only.</span>
      </label>
      <label class="text-muted" style="font-size:.85rem;display:block;margin-top:.75rem">Confirm with your admin password</label>
      <input type="password" name="_admin_reauth_password" autocomplete="current-password" required style="max-width:18rem">
      <button type="submit" class="btn btn-outline mt-1">Download secrets backup (.txt)</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'site-archive'): ?>
  <div class="card">
    <h3>Full site backup (ZIP)</h3>
    <?php if (!class_exists(ZipArchive::class)): ?>
    <p class="text-muted mb-1" style="color:#fca5a5">The PHP <code>zip</code> extension is not loaded. Enable <code>ZipArchive</code> on the server to use this feature.</p>
    <?php else: ?>
    <p class="text-muted mb-1">Download a ZIP of your <strong>data directory</strong> (<code>lic-data</code> or your configured <code>data_dir</code>): JSON shards or SQLite DB, <code>releases/</code>, logs, blocklists, rate-limit files, file-based sessions, and everything else stored there. SQLite mode runs <code>PRAGMA wal_checkpoint(TRUNCATE)</code> first so <code>licensing.db</code> is a single consistent file when possible.</p>
    <p class="text-muted mb-1" style="font-size:.88rem">Also included: <code>schema.sql</code> from the app tree, <code>BACKUP-MANIFEST.txt</code> with restore notes. If the <code>sqlite3</code> CLI exists on the server, a <code>licensing-dump.sql</code> text dump is added. If <code>downloads_dir</code> in config is <em>outside</em> <code>data_dir</code>, that folder is added as <code>downloads-dir/</code>.</p>
    <p class="text-muted mb-1" style="color:#fca5a5;font-size:.9rem"><strong>Warning:</strong> This archive contains live user and license data and encrypted secrets. Treat it like a database dump. Store offline or encrypted. The PHP code and <code>config.php</code> are not included unless you opt in below.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="mt-2">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="download-site-full-backup">
      <label style="display:flex;align-items:flex-start;gap:.5rem;cursor:pointer;max-width:42rem">
        <input type="checkbox" name="confirm_full_site_backup" value="1" required style="width:auto;margin:.15rem 0 0 0;flex-shrink:0">
        <span>I understand this ZIP contains full site data and I will protect it accordingly.</span>
      </label>
      <label style="display:flex;align-items:flex-start;gap:.5rem;cursor:pointer;max-width:42rem;margin-top:.75rem">
        <input type="checkbox" name="include_config_php" value="1" style="width:auto;margin:.15rem 0 0 0;flex-shrink:0">
        <span>Also include <code>config.php</code> from the server (optional; makes restore easier but duplicates secrets if you already use Offline secrets backup).</span>
      </label>
      <label class="text-muted" style="font-size:.85rem;display:block;margin-top:.75rem">Confirm with your admin password</label>
      <input type="password" name="_admin_reauth_password" autocomplete="current-password" required style="max-width:18rem">
      <button type="submit" class="btn btn-outline mt-1">Download full backup (.zip)</button>
    </form>
    <?php endif; ?>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'site-access'): ?>
  <div class="card">
    <h3>Site access</h3>
    <p class="text-muted mb-1">When &quot;Require sign-in to access site&quot; is on, visitors must sign in with an <strong>admin</strong> or <strong>portal user</strong> email and password before they can view any page or use the API. Use this to lock the site while testing on hosting before go-live.</p>
    <p class="text-muted mb-1" style="font-size:.9rem">While this is on, the site is in <strong>private-beta lockdown</strong>: <code>/signup</code>, <code>/store</code>, the signup API endpoints, and OAuth first-time account creation are all blocked. Existing users can still sign in via password, OAuth, or password reset. Admins can still create users from the <strong>Users</strong> tab or the <code>admin_cli</code> tool. Refused signups are recorded in the <strong>Intrusion &gt; Security audit</strong> log as <code>auth.signup.refused_lockdown</code> and <code>auth.oauth.refused_lockdown</code>.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-site-access">
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:.75rem">
        <input type="checkbox" name="staging_gate_enabled" value="1" <?= ($store->getSiteSetting('staging_gate_enabled') === '1') ? 'checked' : '' ?> style="width:auto;margin:0">
        Require sign-in to access site
      </label>
      <?php $maintFile = ($GLOBALS['bsafe_data_dir'] ?? $dataDir ?? '') . DIRECTORY_SEPARATOR . 'maintenance.on'; $maintOn = $maintFile !== '' && is_file($maintFile); ?>
      <label style="display:flex;align-items:center;gap:.5rem;cursor:pointer;margin-top:1rem">
        <input type="checkbox" name="maintenance_mode_enabled" value="1" <?= $maintOn ? 'checked' : '' ?> style="width:auto;margin:0">
        Maintenance mode (creates <code>lic-data/maintenance.on</code>; all visitors see maintenance, no login. To resume: delete or rename that file via FTP/file manager.)
      </label>
      <label style="margin-top:1rem;display:block">Session timeout (minutes)</label>
      <input type="number" name="session_timeout_minutes" value="<?= htmlspecialchars((string)($store->getSiteSetting('session_timeout_minutes') ?: '60')) ?>" min="1" max="1440" style="max-width:8rem">
      <p class="text-muted mb-1" style="font-size:.85rem;margin-top:.25rem">Idle sessions expire after this many minutes (1&ndash;1440). Default 60.</p>
      <button type="submit" class="btn">Save</button>
    </form>
    <?php
      require_once __DIR__ . '/session_handler.php';
      $bsafeSessionCount = bsafe_session_count($store, $GLOBALS['bsafe_data_dir'] ?? $dataDir ?? '');
      $bsafeSessionTimeout = bsafe_session_timeout_minutes($store);
    ?>
    <div class="mt-2" style="margin-top:1.5rem;padding-top:1rem;border-top:1px solid rgba(255,255,255,.08)">
      <h4 style="margin:0 0 .5rem 0;font-size:1rem">Stored PHP sessions</h4>
      <p class="text-muted mb-1" style="font-size:.88rem">Every page view starts a PHP session (CSRF token, login state). Bots and crawlers create sessions too. PHP&apos;s built-in cleanup runs rarely on shared hosting, so old sessions can accumulate in the <code>sessions</code> table (SQLite mode) or as files under <code>lic-data/sessions/</code> (default JSON mode).</p>
      <p class="mb-1"><strong><?= (int) $bsafeSessionCount ?></strong> session(s) stored now. Expired means idle longer than <?= (int) $bsafeSessionTimeout ?> minutes (+ 5 minute buffer).</p>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline-block;margin-right:.5rem">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="purge-expired-sessions">
        <button type="submit" class="btn btn-outline">Purge expired sessions</button>
      </form>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline-block;margin-top:.5rem">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="purge-all-sessions">
        <label style="display:flex;align-items:flex-start;gap:.5rem;cursor:pointer;max-width:36rem;margin:.5rem 0">
          <input type="checkbox" name="confirm_purge_all_sessions" value="1" required style="width:auto;margin:.15rem 0 0 0;flex-shrink:0">
          <span>I understand this signs out every visitor and admin immediately.</span>
        </label>
        <button type="submit" class="btn btn-outline">Purge all sessions</button>
      </form>
      <p class="text-muted mb-1" style="font-size:.85rem;margin-top:.75rem">Automatic cleanup now runs about every 10 minutes on normal traffic. Fresh deploys using <code>prepare-lic-data-clean</code> start with zero sessions.</p>
    </div>
    <div class="mt-2" style="margin-top:1.5rem;padding-top:1rem;border-top:1px solid rgba(255,255,255,.08)">
      <h4 style="margin:0 0 .5rem 0;font-size:1rem">Emergency admin password reset (FTP)</h4>
      <p class="text-muted mb-1" style="font-size:.88rem">If you are locked out and cannot run <code>php admin.php create-admin</code> on the server, upload a one-shot reset file (same idea as <code>maintenance.on</code>):</p>
      <ol class="text-muted mb-1" style="font-size:.88rem;margin:.5rem 0 0 1.1rem;padding:0">
        <li>Create <code>admin-password-reset.on</code> in <code>lic-data/</code> with:<br><code style="white-space:pre;display:block;margin:.35rem 0;padding:.5rem;background:rgba(0,0,0,.25);border-radius:4px">email=admin@bsafesoft.com
password=YourNewPassword123!
clear_mfa=1</code></li>
        <li>Upload via FTP or file manager (keep <code>lic-data</code> outside the web root if possible).</li>
        <li>Visit <strong>/recovery/admin-password</strong> once (or <code>/login</code>). The reset file is deleted automatically.</li>
        <li>Sign in with that password. MFA is cleared when <code>clear_mfa=1</code>.</li>
      </ol>
      <p class="text-muted mb-1" style="font-size:.85rem;margin-top:.5rem">A sample template ships as <code>admin-password-reset.on.sample</code> in fresh installs. Works even when <code>maintenance.on</code> is present.</p>
    </div>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'maintenance-alert'): ?>
  <div class="card">
    <h3>Post maintenance alert</h3>
    <p class="text-muted mb-1">Create a site-wide alert shown to all logged-in users. Use for planned maintenance, incidents, or important notices.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="post-maintenance-alert">
      <label>Title</label>
      <input type="text" name="alert_title" required placeholder="Site maintenance tonight" maxlength="200">
      <label>Message</label>
      <textarea name="alert_message" rows="2" placeholder="Brief description" maxlength="2000"></textarea>
      <label>Severity</label>
      <select name="alert_severity">
        <option value="info">Info</option>
        <option value="warning" selected>Warning</option>
        <option value="error">Error</option>
        <option value="critical">Critical</option>
      </select>
      <label>Expires (optional, ISO date e.g. 2025-03-01T06:00:00Z)</label>
      <input type="text" name="alert_expires" placeholder="2025-03-01T06:00:00Z">
      <button type="submit" class="btn">Post alert</button>
    </form>
  </div>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'email'): ?>
  <?php
  $smtpHost = $store->getSiteSetting('smtp_host') ?: ($cfg['smtp_host'] ?? '');
  $smtpPort = $store->getSiteSetting('smtp_port') ?: ($cfg['smtp_port'] ?? '587');
  $smtpEncryption = $store->getSiteSetting('smtp_encryption') ?: ($cfg['smtp_encryption'] ?? 'starttls');
  if (!in_array($smtpEncryption, ['starttls', 'ssl', 'none'], true)) $smtpEncryption = 'starttls';
  $smtpUser = $store->getSiteSetting('smtp_user') ?: ($cfg['smtp_user'] ?? '');
  $smtpFrom = $store->getSiteSetting('smtp_from') ?: ($cfg['smtp_from'] ?? '');
  $smtpPassSet = ($store->getSiteSetting('smtp_pass') ?: ($cfg['smtp_pass'] ?? '')) !== '';
  $etRaw = $store->getSiteSetting('email_templates') ?: '';
  $emailTemplates = [];
  if ($etRaw !== '') {
      $decoded = json_decode($etRaw, true);
      if (is_array($decoded)) $emailTemplates = $decoded;
  }
  if (empty($emailTemplates) && !empty($cfg['email_templates'])) {
      $emailTemplates = $cfg['email_templates'];
  }
  $logNotifyEmails = $store->getSiteSetting('log_notify_emails') ?: '';
  $logNotifyAttacks = $store->getSiteSetting('log_notify_attacks_per_hour') ?: '50';
  $logNotifyErrors = $store->getSiteSetting('log_notify_errors_per_hour') ?: '10';
  ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'smtp'): ?>
  <div class="card">
    <h3>SMTP / email</h3>
    <p class="text-muted mb-1">Configure SMTP for MFA codes, signup verification, password reset, and support messages. <strong>Click Save SMTP</strong> to store settings. Signup uses the saved database values, not the form. If test email works but signup fails, you may not have saved. For Gmail: use an App Password (not your regular password) if 2-Step Verification is enabled. Create one at <a href="https://myaccount.google.com/apppasswords" target="_blank" rel="noopener">myaccount.google.com/apppasswords</a>. Use &quot;Test email to&quot; with a different address than From (many providers filter self-sent emails).</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" id="smtp-form">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-smtp">
      <div class="row">
        <div><label>SMTP host</label><input type="text" name="smtp_host" value="<?= htmlspecialchars($smtpHost) ?>" placeholder="smtp.example.com"></div>
        <div><label>Port</label><input type="number" name="smtp_port" value="<?= htmlspecialchars((string) $smtpPort) ?>" placeholder="587" min="1" max="65535" title="587=STARTTLS, 465=SSL/TLS, 25/2525=STARTTLS"></div>
        <div><label>Encryption</label><select name="smtp_encryption">
          <option value="starttls"<?= $smtpEncryption === 'starttls' ? ' selected' : '' ?>>STARTTLS (port 587, 25, 2525)</option>
          <option value="ssl"<?= $smtpEncryption === 'ssl' ? ' selected' : '' ?>>SSL/TLS (port 465)</option>
          <option value="none"<?= $smtpEncryption === 'none' ? ' selected' : '' ?>>None (dev only)</option>
        </select></div>
      </div>
      <div class="row">
        <div><label>Username</label><input type="text" name="smtp_user" value="<?= htmlspecialchars($smtpUser) ?>"></div>
        <div><label>Password</label><div class="pw-wrap"><input type="password" name="smtp_pass" value="" placeholder="<?= $smtpPassSet ? '••••••••' : '' ?>" autocomplete="new-password"></div></div>
      </div>
      <label>From address</label>
      <input type="email" name="smtp_from" value="<?= htmlspecialchars($smtpFrom) ?>" placeholder="noreply@example.com">
      <label class="mt-1">Test email to <span style="color:#f87171">(required for Send test email)</span></label>
      <input type="email" name="smtp_test_to" id="smtp_test_to" value="" placeholder="e.g. your.personal@email.com">
      <p class="text-muted mb-1" style="font-size:.85rem">Enter a different address than From. Many providers filter or block self-sent emails. Use your personal email for testing.</p>
      <div class="row" style="margin-top:.75rem;gap:.5rem">
        <button type="submit" class="btn">Save SMTP</button>
        <button type="button" class="btn" id="smtp-test-btn" style="background:#374151">Test connection</button>
        <button type="button" class="btn" id="smtp-send-test-btn" style="background:#374151">Send test email</button>
      </div>
      <div id="smtp-test-result" class="mt-1" style="display:none;padding:.5rem;border-radius:.4rem"></div>
    </form>
    <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
    (function(){
      var base = <?= json_encode($basePath ?? '') ?>;
      var form = document.getElementById('smtp-form');
      var btn = document.getElementById('smtp-test-btn');
      var sendBtn = document.getElementById('smtp-send-test-btn');
      var resultEl = document.getElementById('smtp-test-result');
      if (!form || !btn || !resultEl) return;
      function runTest(action, label) {
        var fd = new FormData(form);
        resultEl.style.display = 'block';
        resultEl.textContent = label + '...';
        resultEl.style.background = '#374151';
        resultEl.style.color = '#e5e7eb';
        btn.disabled = true;
        if (sendBtn) sendBtn.disabled = true;
        var endpoint = action === 'send-test-email' ? '/api/admin/email/send-test-email' : '/api/admin/email/test-smtp';
        var url = (base || '') + endpoint;
        fetch(url, { method: 'POST', body: fd, credentials: 'same-origin' })
          .then(function(r){
            var ct = (r.headers.get('content-type') || '').toLowerCase();
            if (ct.indexOf('application/json') === -1) {
              return r.text().then(function(t){
                if (r.redirected || t.indexOf('<!') === 0) {
                  return { ok: false, message: 'Session expired or page redirected. Please refresh the page and try again.' };
                }
                console.error('SMTP test: unexpected response (HTTP ' + r.status + '):', t.substring(0, 300));
                return { ok: false, message: 'Unexpected server response (HTTP ' + r.status + '). Please refresh and try again.' };
              });
            }
            if (!r.ok) {
              return r.json().catch(function(){ return { ok: false, message: 'Server error (HTTP ' + r.status + ').' }; });
            }
            return r.json();
          })
          .then(function(d){
            resultEl.style.background = d.ok ? '#065f46' : '#7f1d1d';
            resultEl.style.color = '#f3f4f6';
            resultEl.textContent = d.message || (d.ok ? 'Success' : 'Failed');
            if (window.bsafeToast) window.bsafeToast(d.message || (d.ok ? 'Success' : 'Failed'), d.ok ? 'success' : 'error');
          })
          .catch(function(e){
            console.error('SMTP test fetch error:', e);
            resultEl.style.background = '#7f1d1d';
            resultEl.style.color = '#f3f4f6';
            resultEl.textContent = 'Request failed: ' + (e.message || 'network error');
            if (window.bsafeToast) window.bsafeToast('Request failed: ' + (e.message || 'network error'), 'error');
          })
          .finally(function(){ btn.disabled = false; if (sendBtn) sendBtn.disabled = false; });
      }
      btn.addEventListener('click', function(){ runTest('test-smtp', 'Testing'); });
      if (sendBtn) sendBtn.addEventListener('click', function(){
        var testTo = document.getElementById('smtp_test_to');
        if (!testTo || !/^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(String(testTo.value || '').trim())) {
          resultEl.style.display = 'block';
          resultEl.style.background = '#7f1d1d';
          resultEl.style.color = '#f3f4f6';
          resultEl.textContent = 'Enter a valid email in "Test email to" first. Use a different address than From.';
          if (window.bsafeToast) window.bsafeToast('Enter a valid email in "Test email to" first. Use a different address than From.', 'error');
          return;
        }
        runTest('send-test-email', 'Sending');
      });
    })();
    </script>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'templates'): ?>
  <div class="card">
    <h3>Email templates</h3>
    <p class="text-muted mb-1">Subject and body for MFA, signup, and password reset. Placeholders: <code>{code}</code>, <code>{site_name}</code>. Leave blank for defaults.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-email-templates">
      <h4 class="mt-1">Signup verification</h4>
      <label>Subject</label><input type="text" name="et_signup_subject" value="<?= htmlspecialchars($emailTemplates['signup']['subject'] ?? '') ?>" placeholder="Verify your email">
      <label>Body (plain text)</label><textarea name="et_signup_body" rows="2" placeholder="Your code: {code}. Expires in 10 min."><?= htmlspecialchars($emailTemplates['signup']['body_text'] ?? '') ?></textarea>
      <h4 class="mt-1">Login MFA</h4>
      <label>Subject</label><input type="text" name="et_mfa_subject" value="<?= htmlspecialchars($emailTemplates['login_mfa']['subject'] ?? '') ?>" placeholder="Login verification code">
      <label>Body (plain text)</label><textarea name="et_mfa_body" rows="2" placeholder="Your code: {code}. Expires in 10 min."><?= htmlspecialchars($emailTemplates['login_mfa']['body_text'] ?? '') ?></textarea>
      <h4 class="mt-1">Password reset</h4>
      <label>Subject</label><input type="text" name="et_reset_subject" value="<?= htmlspecialchars($emailTemplates['password_reset']['subject'] ?? '') ?>" placeholder="Password reset code">
      <label>Body (plain text)</label><textarea name="et_reset_body" rows="2" placeholder="Your code: {code}. Expires in 10 min."><?= htmlspecialchars($emailTemplates['password_reset']['body_text'] ?? '') ?></textarea>
      <button type="submit" class="btn">Save templates</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'alerts'): ?>
  <div class="card">
    <h3>Email alerts</h3>
    <p class="text-muted mb-1">Get notified when attacks or errors exceed thresholds (counts use hourly rollups from the activity log; run cron at least hourly). Set up a cron job to call <code>/api/cron/activity-alerts?token=YOUR_ADMIN_SECRET</code> every hour. Use <code>admin_secret</code> from Admin &gt; Site or <code>BSAFE_CRON_TOKEN</code> env as the token. Comma-separated email addresses.</p>
    <p class="text-muted mb-1" style="margin-top:.5rem">License expiry emails: call <code>/api/cron/license-expiry?token=YOUR_ADMIN_SECRET</code> daily. Sends reminders 7 days, 3 days, and 1 day before expiry, then an expired notice. Requires SMTP configured.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-log-settings">
      <label>Notify emails (comma-separated)</label>
      <input type="text" name="log_notify_emails" value="<?= htmlspecialchars($logNotifyEmails) ?>" placeholder="admin@example.com">
      <div class="row mt-1">
        <div><label>Alert when attacks per hour exceed</label><input type="number" name="log_notify_attacks" value="<?= htmlspecialchars((string) $logNotifyAttacks) ?>" min="1" max="10000" placeholder="50"></div>
        <div><label>Alert when errors per hour exceed</label><input type="number" name="log_notify_errors" value="<?= htmlspecialchars((string) $logNotifyErrors) ?>" min="1" max="1000" placeholder="10"></div>
      </div>
      <button type="submit" class="btn">Save alert settings</button>
    </form>
  </div>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'logs'): ?>
  <?php
  $oopsDumpPath = $dataDir . DIRECTORY_SEPARATOR . 'oops-dump.log';
  $oopsDumpLines = [];
  $oopsDumpSize = 0;
  if (is_file($oopsDumpPath) && is_readable($oopsDumpPath)) {
      $oopsDumpSize = filesize($oopsDumpPath);
      $raw = @file_get_contents($oopsDumpPath, false, null, max(0, $oopsDumpSize - 65536));
      if ($raw !== false) {
          $oopsDumpLines = array_slice(array_filter(explode("\n", $raw)), -100);
      }
  }
  $appErrorsPath = $dataDir . DIRECTORY_SEPARATOR . 'app-errors.log';
  $appErrorsLines = [];
  if (is_file($appErrorsPath) && is_readable($appErrorsPath)) {
      $size = filesize($appErrorsPath);
      $raw = @file_get_contents($appErrorsPath, false, null, max(0, $size - 65536));
      if ($raw !== false) {
          $appErrorsLines = array_slice(array_filter(explode("\n", $raw)), -100);
      }
  }
  $activityHours = min(168, max(1, (int)($_GET['activity_hours'] ?? 24)));
  $rawEventType = trim((string) ($_GET['activity_type'] ?? ''));
  $activityEventType = in_array($rawEventType, ['attack', 'download', 'error', 'account_created', 'account_deleted'], true) ? $rawEventType : '';
  $activityQ = substr(trim((string) ($_GET['activity_q'] ?? '')), 0, 200);
  $activityOffset = max(0, (int)($_GET['activity_offset'] ?? 0));
  $activityLimit = 50;
  $activityOpts = ['limit' => $activityLimit, 'offset' => $activityOffset];
  if ($activityEventType !== '') $activityOpts['eventType'] = $activityEventType;
  if ($activityQ !== '') $activityOpts['q'] = $activityQ;
  $activityResult = $store->listActivityLog($activityOpts);
  $activityRows = $activityResult['rows'] ?? [];
  $activityTotal = $activityResult['total'] ?? 0;
  $activitySummary = $store->getActivitySummary($activityHours);
  $activityChart = $store->getActivitySummaryByPeriod($activityHours);
  ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'summary'): ?>
  <?php
  $cronS = $adminCronStatus ?? [];
  $cronLabels = [
      'last_cron_activity_alerts' => 'Activity alert cron (/api/cron/activity-alerts)',
      'last_cron_license_expiry' => 'License expiry cron (/api/cron/license-expiry)',
      'last_cron_refresh_rates' => 'Locale rates cron (/api/cron/refresh-rates)',
  ];
  ?>
  <div class="card admin-card-cron">
    <h3>Scheduled jobs (last run)</h3>
    <p class="text-muted mb-1">Values come from site settings updated when each endpoint succeeds. If empty, the job has not run yet or failed before writing.</p>
    <table class="admin-data-table admin-table-zebra">
      <tbody>
      <?php foreach ($cronLabels as $ck => $label):
          $v = trim((string) ($cronS[$ck] ?? ''));
      ?>
      <tr><th scope="row" style="text-align:left;width:40%"><?= htmlspecialchars($label) ?></th><td><?php if ($v !== ''): ?><code style="word-break:break-all"><?= htmlspecialchars($v) ?></code><?php else: ?><span class="text-muted">Never recorded</span><?php endif; ?></td></tr>
      <?php endforeach; ?>
      </tbody>
    </table>
  </div>
  <div class="card">
    <h3>Export and retention</h3>
    <p class="text-muted mb-1">Download CSV snapshots (up to 10,000 rows). Purge removes <strong>activity log</strong> rows and <strong>auth/attack audit</strong> rows older than the cutoff; other audit types (e.g. license changes) are kept.</p>
    <div class="row" style="flex-wrap:wrap;gap:1rem;align-items:flex-end">
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="export-activity-csv">
        <button type="submit" class="btn btn-outline">Export activity log (CSV)</button>
      </form>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="export-security-audit-csv">
        <button type="submit" class="btn btn-outline">Export security audit (CSV)</button>
      </form>
    </div>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="mt-2" style="max-width:28rem" onsubmit="var c=document.getElementById('purge-confirm'); if(!c||!c.checked){ window.alert('Check the box to confirm permanent deletion.'); return false;} return true;">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="purge-old-logs">
      <div class="row" style="flex-wrap:wrap;gap:.75rem;align-items:center">
        <div><label>Purge older than (days)</label><input type="number" name="purge_days" value="90" min="1" max="3650" style="max-width:6rem"></div>
        <div><label class="agreement-label" style="display:flex;align-items:center;gap:.35rem;margin:0"><input type="checkbox" name="purge_confirm" id="purge-confirm" value="1"> I understand this permanently deletes old rows</label></div>
        <div><button type="submit" class="btn btn-outline" style="border-color:#dc2626;color:#fca5a5">Purge old logs</button></div>
      </div>
    </form>
  </div>
  <div class="card">
    <h3>Activity summary</h3>
    <p class="text-muted mb-1">Click a count to filter the event log. Totals are <strong>attacks</strong>, <strong>downloads</strong>, and <strong>errors</strong> recorded in the activity log for the last <?= (int)$activityHours ?> hours. <strong>All</strong> is the sum of those three. Auth rejections and some probes are listed under Intrusion &gt; Security audit instead.</p>
    <div class="activity-summary-cards" style="display:flex;flex-wrap:wrap;gap:.75rem;margin-bottom:.75rem">
      <?php
      $reqCount = (int)($activitySummary['requests'] ?? 0);
      $atkCount = (int)($activitySummary['attacks'] ?? 0);
      $dlCount = (int)($activitySummary['downloads'] ?? 0);
      $errCount = (int)($activitySummary['errors'] ?? 0);
      $totalCount = $reqCount + $atkCount + $dlCount + $errCount;
      ?>
      <a href="<?= $adminBaseUrl ?>/logs?activity_hours=<?= (int)$activityHours ?>&activity_type=&activity_q=<?= urlencode($activityQ ?? '') ?>" class="activity-summary-card<?= ($activityEventType ?? '') === '' ? ' active' : '' ?>" style="display:flex;flex-direction:column;align-items:center;min-width:5rem;padding:.75rem 1rem;background:#1f2937;border:1px solid #374151;border-radius:.5rem;text-decoration:none;color:#d1d5db;font-size:.85rem">
        <span style="font-size:.75rem;color:#9ca3af">All</span>
        <span style="font-size:1.25rem;font-weight:600"><?= $totalCount ?></span>
      </a>
      <a href="<?= $adminBaseUrl ?>/logs?activity_hours=<?= (int)$activityHours ?>&activity_type=attack&activity_q=<?= urlencode($activityQ ?? '') ?>" class="activity-summary-card activity-summary-attack<?= ($activityEventType ?? '') === 'attack' ? ' active' : '' ?>" style="display:flex;flex-direction:column;align-items:center;min-width:5rem;padding:.75rem 1rem;background:#1f2937;border:1px solid #374151;border-radius:.5rem;text-decoration:none;color:#d1d5db;font-size:.85rem">
        <span style="font-size:.75rem;color:#9ca3af">Attacks</span>
        <span style="font-size:1.25rem;font-weight:600;color:#fca5a5"><?= $atkCount ?></span>
      </a>
      <a href="<?= $adminBaseUrl ?>/logs?activity_hours=<?= (int)$activityHours ?>&activity_type=download&activity_q=<?= urlencode($activityQ ?? '') ?>" class="activity-summary-card activity-summary-download<?= ($activityEventType ?? '') === 'download' ? ' active' : '' ?>" style="display:flex;flex-direction:column;align-items:center;min-width:5rem;padding:.75rem 1rem;background:#1f2937;border:1px solid #374151;border-radius:.5rem;text-decoration:none;color:#d1d5db;font-size:.85rem">
        <span style="font-size:.75rem;color:#9ca3af">Downloads</span>
        <span style="font-size:1.25rem;font-weight:600;color:#86efac"><?= $dlCount ?></span>
      </a>
      <a href="<?= $adminBaseUrl ?>/logs?activity_hours=<?= (int)$activityHours ?>&activity_type=error&activity_q=<?= urlencode($activityQ ?? '') ?>" class="activity-summary-card activity-summary-error<?= ($activityEventType ?? '') === 'error' ? ' active' : '' ?>" style="display:flex;flex-direction:column;align-items:center;min-width:5rem;padding:.75rem 1rem;background:#1f2937;border:1px solid #374151;border-radius:.5rem;text-decoration:none;color:#d1d5db;font-size:.85rem">
        <span style="font-size:.75rem;color:#9ca3af">Errors</span>
        <span style="font-size:1.25rem;font-weight:600;color:#fcd34d"><?= $errCount ?></span>
      </a>
    </div>
    <div class="logs-card-actions mt-1">
      <a href="<?= $adminBaseUrl ?>/logs?activity_hours=24" class="btn btn-outline btn-sm">24h</a>
      <a href="<?= $adminBaseUrl ?>/logs?activity_hours=72" class="btn btn-outline btn-sm">3 days</a>
      <a href="<?= $adminBaseUrl ?>/logs?activity_hours=168" class="btn btn-outline btn-sm">7 days</a>
    </div>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'event-log'): ?>
  <div class="card">
    <h3>Event log</h3>
    <p class="text-muted mb-1">Search and filter. Delete to remove events. Manage blocks in Intrusion.</p>
    <form method="get" action="<?= htmlspecialchars($adminBaseUrl) ?>/logs" style="display:flex;flex-wrap:wrap;gap:.5rem;align-items:flex-end;margin-bottom:.75rem">
      <input type="hidden" name="sub" value="event-log">
      <input type="hidden" name="activity_hours" value="<?= (int)$activityHours ?>">
      <div><label>Search (IP, path, keyword)</label><input name="activity_q" value="<?= htmlspecialchars($activityQ) ?>" placeholder="e.g. 192.168"></div>
      <div><label>Type</label><select name="activity_type"><option value="">All</option><option value="download" <?= $activityEventType === 'download' ? 'selected' : '' ?>>Downloads</option><option value="attack" <?= $activityEventType === 'attack' ? 'selected' : '' ?>>Attacks</option><option value="error" <?= $activityEventType === 'error' ? 'selected' : '' ?>>Errors</option><option value="account_created" <?= $activityEventType === 'account_created' ? 'selected' : '' ?>>Account created</option><option value="account_deleted" <?= $activityEventType === 'account_deleted' ? 'selected' : '' ?>>Account deleted</option></select></div>
      <button type="submit" class="btn">Search</button>
      <a href="<?= $adminBaseUrl ?>/logs?sub=event-log&amp;activity_hours=<?= (int)$activityHours ?>" class="btn btn-outline">Clear</a>
    </form>
    <?php
    if (!function_exists('admin_format_detail_human')) {
      function admin_format_detail_human(string $detail): string {
        $d = json_decode($detail ?: '{}', true);
        if (!is_array($d)) return $detail ?: '-';
        $parts = [];
        if (!empty($d['status'])) $parts[] = 'HTTP ' . $d['status'];
        if (!empty($d['reason'])) $parts[] = str_replace('_', ' ', (string)$d['reason']);
        if (!empty($d['unauthenticated'])) $parts[] = '(unauthenticated)';
        if (!empty($d['email'])) $parts[] = (string)$d['email'];
        if (!empty($d['userId']) && empty($d['email'])) $parts[] = 'user: ' . substr((string)$d['userId'], 0, 12) . '...';
        if (!empty($d['source'])) $parts[] = '(' . (string)$d['source'] . ')';
        if (!empty($d['error'])) $parts[] = substr((string)$d['error'], 0, 60);
        return $parts ? implode(' ', $parts) : (count($d) ? json_encode($d) : '-');
      }
    }
    ?>
    <table class="activity-table">
      <thead><tr><th>Time</th><th>Type</th><th>IP</th><th>Path</th><th>Detail</th><th>Actions</th></tr></thead>
      <tbody>
      <?php foreach ($activityRows as $e): ?>
      <tr data-activity-id="<?= (int)($e['id'] ?? 0) ?>">
        <td class="activity-time-cell" style="white-space:nowrap;font-size:.85rem" data-created-at="<?= htmlspecialchars((string) ($e['createdAt'] ?? '')) ?>"><?= htmlspecialchars((string) ($e['createdAt'] ?? '')) ?></td>
        <td><?php
          $t = $e['eventType'] ?? '';
          if ($t === 'attack') echo '<span class="activity-badge activity-badge-attack">Attack</span>';
          elseif ($t === 'error') echo '<span class="activity-badge activity-badge-error">Error</span>';
          elseif ($t === 'account_created') echo '<span class="activity-badge activity-badge-download">Account created</span>';
          elseif ($t === 'account_deleted') echo '<span class="activity-badge activity-badge-attack">Account deleted</span>';
          else echo '<span class="activity-badge activity-badge-download">Download</span>';
        ?></td>
        <td><code><?= htmlspecialchars((string) ($e['ip'] ?? '')) ?></code></td>
        <td><code style="font-size:.8rem;word-break:break-all;max-width:200px;display:inline-block"><?= htmlspecialchars(substr((string) ($e['path'] ?? ''), 0, 100)) ?></code></td>
        <td class="activity-detail-cell" style="font-size:.8rem;max-width:220px;word-break:break-word"><?= htmlspecialchars((string) admin_format_detail_human($e['detail'] ?? '{}')) ?></td>
        <td><button type="button" class="btn btn-outline btn-sm activity-delete-php" data-id="<?= (int)($e['id'] ?? 0) ?>">Delete</button></td>
      </tr>
      <?php endforeach; ?>
      <?php if (empty($activityRows)): ?>
      <tr><td colspan="6" class="text-muted">No events match your filters.</td></tr>
      <?php endif; ?>
      </tbody>
    </table>
    <?php if ($activityTotal > $activityLimit): ?>
    <div class="logs-card-actions mt-1">
      <span>Showing <?= $activityOffset + 1 ?>-<?= min($activityOffset + $activityLimit, $activityTotal) ?> of <?= $activityTotal ?></span>
      <?php if ($activityOffset > 0): ?><a href="<?= $adminBaseUrl ?>/logs?sub=event-log&amp;activity_hours=<?= (int)$activityHours ?>&amp;activity_type=<?= urlencode($activityEventType ?? '') ?>&amp;activity_q=<?= urlencode($activityQ ?? '') ?>&amp;activity_offset=<?= max(0, $activityOffset - $activityLimit) ?>" class="btn btn-outline btn-sm">Previous</a><?php endif; ?>
      <?php if ($activityOffset + $activityLimit < $activityTotal): ?><a href="<?= $adminBaseUrl ?>/logs?sub=event-log&amp;activity_hours=<?= (int)$activityHours ?>&amp;activity_type=<?= urlencode($activityEventType ?? '') ?>&amp;activity_q=<?= urlencode($activityQ ?? '') ?>&amp;activity_offset=<?= $activityOffset + $activityLimit ?>" class="btn btn-outline btn-sm">Next</a><?php endif; ?>
    </div>
    <?php endif; ?>
    <div class="logs-card-actions mt-1">
      <button type="button" id="activityResetSummaryBtn" class="btn btn-outline btn-sm">Reset counters</button>
      <button type="button" id="activityClearAllBtn" class="btn btn-outline btn-sm">Clear all events</button>
      <span class="text-muted" style="font-size:.85rem">Reset counters zeros summary for this period. Clear all removes every event.</span>
    </div>
    <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
    (function(){
      var base=<?= json_encode($basePath ?? '') ?>;
      function adminErr(r,d){var m=(d&&d.error)||'Failed.';if(r&&r.status===403)m='Session expired or invalid. Please refresh the page and try again.';else if(r&&r.status===401)m='Please sign in again.';if(window.bsafeToast)window.bsafeToast(m,'error');else alert(m);}
      function adminCsrf(){var c=document.querySelector('meta[name="csrf-token"]');if(!c||!c.content){var msg='Security token missing. Please refresh the page and try again.';if(window.bsafeToast)window.bsafeToast(msg,'error');else alert(msg);return null;}return c.content;}
      document.querySelectorAll('.activity-delete-php').forEach(function(btn){
        btn.onclick=function(){
          var id=this.getAttribute('data-id');
          if(!id||!confirm('Delete this event? This cannot be undone.')) return;
          var url=(base||'')+'/api/admin/activity/'+id;
          fetch(url,{method:'DELETE',credentials:'same-origin'})
            .then(function(r){return r.json().then(function(d){return{r:r,d:d};});})
            .then(function(x){if(x.d.error){adminErr(x.r,x.d);}else{location.reload();}})
            .catch(function(){if(window.bsafeToast)window.bsafeToast('Delete failed.','error');else alert('Delete failed.');});
        };
      });
      var resetBtn=document.getElementById('activityResetSummaryBtn');
      if(resetBtn){
        resetBtn.onclick=function(){
          if(!confirm('Reset summary counters for the last <?= (int)$activityHours ?> hours? Counts will show 0 until new events are logged.')) return;
          var tok=adminCsrf();if(!tok)return;
          var h={'Content-Type':'application/json','X-CSRF-Token':tok};
          fetch((base||'')+'/api/admin/activity/reset-summary',{method:'POST',credentials:'same-origin',headers:h,body:JSON.stringify({hoursBack:<?= (int)$activityHours ?>})})
            .then(function(r){return r.json().then(function(d){return{r:r,d:d};});})
            .then(function(x){if(x.d.error){adminErr(x.r,x.d);}else{location.reload();}})
            .catch(function(){if(window.bsafeToast)window.bsafeToast('Reset failed.','error');else alert('Reset failed.');});
        };
      }
      var clearAllBtn=document.getElementById('activityClearAllBtn');
      if(clearAllBtn){
        clearAllBtn.onclick=function(){
          if(!confirm('Delete ALL activity events? This cannot be undone. Counters will reset.')) return;
          var tok=adminCsrf();if(!tok)return;
          var h={'X-CSRF-Token':tok};
          fetch((base||'')+'/api/admin/activity/clear-all',{method:'POST',credentials:'same-origin',headers:h})
            .then(function(r){return r.json().then(function(d){return{r:r,d:d};});})
            .then(function(x){if(x.d.error){adminErr(x.r,x.d);}else{location.reload();}})
            .catch(function(){if(window.bsafeToast)window.bsafeToast('Clear failed.','error');else alert('Clear failed.');});
        };
      }
    })();
    </script>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'oops-dump'): ?>
  <div class="card">
    <h3>Oops dump (uncaught errors)</h3>
    <p class="text-muted mb-1">Uncaught exceptions and fatal errors. Written to <code>lic-data/oops-dump.log</code>. Last 100 lines below. For caught errors (e.g. signup, email), see Application errors.</p>
    <div class="logs-card-actions">
      <a href="<?= $adminBaseUrl ?>/logs?sub=oops-dump&amp;action=download-oops-dump" class="btn btn-outline btn-sm">Download full log</a>
      <button type="button" id="clearOopsBtn" class="btn btn-outline btn-sm">Clear oops dump</button>
    </div>
    <div class="logs-log-box">
      <?php if (!empty($oopsDumpLines)): ?>
      <pre style="margin:0;white-space:pre-wrap;word-break:break-all"><?= htmlspecialchars(implode("\n", $oopsDumpLines)) ?></pre>
      <?php else: ?>
      <p class="text-muted" style="margin:0">No oops dump yet. Uncaught exceptions and fatal errors are logged here.</p>
      <?php endif; ?>
    </div>
    <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
    (function(){
      var base=<?= json_encode($basePath ?? '') ?>;
      function adminErr(r,d){var m=(d&&d.error)||'Failed.';if(r&&r.status===403)m='Session expired or invalid. Please refresh the page and try again.';else if(r&&r.status===401)m='Please sign in again.';if(window.bsafeToast)window.bsafeToast(m,'error');else alert(m);}
      function adminCsrf(){var c=document.querySelector('meta[name="csrf-token"]');if(!c||!c.content){var msg='Security token missing. Please refresh the page and try again.';if(window.bsafeToast)window.bsafeToast(msg,'error');else alert(msg);return null;}return c.content;}
      var btn=document.getElementById('clearOopsBtn');
      if(btn){ btn.onclick=function(){ if(!confirm('Clear oops-dump.log? This cannot be undone.')) return; var tok=adminCsrf();if(!tok)return; fetch((base||'')+'/api/admin/logs/clear-oops',{method:'POST',credentials:'same-origin',headers:{'X-CSRF-Token':tok}}).then(function(r){return r.json().then(function(d){return{r:r,d:d};});}).then(function(x){if(x.d.error){adminErr(x.r,x.d);}else{location.reload();}}).catch(function(){if(window.bsafeToast)window.bsafeToast('Clear failed.','error');else alert('Clear failed.');}); }; }
    })();
    </script>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'app-errors'): ?>
  <div class="card">
    <h3>Application errors</h3>
    <p class="text-muted mb-1">Caught errors (signup, email send, etc.). Written to <code>lic-data/app-errors.log</code>. Last 100 lines below. PHP error log: check Apache <code>error_log</code>, <code>phpinfo()</code>, or your host's log path.</p>
    <div class="logs-card-actions">
      <a href="<?= $adminBaseUrl ?>/logs?sub=app-errors&amp;action=download-app-errors" class="btn btn-outline btn-sm">Download app-errors.log</a>
      <button type="button" id="clearAppErrorsBtn" class="btn btn-outline btn-sm">Clear app errors</button>
    </div>
    <div class="logs-log-box">
      <?php if (!empty($appErrorsLines)): ?>
      <pre style="margin:0;white-space:pre-wrap;word-break:break-all"><?= htmlspecialchars(implode("\n", $appErrorsLines)) ?></pre>
      <?php else: ?>
      <p class="text-muted" style="margin:0">No application errors yet. Signup failures and other caught errors appear here.</p>
      <?php endif; ?>
    </div>
    <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
    (function(){
      var base=<?= json_encode($basePath ?? '') ?>;
      function adminErr(r,d){var m=(d&&d.error)||'Failed.';if(r&&r.status===403)m='Session expired or invalid. Please refresh the page and try again.';else if(r&&r.status===401)m='Please sign in again.';if(window.bsafeToast)window.bsafeToast(m,'error');else alert(m);}
      function adminCsrf(){var c=document.querySelector('meta[name="csrf-token"]');if(!c||!c.content){var msg='Security token missing. Please refresh the page and try again.';if(window.bsafeToast)window.bsafeToast(msg,'error');else alert(msg);return null;}return c.content;}
      var btn=document.getElementById('clearAppErrorsBtn');
      if(btn){ btn.onclick=function(){ if(!confirm('Clear app-errors.log? This cannot be undone.')) return; var tok=adminCsrf();if(!tok)return; fetch((base||'')+'/api/admin/logs/clear-app-errors',{method:'POST',credentials:'same-origin',headers:{'X-CSRF-Token':tok}}).then(function(r){return r.json().then(function(d){return{r:r,d:d};});}).then(function(x){if(x.d.error){adminErr(x.r,x.d);}else{location.reload();}}).catch(function(){if(window.bsafeToast)window.bsafeToast('Clear failed.','error');else alert('Clear failed.');}); }; }
    })();
    </script>
  </div>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'intrusion'): ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'auth-log'): ?>
  <div class="card">
    <h3>Security audit log</h3>
    <p class="text-muted mb-1">Recent <code>auth.*</code> and <code>attack.*</code> audit events (logins, rejects, admin route probes, unsafe URLs, etc.). The <strong>Activity</strong> event log under Logs shows attacks, downloads, and errors with IP and path. Click a row for full JSON or save as .md.</p>
    <?php $authLog = $authLog ?? []; ?>
    <?php if (empty($authLog)): ?>
    <p class="text-muted">No auth log entries yet.</p>
    <?php else: ?>
    <div class="overflow-auto">
    <table id="auth-log-table">
      <thead><tr><th>Time</th><th>Event</th><th>Email</th><th>IP</th></tr></thead>
      <tbody>
      <?php foreach ($authLog as $e):
        $timeFmt = !empty($e['createdAt']) ? gmdate('Y-m-d H:i:s', strtotime($e['createdAt'])) . ' UTC' : '';
        $eventJson = htmlspecialchars(json_encode($e, JSON_HEX_TAG | JSON_HEX_AMP | JSON_HEX_APOS | JSON_HEX_QUOT), ENT_QUOTES, 'UTF-8');
      ?>
      <tr class="auth-log-row" data-event="<?= $eventJson ?>" role="button" tabindex="0" title="Click for full details">
        <td><?= htmlspecialchars($timeFmt) ?></td>
        <td><?= htmlspecialchars($e['eventType'] ?? '') ?></td>
        <td><?= htmlspecialchars($e['email'] ?? '') ?></td>
        <td><?= htmlspecialchars($e['ip'] ?? '') ?></td>
      </tr>
      <?php endforeach; ?>
      </tbody>
    </table>
    </div>
    <div id="auth-log-detail-modal" class="auth-log-modal" role="dialog" aria-labelledby="auth-log-detail-title" aria-modal="true" hidden>
      <div class="auth-log-modal-backdrop"></div>
      <div class="auth-log-modal-content">
        <div class="auth-log-modal-header">
          <h4 id="auth-log-detail-title">Security audit entry</h4>
          <button type="button" class="auth-log-modal-close" aria-label="Close">&times;</button>
        </div>
        <pre id="auth-log-detail-body" class="auth-log-detail-body"></pre>
        <div class="auth-log-modal-actions">
          <button type="button" id="auth-log-save-md" class="btn">Save as .md</button>
          <button type="button" class="auth-log-modal-close btn btn-outline">Close</button>
        </div>
      </div>
    </div>
    <style>
    .auth-log-row { cursor: pointer; }
    .auth-log-row:hover { background: rgba(122, 162, 247, 0.1); }
    .auth-log-modal { position: fixed; inset: 0; z-index: 1000; display: flex; align-items: center; justify-content: center; padding: 1rem; }
    .auth-log-modal[hidden] { display: none; }
    .auth-log-modal-backdrop { position: absolute; inset: 0; background: rgba(0,0,0,0.6); }
    .auth-log-modal-content { position: relative; background: #24283b; border: 1px solid #3b4261; border-radius: 8px; max-width: 520px; width: 100%; max-height: 85vh; overflow: hidden; display: flex; flex-direction: column; }
    .auth-log-modal-header { display: flex; justify-content: space-between; align-items: center; padding: 0.75rem 1rem; border-bottom: 1px solid #3b4261; }
    .auth-log-modal-header h4 { margin: 0; font-size: 1rem; color: #7aa2f7; }
    .auth-log-modal-close { background: none; border: none; color: #a9b1d6; font-size: 1.5rem; cursor: pointer; padding: 0 0.25rem; line-height: 1; }
    .auth-log-modal-close:hover { color: #c0caf5; }
    .auth-log-detail-body { margin: 0; padding: 1rem; overflow: auto; flex: 1; font-size: 0.85rem; color: #a9b1d6; white-space: pre-wrap; word-break: break-word; }
    .auth-log-modal-actions { padding: 0.75rem 1rem; border-top: 1px solid #3b4261; display: flex; gap: 0.5rem; }
    </style>
    <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
    (function(){
      var table = document.getElementById('auth-log-table');
      var modal = document.getElementById('auth-log-detail-modal');
      var bodyEl = document.getElementById('auth-log-detail-body');
      var saveMdBtn = document.getElementById('auth-log-save-md');
      var currentEvent = null;
      function showDetail(e) {
        var json = e.currentTarget.getAttribute('data-event');
        if (!json) return;
        try {
          currentEvent = JSON.parse(json);
        } catch (err) { return; }
        var lines = [];
        ['id','createdAt','eventType','email','userId','ip','ua','reason','method','path','sample','rate_limited','authenticated'].forEach(function(k){
          var v = currentEvent[k];
          if (v !== undefined && v !== null && v !== '') lines.push(k + ': ' + String(v));
        });
        bodyEl.textContent = lines.join('\n');
        modal.hidden = false;
        modal.querySelector('.auth-log-modal-close').focus();
      }
      function closeModal() {
        modal.hidden = true;
        currentEvent = null;
      }
      function saveAsMd() {
        if (!currentEvent) return;
        var md = '# Security audit entry\n\n';
        ['id','createdAt','eventType','email','userId','ip','ua','reason','method','path','sample','rate_limited','authenticated'].forEach(function(k){
          var v = currentEvent[k];
          if (v !== undefined && v !== null && v !== '') md += '- **' + k + '**: ' + String(v).replace(/[\r\n]+/g, ' ') + '\n';
        });
        var blob = new Blob([md], { type: 'text/markdown;charset=utf-8' });
        var a = document.createElement('a');
        a.href = URL.createObjectURL(blob);
        a.download = 'auth-log-entry-' + (currentEvent.createdAt || currentEvent.id || Date.now()).toString().replace(/[^a-zA-Z0-9-]/g, '-') + '.md';
        a.click();
        URL.revokeObjectURL(a.href);
      }
      if (table) {
        table.querySelectorAll('.auth-log-row').forEach(function(tr){
          tr.addEventListener('click', showDetail);
          tr.addEventListener('keydown', function(ev){ if (ev.key === 'Enter' || ev.key === ' ') { ev.preventDefault(); showDetail(ev); } });
        });
      }
      modal.querySelectorAll('.auth-log-modal-close').forEach(function(btn){ btn.addEventListener('click', closeModal); });
      modal.querySelector('.auth-log-modal-backdrop').addEventListener('click', closeModal);
      if (saveMdBtn) saveMdBtn.addEventListener('click', saveAsMd);
      document.addEventListener('keydown', function(ev){ if (ev.key === 'Escape' && !modal.hidden) closeModal(); });
    })();
    </script>
    <?php endif; ?>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'blocked-list'): ?>
  <?php
  $intrusionRateLimit = $intrusionBlockedList ?? [];
  $intrusionManual = $intrusionManualBlocks ?? [];
  $intrusionAll = array_merge(
      array_map(fn($b) => array_merge($b, ['source' => 'rate_limit']), $intrusionRateLimit),
      array_map(fn($b) => [
          'identifier' => $b['value'] ?? '',
          'identifierType' => $b['type'] ?? '',
          'reason' => $b['reason'] ?? 'Manual block',
          'hitCount' => '-',
          'maxHits' => '-',
          'expiresAt' => $b['expires_at'] ?? null,
          'source' => 'manual',
          'unblockType' => $b['type'] ?? '',
          'unblockValue' => $b['value'] ?? '',
      ], $intrusionManual)
  );
  ?>
  <?php if (!empty($intrusionWarnedList ?? [])): ?>
  <div class="card mt-2">
    <h3>Warned IPs (first offense, not yet blocked)</h3>
    <p class="text-muted mb-1">These IPs have seen the warning page. Next offense within the reset window will add them to the blocklist.</p>
    <table>
      <thead><tr><th>IP</th><th>Warned at</th><th>Resets at</th><th></th></tr></thead>
      <tbody>
      <?php foreach ($intrusionWarnedList as $w): ?>
      <tr>
        <td><code><?= htmlspecialchars($w['ip'] ?? '') ?></code></td>
        <td><?= htmlspecialchars(gmdate('Y-m-d H:i', $w['warned_at'] ?? 0) . ' UTC') ?></td>
        <td><?= htmlspecialchars(gmdate('Y-m-d H:i', $w['expires_at'] ?? 0) . ' UTC') ?></td>
        <td>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="clear-block-warning">
            <input type="hidden" name="warning_ip" value="<?= htmlspecialchars($w['ip'] ?? '') ?>">
            <button type="submit" class="btn btn-outline btn-sm">Clear warning</button>
          </form>
        </td>
      </tr>
      <?php endforeach; ?>
      </tbody>
    </table>
  </div>
  <?php endif; ?>
  <div class="card mt-2">
    <h3>Add to blocklist</h3>
    <p class="text-muted mb-1">Manually block an IP or email. Blocked IPs and emails are denied before any rate limit logic. Permanent blocks do not expire.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="add-block">
      <div class="row" style="flex-wrap:wrap;gap:.75rem;align-items:flex-end">
        <div><label>Type</label><select name="block_type"><option value="ip">IP address</option><option value="email">Email</option></select></div>
        <div style="flex:1;min-width:12rem"><label>Value</label><input name="block_value" placeholder="192.168.1.1 or user@example.com" required></div>
        <div style="flex:1;min-width:12rem"><label>Reason (optional)</label><input name="block_reason" placeholder="e.g. Abuse, spam"></div>
        <div><label>Duration</label><select name="block_duration"><option value="">Permanent</option><option value="15min">15 minutes</option><option value="1h">1 hour</option><option value="24h">24 hours</option><option value="7d">7 days</option></select></div>
        <div><button type="submit" class="btn">Add block</button></div>
      </div>
    </form>
  </div>
  <div class="card">
    <h3>Blocked users and IPs</h3>
    <p class="text-muted mb-1">Rate-limited entries (from failed logins, bad URLs, etc.) and manual blocks. Shows date, reason, and expiry. Expired rate limits automatically clear; manual blocks with duration expire when the time passes.</p>
    <?php if (empty($intrusionAll)): ?>
    <p class="text-muted">No blocked users or IPs.</p>
    <?php else: ?>
    <table>
      <thead><tr><th>Identifier</th><th>Type</th><th>Reason</th><th>Hits</th><th>Expires</th><th></th></tr></thead>
      <tbody>
      <?php foreach ($intrusionAll as $b):
        $canUnblock = !empty($b['unblockType']) && !empty($b['unblockValue']);
        $exp = $b['expiresAt'] ?? null;
        $expStr = $exp === null || $exp === '' ? 'Permanent' : gmdate('Y-m-d H:i', (int)$exp) . ' UTC';
        $isManual = ($b['source'] ?? '') === 'manual';
      ?>
      <tr>
        <td><code><?= htmlspecialchars((string) ($b['identifier'] ?? '')) ?></code></td>
        <td><?= htmlspecialchars((string) ($b['identifierType'] ?? '')) ?></td>
        <td><?= htmlspecialchars((string) ($b['reason'] ?? '')) ?><?= $isManual ? ' <span class="text-muted">(manual)</span>' : '' ?></td>
        <td><?= htmlspecialchars((string)($b['hitCount'] ?? '-')) ?></td>
        <td><?= htmlspecialchars($expStr) ?></td>
        <td>
          <?php if ($canUnblock): ?>
          <?php if ($isManual): ?>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="remove-block">
            <input type="hidden" name="block_type" value="<?= htmlspecialchars((string) ($b['unblockType'] ?? '')) ?>">
            <input type="hidden" name="block_value" value="<?= htmlspecialchars((string) ($b['unblockValue'] ?? '')) ?>">
            <button type="submit" class="btn btn-outline btn-sm">Remove</button>
          </form>
          <?php else: ?>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="unblock-rate-limit">
            <input type="hidden" name="redirect_section" value="intrusion">
            <input type="hidden" name="unblock_type" value="<?= htmlspecialchars((string) ($b['unblockType'] ?? '')) ?>">
            <input type="hidden" name="unblock_value" value="<?= htmlspecialchars((string) ($b['unblockValue'] ?? '')) ?>">
            <button type="submit" class="btn btn-outline btn-sm">Clear</button>
          </form>
          <?php endif; ?>
          <?php else: ?>
          <span class="text-muted">Type below</span>
          <?php endif; ?>
        </td>
      </tr>
      <?php endforeach; ?>
      </tbody>
    </table>
    <?php endif; ?>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'clear-rate-limit'): ?>
  <div class="card">
    <h3>Clear rate limit by email or IP</h3>
    <p class="text-muted mb-1">Clears rate-limited entries (login attempts, password reset, etc.) so users can retry. Does not remove manual blocks.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="unblock-rate-limit">
      <input type="hidden" name="redirect_section" value="intrusion">
      <div class="row">
        <div><label>Type</label><select name="unblock_type"><option value="email">Email</option><option value="ip">IP address</option></select></div>
        <div style="flex:1"><label>Value</label><input name="unblock_value" placeholder="user@example.com or 192.168.1.1"></div>
      </div>
      <button type="submit" class="btn">Clear rate limit</button>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'rate-limits'): ?>
  <div class="card">
    <h3>Rate limit timeouts</h3>
    <p class="text-muted mb-1">Configure max attempts and block duration. When an IP or user exceeds max attempts, they are blocked for the duration. Set max to 0 for instant permanent block (e.g. admin area). Use Forever for blocks that never expire. Hover over a rule for details.</p>
    <details class="mb-2" style="margin-bottom:1rem">
      <summary style="cursor:pointer;color:#7aa2f7">How rate limits are enforced and filtered</summary>
      <div class="text-muted" style="margin-top:.5rem;font-size:.9rem;line-height:1.5">
        <p><strong>Per request:</strong> When a request matches a rate-limited action (e.g. login, admin access, signup), the system checks the identifier (IP or email hash) in that rule's counter file.</p>
        <p><strong>Counting:</strong> Attempts are counted within a rolling window. If the last attempt was longer than the window ago, the counter resets to 0.</p>
        <p><strong>Blocking:</strong> If attempts exceed max, the request is rejected (403/429). The identifier stays blocked until the window passes. With Forever checked, the block never expires.</p>
        <p><strong>Warning before block:</strong> For admin area and probe paths, the first offense shows a warning page ("You are trying to access a forbidden area. For now it's logged. If you continue, you will be blocked."). The second offense within the reset window adds the IP to the blocklist and blocks access. After the reset time passes, the next offense gets the first message again.</p>
        <p><strong>How your rules apply:</strong> Each rule has its own max and window. For example, "Login attempts (IP)" with max 3 and 15 minutes means: if an IP fails login 3 times within 15 minutes, that IP is blocked for 15 minutes (or Forever if you set it). The block duration is the same as the window you chose.</p>
        <p><strong>Admin area + probe paths:</strong> When admin_access or probe (config, database, etc.) is blocked, the IP is also added to the permanent blocklist. Those blocks appear under "Blocked users and IPs" and can be cleared manually.</p>
        <p><strong>Order of checks:</strong> Blocklist is checked first (permanent blocks). Then rate limit. So a blocklisted IP never reaches the rate limit logic.</p>
      </div>
    </details>
    <?php
    require_once __DIR__ . '/rate_limit_unblock.php';
    $rlKeys = ['login_ip' => 'Login attempts (IP)', 'login_email' => 'Login attempts (email)', 'admin_access_ip' => 'Admin area access', 'unsafe_url' => 'Bad URLs', 'pw_reset_ip' => 'Password reset (IP)', 'pw_reset_email' => 'Password reset (email)', 'signup_ip' => 'Signup (IP)', 'signup_email' => 'Signup code', 'support_ip' => 'Support (IP)', 'support_user' => 'Support (user)', 'checkout' => 'Checkout', 'reseller_apply' => 'Reseller applications', 'nonprofit_apply' => 'Nonprofit applications', 'account_pw_change' => 'Account password change'];
    $rlDescriptions = (defined('RATE_LIMIT_DESCRIPTIONS') && is_array(RATE_LIMIT_DESCRIPTIONS)) ? RATE_LIMIT_DESCRIPTIONS : [];
    $units = ['minutes' => 'minutes', 'hours' => 'hours', 'days' => 'days', 'weeks' => 'weeks', 'months' => 'months', 'years' => 'years'];
    ?>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-rate-limit-settings">
      <div class="row" style="flex-wrap:wrap;gap:1rem;align-items:flex-end;margin-bottom:1rem">
        <div>
          <label>Warning reset (hours)</label>
          <input type="number" name="block_warning_reset_hours" value="<?= htmlspecialchars((string)($store->getSiteSetting('block_warning_reset_hours') ?: '24')) ?>" min="1" max="168" style="width:5rem" title="How long until the first-offense warning expires. After this, the next offense gets the warning again instead of being blocked.">
          <span class="text-muted" style="font-size:.85rem">Hours until warning resets (1-168). Default 24.</span>
        </div>
      </div>
      <table>
        <thead><tr><th>Type</th><th>Max attempts</th><th>Block duration</th></tr></thead>
        <tbody>
        <?php foreach ($rlKeys as $k => $label):
          $def = RATE_LIMIT_FILES[$k] ?? [10, 3600];
          $max = (int)($store->getSiteSetting("rate_limit_{$k}_max") ?: $def[0]);
          $window = (int)($store->getSiteSetting("rate_limit_{$k}_window") ?: $def[1]);
          [$winVal, $winUnit] = rate_limit_window_to_display($window);
          $isForever = ($winUnit === 'forever');
          $desc = $rlDescriptions[$k] ?? '';
          $titleAttr = $desc !== '' ? ' title="' . htmlspecialchars($desc) . '"' : '';
        ?>
        <tr<?= $titleAttr ?>>
          <td><?= htmlspecialchars($label) ?><?php if ($k === 'admin_access_ip'): ?> <span class="text-muted" style="font-size:.85rem">(0 = instant block, recommended)</span><?php endif; ?></td>
          <td><input type="number" name="rate_limit_<?= htmlspecialchars($k) ?>_max" value="<?= $max ?>" min="0" max="1000" style="width:4rem" title="<?= htmlspecialchars($desc) ?>"></td>
          <td>
            <input type="number" name="rate_limit_<?= htmlspecialchars($k) ?>_val" value="<?= $isForever ? 1 : $winVal ?>" min="1" max="9999" style="width:4rem" <?= $isForever ? 'disabled' : '' ?>>
            <select name="rate_limit_<?= htmlspecialchars($k) ?>_unit" style="width:6rem" <?= $isForever ? 'disabled' : '' ?>>
              <?php foreach ($units as $u => $lbl): ?>
              <option value="<?= htmlspecialchars($u) ?>"<?= (!$isForever && $winUnit === $u) ? ' selected' : '' ?>><?= htmlspecialchars($lbl) ?></option>
              <?php endforeach; ?>
            </select>
            <label style="display:inline;margin-left:.5rem"><input type="checkbox" name="rate_limit_<?= htmlspecialchars($k) ?>_forever" value="1"<?= $isForever ? ' checked' : '' ?> class="rl-forever-cb" data-key="<?= htmlspecialchars($k) ?>"> Forever</label>
          </td>
        </tr>
        <?php endforeach; ?>
        </tbody>
      </table>
      <button type="submit" class="btn">Save rate limit settings</button>
    </form>
    <script<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
    document.querySelectorAll('.rl-forever-cb').forEach(function(cb){
      cb.addEventListener('change',function(){
        var k=this.getAttribute('data-key');
        var val=document.querySelector('input[name="rate_limit_'+k+'_val"]');
        var unit=document.querySelector('select[name="rate_limit_'+k+'_unit"]');
        if(this.checked){ val.disabled=true; unit.disabled=true; } else { val.disabled=false; unit.disabled=false; }
      });
    });
    </script>
  </div>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'products'): ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'releases'): ?>
  <div class="card">
    <h3>Add release</h3>
    <p class="text-muted mb-1">Choose the product type, then upload the file or set a download URL. Releases are hidden by default; click <strong>Publish</strong> in the list below to make them visible in downloads and update checks.</p>
    <div class="add-release-form-wrap" style="position:relative;min-height:280px">
      <div class="add-release-upload-overlay" id="addReleaseUploadOverlay" style="display:none;position:absolute;top:0;right:0;bottom:0;left:0;background:rgba(26,27,38,.85);border-radius:.5rem;z-index:10;align-items:center;justify-content:center;flex-direction:column;gap:.75rem;min-height:200px">
        <div class="release-upload-progress-ring" aria-hidden="true">
          <svg viewBox="0 0 48 48">
            <circle class="release-upload-ring-bg" cx="24" cy="24" r="20"/>
            <circle class="release-upload-ring-fill" cx="24" cy="24" r="20" stroke-dasharray="125.6" stroke-dashoffset="125.6"/>
          </svg>
          <span class="release-upload-percent" id="addReleaseUploadPercent">0</span>
        </div>
        <span class="release-upload-status" id="addReleaseUploadStatus" style="color:#9ca3af;font-size:.9rem">Uploading release...</span>
      </div>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" enctype="multipart/form-data" id="addReleaseForm">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="add-release">
        <label>What is being released?</label>
        <select name="product_type">
          <option value="agent">Agent</option>
          <option value="manager">Manager</option>
          <option value="rescue">Rescue ISO or USB image</option>
          <option value="other">Other</option>
        </select>
        <label>Version (e.g. 1.0.0.0)</label>
        <input type="text" name="version" required placeholder="1.0.0.0" pattern="[\d.]+">
        <label>Channel</label>
        <input type="text" name="channel" value="stable" placeholder="stable">
        <label>Upload file (optional, max 512 MB; .msi, .exe, .iso, .img, .zip)</label>
        <div class="bsafe-file-wrap">
          <input type="file" id="addReleaseFileInput" name="msi_file" accept=".msi,.exe,.iso,.img,.zip">
          <label for="addReleaseFileInput" class="bsafe-file-btn">Choose file</label>
          <span class="bsafe-file-name" id="addReleaseFileName">No file chosen</span>
        </div>
        <p class="text-muted" style="font-size:.85rem;margin-top:.25rem">If upload fails, increase upload_max_filesize and post_max_size in php.ini.</p>
        <label>Or download URL (optional; used if no file uploaded)</label>
        <input type="text" name="download_url" placeholder="https://...">
        <label>SHA256 (optional; auto-filled if you upload MSI)</label>
        <input type="text" name="sha256" placeholder="">
        <label>Notes (optional)</label>
        <input type="text" name="notes" placeholder="">
        <button type="submit" class="btn" id="addReleaseSubmitBtn">Add release</button>
      </form>
    </div>
    <script>
    (function(){
      var form = document.getElementById('addReleaseForm');
      var overlay = document.getElementById('addReleaseUploadOverlay');
      var btn = document.getElementById('addReleaseSubmitBtn');
      var percentEl = document.getElementById('addReleaseUploadPercent');
      var statusEl = document.getElementById('addReleaseUploadStatus');
      var ringWrap = overlay ? overlay.querySelector('.release-upload-progress-ring') : null;
      var ringFill = overlay ? overlay.querySelector('.release-upload-ring-fill') : null;
      var circumference = 125.6;
      function formatBytes(b) { return (b / (1024 * 1024)).toFixed(2) + ' MB'; }
      function setProgress(pct, loaded, total) {
        var hasTotal = total > 0;
        if (ringWrap) ringWrap.classList.toggle('indeterminate', !hasTotal);
        if (ringFill && hasTotal) ringFill.style.strokeDashoffset = circumference * (1 - pct / 100);
        if (percentEl) percentEl.textContent = hasTotal ? Math.round(pct) : (loaded > 0 ? '...' : '0');
        if (statusEl) {
          if (hasTotal) statusEl.textContent = formatBytes(loaded) + ' / ' + formatBytes(total) + ' (' + Math.round(pct) + '%)';
          else if (loaded > 0) statusEl.textContent = formatBytes(loaded) + ' uploaded...';
          else statusEl.textContent = 'Uploading release...';
        }
      }
      if (!form || !overlay) return;
      var fileInput = document.getElementById('addReleaseFileInput');
      var fileNameEl = document.getElementById('addReleaseFileName');
      if (fileInput && fileNameEl) {
        fileInput.addEventListener('change', function() {
          var name = (this.files && this.files[0]) ? this.files[0].name : '';
          fileNameEl.textContent = name || 'No file chosen';
        });
      }
      form.addEventListener('submit', function(e) {
        e.preventDefault();
        overlay.style.display = 'flex';
        btn.disabled = true;
        setProgress(0, 0, 0);
        var fd = new FormData(form);
        var xhr = new XMLHttpRequest();
        xhr.open('POST', form.action);
        xhr.setRequestHeader('X-Requested-With', 'XMLHttpRequest');
        xhr.upload.onprogress = function(ev) {
          if (ev.lengthComputable && ev.total > 0) setProgress((ev.loaded / ev.total) * 100, ev.loaded, ev.total);
          else setProgress(0, ev.loaded, 0);
        };
        xhr.onload = function() {
          overlay.style.display = 'none';
          btn.disabled = false;
          var data;
          try { data = JSON.parse(xhr.responseText); } catch (_) {
            var snippet = (xhr.responseText || '').substring(0, 200).replace(/<[^>]*>/g, ' ').replace(/\s+/g, ' ').trim();
            var hint = xhr.status === 413 ? 'File too large for server.' : (xhr.status === 403 ? 'Session expired or CSRF error.' : 'Server returned HTML instead of JSON (HTTP ' + xhr.status + ').');
            data = { ok: false, message: hint + (snippet ? ' Server: ' + snippet : ''), redirect: '' };
          }
          if (!data.ok) {
            var msgEl = document.getElementById('admin-msg');
            if (msgEl) { msgEl.textContent = data.message || 'Upload failed.'; msgEl.className = 'msg msg-error'; msgEl.style.display = ''; }
            else if (window.bsafeToast) window.bsafeToast(data.message || 'Upload failed.', 'error');
            else alert(data.message || 'Upload failed.');
            return;
          }
          if (data.redirect) {
            window.location.href = data.redirect;
          } else {
            if (window.bsafeToast) window.bsafeToast(data.message || 'Release added.', 'success');
          }
        };
        xhr.onerror = function() {
          overlay.style.display = 'none';
          btn.disabled = false;
          if (window.bsafeToast) window.bsafeToast('Network error. Please try again.', 'error'); else alert('Network error. Please try again.');
        };
        xhr.send(fd);
      });
    })();
    </script>
  </div>
  <div class="card">
    <h3>Releases</h3>
    <p class="text-muted mb-1">All releases. Click <strong>Publish</strong> to show a release on the downloads page and in update checks (only one per product type). Use <strong>Hide</strong> to unpublish. Delete old entries and optionally remove the file from disk.</p>
    <table>
      <thead><tr><th>Product</th><th>Version</th><th>Channel</th><th>Download URL</th><th>Publish</th><th></th></tr></thead>
      <tbody>
      <?php
      $ptLabels = ['agent' => 'Agent', 'manager' => 'Manager', 'rescue' => 'Rescue', 'other' => 'Other'];
      foreach ($allReleases as $r):
        $pt = $r['productType'] ?? $r['product_type'] ?? 'agent';
        $ptLabel = $ptLabels[$pt] ?? $pt;
        $canDelete = empty($r['published']);
      ?>
      <tr>
        <td><?= htmlspecialchars($ptLabel) ?></td>
        <td><?= htmlspecialchars($r['version']) ?></td>
        <td><?= htmlspecialchars($r['channel']) ?></td>
        <td class="mono"><?= htmlspecialchars($r['download_url'] ?? '') ?></td>
        <td>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" class="release-publish-form">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="set-release-published">
            <input type="hidden" name="version" value="<?= htmlspecialchars(trim((string)($r['version'] ?? ''))) ?>">
            <input type="hidden" name="channel" value="<?= htmlspecialchars(trim((string)($r['channel'] ?? 'stable')) ?: 'stable') ?>">
            <input type="hidden" name="product_type" value="<?= htmlspecialchars($pt) ?>">
            <input type="hidden" name="published" value="<?= !empty($r['published']) ? '0' : '1' ?>">
            <button type="submit" class="btn btn-sm btn-outline"><?= !empty($r['published']) ? 'Hide' : 'Publish' ?></button>
          </form>
        </td>
        <td>
          <?php if ($canDelete): ?>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm(<?= htmlspecialchars(json_encode('Delete release ' . ($r['version'] ?? '') . ' (' . ($r['channel'] ?? '') . ')? Optionally remove the file from disk.'), ENT_QUOTES, 'UTF-8') ?>);">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="delete-release">
            <input type="hidden" name="version" value="<?= htmlspecialchars($r['version']) ?>">
            <input type="hidden" name="channel" value="<?= htmlspecialchars($r['channel']) ?>">
            <input type="hidden" name="product_type" value="<?= htmlspecialchars($pt) ?>">
            <input type="hidden" name="delete_file" value="1">
            <button type="submit" class="btn btn-red">Delete</button>
          </form>
          <?php endif; ?>
        </td>
      </tr>
      <?php endforeach; ?>
      <?php if (count($allReleases) === 0): ?>
      <tr><td colspan="6" class="text-muted">No releases yet. Publish one above.</td></tr>
      <?php endif; ?>
      </tbody>
    </table>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'billing'): ?>
  <div class="card">
    <h3>Billing (Stripe &amp; PayPal)</h3>
    <p class="text-muted mb-1">Enter your Stripe and PayPal API keys and account info so the store can accept payments. Values saved here are stored in the database (site settings) and override config.php. Each secret has its own Update button. &quot;Configured&quot; appears when a value is saved.</p>
    <label>Stripe secret key (sk_live_... or sk_test_...)</label>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:flex;gap:.5rem;align-items:center;margin-bottom:1rem">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-billing-secret">
      <input type="hidden" name="secret_field" value="stripe_secret_key">
      <div class="pw-wrap" style="width:20rem;max-width:100%"><input type="password" name="stripe_secret_key" autocomplete="off" placeholder="<?= $store->getSiteSetting('stripe_secret_key') ? '••••••••' : '' ?>"></div>
      <?php if ($store->getSiteSetting('stripe_secret_key')): ?><span class="text-muted" style="font-size:.85rem">Configured</span><?php endif; ?>
      <button type="submit" class="btn">Update</button>
    </form>
    <label>Stripe webhook secret (whsec_...)</label>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:flex;gap:.5rem;align-items:center;margin-bottom:1rem">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-billing-secret">
      <input type="hidden" name="secret_field" value="stripe_webhook_secret">
      <div class="pw-wrap" style="width:20rem;max-width:100%"><input type="password" name="stripe_webhook_secret" autocomplete="off" placeholder="<?= $store->getSiteSetting('stripe_webhook_secret') ? '••••••••' : '' ?>"></div>
      <?php if ($store->getSiteSetting('stripe_webhook_secret')): ?><span class="text-muted" style="font-size:.85rem">Configured</span><?php endif; ?>
      <button type="submit" class="btn">Update</button>
    </form>
    <label>PayPal client secret</label>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:flex;gap:.5rem;align-items:center;margin-bottom:1rem">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-billing-secret">
      <input type="hidden" name="secret_field" value="paypal_client_secret">
      <div class="pw-wrap" style="width:20rem;max-width:100%"><input type="password" name="paypal_client_secret" autocomplete="off" placeholder="<?= ($store->getSiteSetting('paypal_client_secret') ?: ($cfg['paypal_client_secret'] ?? '')) ? '••••••••' : '' ?>"></div>
      <?php if ($store->getSiteSetting('paypal_client_secret') ?: ($cfg['paypal_client_secret'] ?? '')): ?><span class="text-muted" style="font-size:.85rem">Configured</span><?php endif; ?>
      <button type="submit" class="btn">Update</button>
    </form>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-billing">
      <label>Site URL (e.g. https://license.example.com)</label>
      <input type="url" name="site_url" value="<?= htmlspecialchars((string)($store->getSiteSetting('site_url') ?: ($cfg['site_url'] ?? ''))) ?>" placeholder="https://...">
      <label>Stripe checkout logo URL (optional, e.g. https://yoursite.com/images/logo.png)</label>
      <input type="url" name="stripe_logo_url" value="<?= htmlspecialchars((string)($store->getSiteSetting('stripe_logo_url') ?: '')) ?>" placeholder="">
      <label>Stripe checkout display name (optional, shown at top of Stripe page)</label>
      <input type="text" name="stripe_display_name" value="<?= htmlspecialchars((string)($store->getSiteSetting('stripe_display_name') ?: '')) ?>" placeholder="BSAFE">
      <h4 class="mt-1">Stripe appearance</h4>
      <p class="text-muted mb-1" style="font-size:.85rem">Match your site colors.</p>
      <div class="row">
        <div><label>Background color</label><input type="text" name="stripe_background_color" value="<?= htmlspecialchars((string)($store->getSiteSetting('stripe_background_color') ?: '#0b0f19')) ?>" placeholder="#0b0f19" pattern="#[0-9a-fA-F]{6}" title="Hex color, e.g. #0b0f19"></div>
        <div><label>Button color</label><input type="text" name="stripe_button_color" value="<?= htmlspecialchars((string)($store->getSiteSetting('stripe_button_color') ?: '#2563eb')) ?>" placeholder="#2563eb" pattern="#[0-9a-fA-F]{6}" title="Hex color, e.g. #2563eb"></div>
      </div>
      <div class="row">
        <div><label>Font family</label><select name="stripe_font_family">
          <?php $sf = $store->getSiteSetting('stripe_font_family') ?: 'source_sans_pro'; ?>
          <option value="source_sans_pro"<?= $sf === 'source_sans_pro' ? ' selected' : '' ?>>Source Sans Pro</option>
          <option value="open_sans"<?= $sf === 'open_sans' ? ' selected' : '' ?>>Open Sans</option>
          <option value="roboto"<?= $sf === 'roboto' ? ' selected' : '' ?>>Roboto</option>
          <option value="raleway"<?= $sf === 'raleway' ? ' selected' : '' ?>>Raleway</option>
          <option value="nunito"<?= $sf === 'nunito' ? ' selected' : '' ?>>Nunito</option>
          <option value="pt_sans"<?= $sf === 'pt_sans' ? ' selected' : '' ?>>PT Sans</option>
          <option value="roboto_slab"<?= $sf === 'roboto_slab' ? ' selected' : '' ?>>Roboto Slab</option>
        </select></div>
        <div><label>Border style</label><select name="stripe_border_style">
          <?php $sb = $store->getSiteSetting('stripe_border_style') ?: 'rounded'; ?>
          <option value="rounded"<?= $sb === 'rounded' ? ' selected' : '' ?>>Rounded</option>
          <option value="sharp"<?= $sb === 'sharp' ? ' selected' : '' ?>>Sharp</option>
        </select></div>
      </div>
      <h4 class="mt-1">Stripe catalog Price IDs</h4>
      <p class="text-muted mb-1" style="font-size:.85rem">Optional JSON map of plan id to <code>subscription</code> (recurring <strong>monthly</strong> per-seat USD <a href="https://docs.stripe.com/api/prices/object" target="_blank" rel="noopener">Price</a>) and <code>perpetual</code> (one-time per-seat USD Price). Unit amounts must match <strong>Products and pricing</strong> cents so checkout can use catalog mode. Quantity at checkout is seat count. Use <strong>Stripe catalog (API)</strong> below to create prices and fill this map without the Stripe Dashboard. If empty or amounts differ, the portal uses dynamic Checkout line items. Nonprofit and reseller discounts still use server-built amounts when the effective price differs from list.</p>
      <label for="stripe_price_map">stripe_price_map (JSON)</label>
      <textarea id="stripe_price_map" name="stripe_price_map" rows="12" style="width:100%;max-width:50rem;font-family:ui-monospace,monospace;font-size:.85rem" class="mb-1"><?= htmlspecialchars((string) ($store->getSiteSetting('stripe_price_map') ?: '')) ?></textarea>
      <p class="text-muted mb-1" style="font-size:.8rem">Example:<br><code>{"home":{"subscription":"price_xxx","perpetual":"price_yyy"},"small_business":{"subscription":"price_...","perpetual":"price_..."},"enterprise":{"subscription":"price_...","perpetual":"price_..."}}</code></p>
      <h4 class="mt-1">PayPal</h4>
      <label>PayPal client ID</label>
      <input type="text" name="paypal_client_id" value="<?= htmlspecialchars((string)($store->getSiteSetting('paypal_client_id') ?: ($cfg['paypal_client_id'] ?? ''))) ?>" placeholder="">
      <label>PayPal mode</label>
      <select name="paypal_mode">
        <?php $pm = $store->getSiteSetting('paypal_mode') ?: ($cfg['paypal_mode'] ?? 'sandbox'); ?>
        <option value="sandbox" <?= $pm === 'sandbox' ? 'selected' : '' ?>>Sandbox</option>
        <option value="live" <?= $pm === 'live' ? 'selected' : '' ?>>Live</option>
      </select>
      <label>PayPal brand name (optional, shown on PayPal checkout page)</label>
      <input type="text" name="paypal_brand_name" value="<?= htmlspecialchars((string)($store->getSiteSetting('paypal_brand_name') ?: '')) ?>" placeholder="BSAFE">
      <p class="text-muted mb-1" style="font-size:.85rem">PayPal does not support colors via API.</p>
      <button type="submit" class="btn">Save billing settings</button>
    </form>
  </div>
  <?php
  $stripeCatalogCache = $_SESSION['stripe_catalog_cache'] ?? null;
  $stripeCatalogProducts = (is_array($stripeCatalogCache) && isset($stripeCatalogCache['products']) && is_array($stripeCatalogCache['products']))
      ? $stripeCatalogCache['products']
      : null;
  $stripeMapDecoded = [];
  $stripeMapRaw = (string) ($store->getSiteSetting('stripe_price_map') ?: '');
  if ($stripeMapRaw !== '') {
      $md = json_decode($stripeMapRaw, true);
      if (is_array($md)) {
          $stripeMapDecoded = $md;
      }
  }
  $stripeHasKey = (bool) $store->getSiteSetting('stripe_secret_key');
  ?>
  <?php if ($stripeHasKey): ?>
  <div class="card">
    <h3>Stripe catalog (API)</h3>
    <p class="text-muted mb-1" style="font-size:.85rem">List and manage <a href="https://docs.stripe.com/api/products" target="_blank" rel="noopener">Products</a> and <a href="https://docs.stripe.com/api/prices/object" target="_blank" rel="noopener">Prices</a> without opening the Stripe Dashboard. Map recurring monthly and one-time per-seat prices to your store plans. <strong>Push from portal</strong> uses the cents from <a href="<?= htmlspecialchars($adminBaseUrl . '/products?sub=pricing') ?>">Products and pricing</a>, creates or reuses a product with metadata <code>bsafe_plan_id</code>, creates new Stripe prices, updates <code>stripe_price_map</code>, and archives the previous mapped prices for those plans.</p>
    <div class="row" style="flex-wrap:wrap;gap:.5rem;align-items:center;margin-bottom:1rem">
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="stripe-catalog-fetch">
        <button type="submit" class="btn btn-green">Load catalog from Stripe</button>
      </form>
      <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm('Clear cached catalog from this browser session?');">
        <?= $adminCsrfField ?>
        <input type="hidden" name="action" value="stripe-catalog-clear">
        <button type="submit" class="btn-outline">Clear cache</button>
      </form>
    </div>
    <?php if ($stripeCatalogProducts !== null): ?>
    <p class="text-muted mb-1" style="font-size:.8rem">Showing <?= (int) count($stripeCatalogProducts) ?> product(s). Inactive items can still appear; map only active prices for new checkouts.</p>
    <div class="overflow-auto mb-1">
    <table class="mb-1">
      <thead><tr><th>Product</th><th>ID</th><th>Prices</th><th>Actions</th></tr></thead>
      <tbody>
      <?php foreach ($stripeCatalogProducts as $sp): ?>
      <?php if (!is_array($sp)) { continue; } ?>
      <tr>
        <td>
          <strong><?= htmlspecialchars((string) ($sp['name'] ?? '')) ?></strong>
          <?php if (empty($sp['active'])): ?><span class="text-muted"> (inactive)</span><?php endif; ?>
          <?php
            $pm = $sp['metadata'] ?? [];
            if (is_array($pm) && ($pm['bsafe_plan_id'] ?? '') !== ''):
          ?>
          <br><span class="text-muted" style="font-size:.8rem">bsafe_plan_id: <?= htmlspecialchars((string) $pm['bsafe_plan_id']) ?></span>
          <?php endif; ?>
        </td>
        <td class="mono" style="font-size:.8rem"><?= htmlspecialchars((string) ($sp['id'] ?? '')) ?></td>
        <td style="font-size:.85rem;max-width:28rem">
          <?php
          $prices = $sp['prices'] ?? [];
          if (!is_array($prices) || $prices === []):
          ?><span class="text-muted">No prices</span><?php else: ?>
          <ul style="margin:0;padding-left:1.2rem">
            <?php foreach ($prices as $pr): ?>
            <?php if (!is_array($pr)) { continue; } ?>
            <li class="mono"><?= htmlspecialchars((string) ($pr['id'] ?? '')) ?>
              - <?= strtoupper(htmlspecialchars((string) ($pr['currency'] ?? 'usd'))) ?> <?= number_format(((int) ($pr['unit_amount'] ?? 0)) / 100, 2) ?>
              <?php if (($pr['type'] ?? '') === 'recurring'): ?>
                /<?= htmlspecialchars((string) ($pr['interval'] ?? '?')) ?>
                <?php if ((int) ($pr['interval_count'] ?? 1) !== 1): ?> ×<?= (int) ($pr['interval_count'] ?? 1) ?><?php endif; ?>
              <?php else: ?> one-time<?php endif; ?>
              <?php if (empty($pr['active'])): ?><span class="text-muted"> (inactive)</span><?php endif; ?>
            </li>
            <?php endforeach; ?>
          </ul>
          <?php endif; ?>
        </td>
        <td style="white-space:nowrap">
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm('Archive this product in Stripe?');">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="stripe-archive-product">
            <input type="hidden" name="stripe_archive_product_id" value="<?= htmlspecialchars((string) ($sp['id'] ?? '')) ?>">
            <button type="submit" class="btn-outline btn-sm">Archive product</button>
          </form>
        </td>
      </tr>
      <tr>
        <td colspan="4" style="background:#1a1b26;padding:.5rem">
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="row" style="flex-wrap:wrap;gap:.5rem;align-items:flex-end">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="stripe-rename-product">
            <input type="hidden" name="stripe_rename_product_id" value="<?= htmlspecialchars((string) ($sp['id'] ?? '')) ?>">
            <div><label style="font-size:.8rem">Rename</label><input type="text" name="stripe_rename_product_name" value="<?= htmlspecialchars((string) ($sp['name'] ?? '')) ?>" style="max-width:14rem"></div>
            <button type="submit" class="btn-sm">Save name</button>
          </form>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="row mt-1" style="flex-wrap:wrap;gap:.5rem;align-items:flex-end">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="stripe-create-price">
            <input type="hidden" name="stripe_price_product_id" value="<?= htmlspecialchars((string) ($sp['id'] ?? '')) ?>">
            <div><label style="font-size:.8rem">New price (cents / seat)</label><input type="number" name="stripe_price_unit_cents" min="1" step="1" placeholder="799" style="max-width:6rem"></div>
            <div><label style="font-size:.8rem">Type</label>
              <select name="stripe_price_kind">
                <option value="subscription">Monthly subscription</option>
                <option value="one_time">One-time (perpetual)</option>
              </select>
            </div>
            <button type="submit" class="btn-sm btn-green">Add price</button>
          </form>
          <?php
          $priceRows = $sp['prices'] ?? [];
          if (is_array($priceRows)):
            foreach ($priceRows as $pr):
              if (!is_array($pr) || ($pr['id'] ?? '') === '') { continue; }
              $pid = (string) $pr['id'];
          ?>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline;margin-left:.35rem" onsubmit="return confirm('Archive price <?= htmlspecialchars($pid) ?>? Subscriptions using it keep billing.');">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="stripe-archive-price">
            <input type="hidden" name="stripe_archive_price_id" value="<?= htmlspecialchars($pid) ?>">
            <button type="submit" class="btn-outline btn-sm" style="margin-top:.35rem">Archive <?= htmlspecialchars(substr($pid, 0, 14)) ?>...</button>
          </form>
          <?php
            endforeach;
          endif;
          ?>
        </td>
      </tr>
      <?php endforeach; ?>
      </tbody>
    </table>
    </div>
    <?php else: ?>
    <p class="text-muted mb-1">Click <strong>Load catalog from Stripe</strong> to fetch products and prices.</p>
    <?php endif; ?>

    <h4 class="mt-1">Map catalog prices to store plans</h4>
    <p class="text-muted mb-1" style="font-size:.85rem">Subscription = recurring monthly per seat. Perpetual = one-time per seat. Load the catalog first for dropdowns; you can still paste a <code>price_</code> id manually in the JSON field above if needed.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="stripe-save-price-map">
      <?php
      $mapPlans = [
          'home' => 'Home',
          'small_business' => 'Small Business',
          'enterprise' => 'Enterprise',
      ];
      foreach ($mapPlans as $mid => $mlabel):
          $row = (isset($stripeMapDecoded[$mid]) && is_array($stripeMapDecoded[$mid])) ? $stripeMapDecoded[$mid] : [];
          $curSub = (string) ($row['subscription'] ?? '');
          $curPerm = (string) ($row['perpetual'] ?? '');
      ?>
      <div class="card" style="padding:.75rem;margin-bottom:.75rem">
        <strong><?= htmlspecialchars($mlabel) ?></strong> <span class="text-muted mono" style="font-size:.8rem"><?= htmlspecialchars($mid) ?></span>
        <div class="row mt-1" style="gap:1rem;flex-wrap:wrap">
          <div style="min-width:14rem;flex:1">
            <label>Subscription (monthly)</label>
            <select name="map_<?= htmlspecialchars($mid) ?>_subscription" style="width:100%;max-width:100%"><?= stripe_admin_options_for_map($stripeCatalogProducts, 'subscription', $curSub) ?></select>
          </div>
          <div style="min-width:14rem;flex:1">
            <label>Perpetual (one-time)</label>
            <select name="map_<?= htmlspecialchars($mid) ?>_perpetual" style="width:100%;max-width:100%"><?= stripe_admin_options_for_map($stripeCatalogProducts, 'perpetual', $curPerm) ?></select>
          </div>
        </div>
      </div>
      <?php endforeach; ?>
      <button type="submit" class="btn btn-green">Save price map</button>
    </form>

    <h4 class="mt-1">Create product in Stripe</h4>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="row" style="flex-wrap:wrap;gap:.75rem;align-items:flex-end">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="stripe-create-product">
      <div><label>Name</label><input type="text" name="new_product_name" required placeholder="BSAFE Home" style="min-width:12rem"></div>
      <div><label>Description (optional)</label><input type="text" name="new_product_description" style="min-width:16rem"></div>
      <div><label>Link to plan (metadata)</label>
        <select name="new_product_plan_id">
          <option value="">(none)</option>
          <option value="home">home</option>
          <option value="small_business">small_business</option>
          <option value="enterprise">enterprise</option>
        </select>
      </div>
      <button type="submit" class="btn">Create product</button>
    </form>

    <h4 class="mt-1">Push portal prices to Stripe</h4>
    <p class="text-muted mb-1" style="font-size:.85rem">Uses <strong>Products and pricing</strong> cents. For each selected plan: finds or creates a Stripe product with <code>bsafe_plan_id</code>, creates new subscription and perpetual prices, updates the map, and deactivates previously mapped prices for that plan.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="stripe-push-plans-to-stripe">
      <label class="mr-1"><input type="checkbox" name="push_plan[]" value="home"> Home</label>
      <label class="mr-1"><input type="checkbox" name="push_plan[]" value="small_business"> Small Business</label>
      <label class="mr-1"><input type="checkbox" name="push_plan[]" value="enterprise"> Enterprise</label>
      <p class="mt-1 mb-0"><button type="submit" class="btn btn-green" onclick="return confirm('Create new Stripe prices and update the price map for selected plans?');">Push selected plans to Stripe</button></p>
    </form>
  </div>
  <?php endif; ?>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'sales'): ?>
  <?php
  $salesFrom = $_GET['sales_from'] ?? '';
  $salesTo = $_GET['sales_to'] ?? '';
  $salesOpts = [];
  if ($salesFrom !== '') $salesOpts['fromDate'] = strlen($salesFrom) === 10 ? $salesFrom . 'T00:00:00.000Z' : $salesFrom;
  if ($salesTo !== '') $salesOpts['toDate'] = strlen($salesTo) === 10 ? $salesTo . 'T23:59:59.999Z' : $salesTo;
  $salesPayments = $store->listPayments($salesOpts);
  $salesTotalCents = 0;
  $salesByCountry = [];
  foreach ($salesPayments as $p) {
      $salesTotalCents += (int) ($p['amountCents'] ?? 0);
      $c = $p['country'] ?? 'Unknown';
      $salesByCountry[$c] = ($salesByCountry[$c] ?? 0) + (int) ($p['amountCents'] ?? 0);
  }
  $salesTotalFormatted = '$' . number_format($salesTotalCents / 100, 2);
  $salesProductsUrl = $adminBaseUrl . '/products?sub=sales';
  ?>
  <div class="card">
    <h3>Sales report</h3>
    <p class="text-muted mb-1">Purchases by date range. Stripe captures country from billing address. Use for tax reports, quarterly and yearly summaries.</p>
    <form method="get" action="<?= htmlspecialchars($salesProductsUrl) ?>" class="row sales-report-form">
      <div>
        <label for="salesFrom">From (date)</label>
        <input id="salesFrom" name="sales_from" type="date" value="<?= htmlspecialchars($salesFrom) ?>">
      </div>
      <div>
        <label for="salesTo">To (date)</label>
        <input id="salesTo" name="sales_to" type="date" value="<?= htmlspecialchars($salesTo) ?>">
      </div>
      <div class="sales-report-run-wrap">
        <label class="sales-report-run-label">&nbsp;</label>
        <button type="submit" class="btn btn-green sales-report-run-btn">Run report</button>
      </div>
    </form>
    <p class="mt-1 sales-preset-wrap">
      <a href="<?= htmlspecialchars($salesProductsUrl . '&sales_from=' . urlencode(date('Y-m-d', strtotime('-7 days'))) . '&sales_to=' . urlencode(date('Y-m-d'))) ?>" class="btn btn-outline btn-sm sales-preset">Last 7 days</a>
      <a href="<?= htmlspecialchars($salesProductsUrl . '&sales_from=' . urlencode(date('Y-m-d', strtotime('-30 days'))) . '&sales_to=' . urlencode(date('Y-m-d'))) ?>" class="btn btn-outline btn-sm sales-preset">Last 30 days</a>
      <a href="<?= htmlspecialchars($salesProductsUrl . '&sales_from=' . urlencode(date('Y-m-d', strtotime('-3 months'))) . '&sales_to=' . urlencode(date('Y-m-d'))) ?>" class="btn btn-outline btn-sm sales-preset">Last quarter</a>
      <a href="<?= htmlspecialchars($salesProductsUrl . '&sales_from=' . urlencode(date('Y-m-d', strtotime('-1 year'))) . '&sales_to=' . urlencode(date('Y-m-d'))) ?>" class="btn btn-outline btn-sm sales-preset">Last year</a>
      <a href="<?= htmlspecialchars($salesProductsUrl) ?>" class="btn btn-outline btn-sm sales-preset">All time</a>
    </p>
    <style>
    .sales-report-form { flex-wrap: wrap; gap: .5rem; align-items: flex-end; }
    .sales-report-run-wrap { display: flex; flex-direction: column; justify-content: flex-end; }
    .sales-report-run-wrap .sales-report-run-label { display: block; margin-top: .5rem; margin-bottom: .2rem; height: 1.02rem; font-size: .85rem; line-height: 1; }
    .sales-report-run-wrap .sales-report-run-btn { margin-top: 0; height: 2.5rem; padding: 0 1.25rem; display: inline-flex; align-items: center; justify-content: center; box-sizing: border-box; }
    .sales-preset { padding: .2rem .45rem; font-size: .8rem; line-height: 1.3; }
    .sales-preset-wrap .sales-preset { margin-right: .35rem; margin-bottom: .2rem; }
    </style>
    <p class="mt-1">
      <strong>Total:</strong> <?= htmlspecialchars($salesTotalFormatted) ?> (<?= count($salesPayments) ?> payments)
    </p>
    <?php if (!empty($salesByCountry)): ?>
    <h4 class="mt-1">By country</h4>
    <table>
      <thead><tr><th>Country</th><th>Amount</th></tr></thead>
      <tbody>
      <?php foreach ($salesByCountry as $country => $cents): ?>
      <tr><td><?= htmlspecialchars($country) ?></td><td>$<?= number_format($cents / 100, 2) ?></td></tr>
      <?php endforeach; ?>
      </tbody>
    </table>
    <?php endif; ?>
    <h4 class="mt-2">Payments</h4>
    <div class="overflow-auto">
    <table>
      <thead><tr><th>Date</th><th>Email</th><th>Plan</th><th>Amount</th><th>Provider</th><th>Country</th></tr></thead>
      <tbody>
      <?php foreach ($salesPayments as $p): ?>
      <tr>
        <td style="white-space:nowrap" data-created-at="<?= htmlspecialchars($p['createdAt'] ?? '') ?>"><?= htmlspecialchars(substr($p['createdAt'] ?? '', 0, 19)) ?></td>
        <td><?= htmlspecialchars($p['email'] ?? '') ?></td>
        <td><?= htmlspecialchars($p['planId'] ?? '') ?></td>
        <td>$<?= number_format(($p['amountCents'] ?? 0) / 100, 2) ?> <?= htmlspecialchars($p['currency'] ?? '') ?></td>
        <td><?= htmlspecialchars($p['provider'] ?? '') ?></td>
        <td><?= htmlspecialchars($p['country'] ?? '-') ?></td>
      </tr>
      <?php endforeach; ?>
      <?php if (empty($salesPayments)): ?>
      <tr><td colspan="6" class="text-muted">No payments in this range.</td></tr>
      <?php endif; ?>
      </tbody>
    </table>
    </div>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'pricing'): ?>
  <?php
  $productPricingRaw = $store->getSiteSetting('product_pricing') ?: '';
  $productPricing = [];
  if ($productPricingRaw !== '') {
      $decoded = json_decode($productPricingRaw, true);
      if (is_array($decoded)) $productPricing = $decoded;
  }
  $productPlans = [
      'home' => ['name' => 'Home', 'description' => 'Small setup. Full features.', 'priceCents' => 799, 'priceCentsPerpetual' => 48000],
      'small_business' => ['name' => 'Small Business', 'description' => 'Higher seat limits for growing teams.', 'priceCents' => 699, 'priceCentsPerpetual' => 42000],
      'enterprise' => ['name' => 'Enterprise', 'description' => 'High volume. Full features.', 'priceCents' => 599, 'priceCentsPerpetual' => 36000],
  ];
  foreach ($productPlans as $id => $defaults) {
      $ov = $productPricing[$id] ?? [];
      $productPlans[$id]['description'] = isset($ov['description']) && $ov['description'] !== '' ? (string) $ov['description'] : $defaults['description'];
      $productPlans[$id]['priceCents'] = isset($ov['priceCents']) && is_numeric($ov['priceCents']) ? (int) $ov['priceCents'] : $defaults['priceCents'];
      $productPlans[$id]['priceCentsPerpetual'] = isset($ov['priceCentsPerpetual']) && is_numeric($ov['priceCentsPerpetual']) ? (int) $ov['priceCentsPerpetual'] : $defaults['priceCentsPerpetual'];
  }
  ?>
  <div class="card">
    <h3>Public store checkout</h3>
    <p class="text-muted mb-1">By default, customers only see <strong>one-time (perpetual)</strong> purchase on the public store. Subscription prices below still save for when you want them; Stripe mapping in Billing is unchanged.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-store-offer-subscriptions">
      <label style="display:flex;align-items:flex-start;gap:.5rem;cursor:pointer;max-width:42rem;margin-top:.75rem">
        <input type="checkbox" name="store_offer_subscriptions" value="1" <?= ($store->getSiteSetting('store_offer_subscriptions') === '1') ? 'checked' : '' ?> style="width:auto;margin:.15rem 0 0 0;flex-shrink:0">
        <span>Show <strong>monthly subscription</strong> as an option on the public store (customers can choose subscription or one-time)</span>
      </label>
      <button type="submit" class="btn mt-1">Save store checkout mode</button>
    </form>
  </div>
  <div class="card">
    <h3>Products and pricing</h3>
    <p class="text-muted mb-1">Set description and prices for Home, Small Business, and Enterprise. Subscription is the recurring price (cents, e.g. 799 = $7.99). Outright is the one-time perpetual price (cents, e.g. 48000 = $480.00). These values are used on the store and at checkout.</p>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="save-product-pricing">
      <?php foreach ($productPlans as $planId => $p): ?>
      <div class="card" style="margin-bottom:1rem; padding:1rem;">
        <h4 style="margin-top:0"><?= htmlspecialchars($p['name']) ?></h4>
        <label>Description</label>
        <textarea name="product_<?= htmlspecialchars($planId) ?>_description" rows="3" style="width:100%;max-width:32rem"><?= htmlspecialchars($p['description']) ?></textarea>
        <div class="row" style="margin-top:.75rem;gap:1rem;">
          <div>
            <label>Subscription price (cents)</label>
            <input type="number" name="product_<?= htmlspecialchars($planId) ?>_price_cents" value="<?= (int) $p['priceCents'] ?>" min="0" step="1" placeholder="799" style="max-width:8rem">
            <span class="text-muted" style="font-size:.85rem"> e.g. 799 = $7.99</span>
          </div>
          <div>
            <label>Outright price (cents)</label>
            <input type="number" name="product_<?= htmlspecialchars($planId) ?>_price_perpetual_cents" value="<?= (int) $p['priceCentsPerpetual'] ?>" min="0" step="1" placeholder="48000" style="max-width:8rem">
            <span class="text-muted" style="font-size:.85rem"> e.g. 48000 = $480.00</span>
          </div>
        </div>
      </div>
      <?php endforeach; ?>
      <button type="submit" class="btn">Save product pricing</button>
    </form>
  </div>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'analytics'): ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'overview'): ?>
  <p class="text-muted mb-1">Hourly rollups from the licensing portal: page views (GET HTML), blocked attempts, downloads, and logged errors. Not full HTTP or API traffic.</p>
  <div class="analytics-grid">
    <div class="analytics-section">
      <div class="card">
        <h3>Activity over time</h3>
        <p class="text-muted mb-1">Page views, attacks, downloads, and errors by hour (UTC).</p>
        <div class="analytics-range">
          <button type="button" class="btn-outline btn-sm analytics-range-btn active" data-hours="24">24h</button>
          <button type="button" class="btn-outline btn-sm analytics-range-btn" data-hours="72">3 days</button>
          <button type="button" class="btn-outline btn-sm analytics-range-btn" data-hours="168">7 days</button>
        </div>
        <div id="trafficChart" class="analytics-chart hydrate-pending" aria-label="Traffic chart"><span class="bsafe-spinner"></span> Loading...</div>
      </div>
    </div>
    <div class="analytics-section">
      <div class="card">
        <h3>Summary</h3>
        <div id="analyticsSummary" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
      </div>
      <div class="card analytics-error-section">
        <h3>Recent errors</h3>
        <p class="text-muted mb-1">Latest logged application or handler errors.</p>
        <div id="analyticsRecentErrors" class="analytics-error-list hydrate-pending" aria-live="polite"><span class="bsafe-spinner"></span> Loading...</div>
      </div>
      <div class="card analytics-error-section">
        <h3>Recent blocked attempts</h3>
        <p class="text-muted mb-1">Latest recorded attack or blocked access events.</p>
        <div id="analyticsRecentAttacks" class="analytics-error-list hydrate-pending" aria-live="polite"><span class="bsafe-spinner"></span> Loading...</div>
      </div>
      <div class="card">
        <h3>Site health</h3>
        <p class="text-muted mb-1">Full searchable event log and filters are under Logs.</p>
        <a href="<?= htmlspecialchars($adminBaseUrl) ?>/logs" class="btn-outline btn-sm mt-1">Open Logs</a>
      </div>
      <div class="card">
        <h3>Email report</h3>
        <p class="text-muted mb-1">Email an activity summary for the selected period.</p>
        <form method="post" action="<?= htmlspecialchars($adminAction) ?>" class="mt-1">
          <?= $adminCsrfField ?>
          <input type="hidden" name="action" value="send-analytics-report">
          <div class="form-row">
            <label for="report-email">Email</label>
            <input type="email" id="report-email" name="report_email" placeholder="you@example.com" required>
          </div>
          <div class="form-row">
            <label for="report-range">Time frame</label>
            <select id="report-range" name="report_range_days">
              <option value="7">Last 7 days</option>
              <option value="30" selected>Last 30 days</option>
              <option value="90">Last 90 days</option>
            </select>
          </div>
          <button type="submit" class="btn btn-sm mt-1">Send report now</button>
        </form>
      </div>
    </div>
  </div>
  <?php endif; ?>
  <?php endif; ?>

  <?php if ($adminSection === 'resellers'): ?>
  <?php
  try {
      require_once __DIR__ . '/reseller.php';
      $resellerPath = $dataDir . DIRECTORY_SEPARATOR . 'reseller_applications.json';
      $resellerApplications = [];
      if (is_file($resellerPath)) {
          $raw = @file_get_contents($resellerPath);
          if ($raw !== false) {
              $decoded = json_decode($raw, true);
              if (is_array($decoded)) {
                  $resellerApplications = array_reverse($decoded);
              }
          }
      }
      $resellerAccounts = reseller_list_accounts($dataDir);
      $resellerEmails = is_array($resellerAccounts) ? array_column($resellerAccounts, 'email') : [];
      $plansWithPrice = array_filter($plans, fn ($p) => isset($p['priceCents']) && $p['priceCents'] > 0);
  } catch (Throwable $e) {
      $resellerApplications = [];
      $resellerAccounts = [];
      $resellerEmails = [];
      $plansWithPrice = [];
      error_log('BSAFE Admin resellers error: ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
  }
  $resellerApplications = $resellerApplications ?? [];
  $resellerAccounts = $resellerAccounts ?? [];
  $plansWithPrice = $plansWithPrice ?? [];
  $resellerEditId = isset($_GET['edit']) ? trim((string) $_GET['edit']) : '';
  $resellerEditAccount = null;
  if ($resellerEditId !== '') {
      foreach ($resellerAccounts as $ra) {
          if (($ra['id'] ?? '') === $resellerEditId) {
              $resellerEditAccount = $ra;
              break;
          }
      }
  }
  ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'calculator'): ?>
  <div class="card">
    <h3>Price calculator</h3>
    <p class="text-muted mb-1">Compute reseller price from list price and discount %, or discount % from target price. Use for setting reseller tiers.</p>
    <form method="get" action="<?= htmlspecialchars($adminBaseUrl) ?>/resellers" class="row" style="flex-wrap:wrap;gap:.5rem;align-items:flex-end">
      <div><label for="calc_list_cents">List price (cents)</label><input id="calc_list_cents" name="calc_list" type="number" value="<?= htmlspecialchars($_GET['calc_list'] ?? '799') ?>" style="width:6rem"></div>
      <div><label for="calc_discount">Discount %</label><input id="calc_discount" name="calc_discount" type="number" value="<?= htmlspecialchars($_GET['calc_discount'] ?? '') ?>" style="width:4rem" placeholder="30"></div>
      <div><label for="calc_price">Target price (cents)</label><input id="calc_price" name="calc_price" type="number" value="<?= htmlspecialchars($_GET['calc_price'] ?? '') ?>" style="width:6rem" placeholder="559"></div>
      <button type="submit" name="calc_mode" value="from_discount" class="btn btn-sm">Price from discount</button>
      <button type="submit" name="calc_mode" value="from_price" class="btn btn-sm">Discount from price</button>
    </form>
    <?php
    $calcMode = $_GET['calc_mode'] ?? '';
    $calcList = isset($_GET['calc_list']) ? (int) $_GET['calc_list'] : 0;
    $calcDiscount = isset($_GET['calc_discount']) && $_GET['calc_discount'] !== '' ? (int) $_GET['calc_discount'] : null;
    $calcPrice = isset($_GET['calc_price']) && $_GET['calc_price'] !== '' ? (int) $_GET['calc_price'] : null;
    if ($calcMode === 'from_discount' && $calcList > 0 && $calcDiscount !== null && $calcDiscount >= 0 && $calcDiscount <= 100): ?>
    <p class="mt-1 text-muted">Reseller price: <?= (int) round($calcList * (1 - $calcDiscount / 100)) ?> cents ($<?= number_format(round($calcList * (1 - $calcDiscount / 100)) / 100, 2) ?>). Discount: <?= $calcDiscount ?>%</p>
    <?php elseif ($calcMode === 'from_price' && $calcList > 0 && $calcPrice !== null && $calcPrice >= 0): ?>
    <p class="mt-1 text-muted">Reseller price: <?= $calcPrice ?> cents ($<?= number_format($calcPrice / 100, 2) ?>). Discount: <?= (int) round((1 - $calcPrice / $calcList) * 100) ?>%</p>
    <?php endif; ?>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'applications'): ?>
  <div class="card mt-2">
    <h3>Reseller applications</h3>
    <p class="text-muted mb-1">Applications from the <a href="<?= $basePath ?>/reseller-signup">reseller signup page</a>. Click Create reseller account to approve and generate an API key for programmatic purchases.</p>
    <a href="<?= $adminBaseUrl ?>/resellers" class="btn btn-outline btn-sm mb-1">Refresh</a>
    <table>
      <thead><tr><th>Date</th><th>Company</th><th>Contact</th><th>Email</th><th>Country</th><th>Volume</th><th>Channels</th><th></th></tr></thead>
      <tbody>
      <?php foreach ($resellerApplications as $a): ?>
      <?php $hasAccount = in_array($a['email'] ?? '', $resellerEmails, true); ?>
      <tr>
        <td style="white-space:nowrap" data-created-at="<?= htmlspecialchars($a['createdAt'] ?? '') ?>"><?= htmlspecialchars(substr($a['createdAt'] ?? '', 0, 10)) ?></td>
        <td><?= htmlspecialchars($a['company'] ?? '') ?></td>
        <td><?= htmlspecialchars($a['contactName'] ?? '') ?></td>
        <td><a href="mailto:<?= htmlspecialchars($a['email'] ?? '') ?>"><?= htmlspecialchars($a['email'] ?? '') ?></a></td>
        <td><?= htmlspecialchars($a['country'] ?? '') ?></td>
        <td><?= htmlspecialchars($a['expectedVolume'] ?? '-') ?></td>
        <td><?= htmlspecialchars($a['salesChannels'] ?? '-') ?></td>
        <td>
          <?php if ($hasAccount): ?>
          <span class="text-muted">Account exists</span>
          <?php else: ?>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="create-reseller-account">
            <input type="hidden" name="application_id" value="<?= htmlspecialchars($a['id'] ?? '') ?>">
            <input type="hidden" name="email" value="<?= htmlspecialchars($a['email'] ?? '') ?>">
            <input type="hidden" name="company_name" value="<?= htmlspecialchars($a['company'] ?? '') ?>">
            <input type="number" name="price_cents_override" placeholder="cents" style="width:5rem" title="Optional price override (cents/seat)">
            <button type="submit" class="btn btn-sm">Create reseller account</button>
          </form>
          <?php endif; ?>
        </td>
      </tr>
      <?php endforeach; ?>
      <?php if (empty($resellerApplications)): ?>
      <tr><td colspan="8" class="text-muted">No reseller applications yet.</td></tr>
      <?php endif; ?>
      </tbody>
    </table>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'nonprofit-apps'): ?>
  <?php
  $npPath = $dataDir . DIRECTORY_SEPARATOR . 'nonprofit_applications.json';
  $nonprofitApplications = [];
  if (is_file($npPath)) {
      $raw = @file_get_contents($npPath);
      if ($raw !== false) {
          $decoded = json_decode($raw, true);
          if (is_array($decoded)) {
              $nonprofitApplications = array_reverse($decoded);
          }
      }
  }
  ?>
  <div class="card mt-2">
    <h3>Nonprofit applications</h3>
    <p class="text-muted mb-1">Applications from the <a href="<?= $basePath ?>/nonprofit-signup">nonprofit signup page</a>. Review and create licenses manually for approved nonprofits.</p>
    <table>
      <thead><tr><th>Date</th><th>Organization</th><th>Contact</th><th>Email</th><th>Country</th><th>Notes</th><th></th></tr></thead>
      <tbody>
      <?php foreach ($nonprofitApplications as $a): ?>
      <tr>
        <td style="white-space:nowrap" data-created-at="<?= htmlspecialchars($a['createdAt'] ?? '') ?>"><?= htmlspecialchars(substr($a['createdAt'] ?? '', 0, 10)) ?></td>
        <td><?= htmlspecialchars($a['orgName'] ?? '') ?></td>
        <td><?= htmlspecialchars($a['contactName'] ?? '') ?></td>
        <td><a href="mailto:<?= htmlspecialchars($a['email'] ?? '') ?>"><?= htmlspecialchars($a['email'] ?? '') ?></a></td>
        <td><?= htmlspecialchars($a['country'] ?? '') ?></td>
        <td style="max-width:200px;overflow:hidden;text-overflow:ellipsis" title="<?= htmlspecialchars($a['notes'] ?? '') ?>"><?= htmlspecialchars(mb_substr($a['notes'] ?? '', 0, 80)) ?><?= mb_strlen($a['notes'] ?? '') > 80 ? '...' : '' ?></td>
        <td>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="approve-nonprofit">
            <input type="hidden" name="email" value="<?= htmlspecialchars($a['email'] ?? '') ?>">
            <input type="hidden" name="org_name" value="<?= htmlspecialchars($a['orgName'] ?? '') ?>">
            <button type="submit" class="btn btn-sm">Approve nonprofit</button>
          </form>
        </td>
      </tr>
      <?php endforeach; ?>
      <?php if (empty($nonprofitApplications)): ?>
      <tr><td colspan="7" class="text-muted">No nonprofit applications yet.</td></tr>
      <?php endif; ?>
      </tbody>
    </table>
  </div>
  <?php endif; ?>
  <?php if ($resellerEditAccount && (empty($adminSubTabs) || ($adminSub ?? '') === 'accounts')): ?>
  <div class="card mt-2">
    <h3>Edit reseller pricing: <?= htmlspecialchars($resellerEditAccount['email'] ?? '') ?></h3>
    <form method="post" action="<?= htmlspecialchars($adminAction) ?>">
      <?= $adminCsrfField ?>
      <input type="hidden" name="action" value="update-reseller-pricing">
      <input type="hidden" name="account_id" value="<?= htmlspecialchars($resellerEditAccount['id'] ?? '') ?>">
      <div class="row mt-1"><div><label for="edit_price_override">Single price override (cents/seat)</label><input id="edit_price_override" type="number" name="price_cents_override" value="<?= htmlspecialchars((string) ($resellerEditAccount['priceCentsOverride'] ?? '')) ?>" placeholder="e.g. 559"></div></div>
      <?php foreach ($plansWithPrice as $p): ?>
      <div class="row mt-1"><div><label for="edit_plan_<?= htmlspecialchars($p['id']) ?>"><?= htmlspecialchars($p['name']) ?> (list: <?= (int) $p['priceCents'] ?>c)</label><input id="edit_plan_<?= htmlspecialchars($p['id']) ?>" type="number" name="price_overrides[<?= htmlspecialchars($p['id']) ?>]" value="<?= htmlspecialchars((string) (($resellerEditAccount['priceOverrides'] ?? [])[$p['id']] ?? '')) ?>" placeholder="<?= (int) $p['priceCents'] ?>"></div></div>
      <?php endforeach; ?>
      <div style="margin-top:1rem"><button type="submit" class="btn btn-green">Save pricing</button> <a href="<?= htmlspecialchars($adminBaseUrl) ?>/resellers" class="btn">Cancel</a></div>
    </form>
  </div>
  <?php endif; ?>
  <?php if (empty($adminSubTabs) || ($adminSub ?? '') === 'accounts'): ?>
  <div class="card mt-2">
    <h3>Reseller accounts</h3>
    <p class="text-muted mb-1">Approved resellers with API keys. They can call POST /api/reseller/purchase with X-Api-Key header to create licenses. Use Regenerate key if a key is compromised.</p>
    <table>
      <thead><tr><th>Email</th><th>Company</th><th>Tier</th><th>Pricing</th><th>API key</th><th>Created</th><th></th></tr></thead>
      <tbody>
      <?php foreach ($resellerAccounts as $ac): ?>
      <?php
      $pricingDisplay = '-';
      if (!empty($ac['priceOverrides'])) {
          $pricingDisplay = 'Per-plan';
      } elseif (isset($ac['priceCentsOverride']) && $ac['priceCentsOverride'] !== null) {
          $pricingDisplay = (int) $ac['priceCentsOverride'] . 'c/seat';
      }
      $tier = max(1, min(3, (int) ($ac['tier'] ?? 1)));
      $tierDiscount = [1 => '20%', 2 => '30%', 3 => '40%'][$tier] ?? '20%';
      $totalSales = (int) ($ac['totalSalesCents'] ?? 0);
      ?>
      <tr>
        <td><a href="mailto:<?= htmlspecialchars($ac['email'] ?? '') ?>"><?= htmlspecialchars($ac['email'] ?? '') ?></a></td>
        <td><?= htmlspecialchars($ac['companyName'] ?? '-') ?></td>
        <td>Tier <?= $tier ?> (<?= $tierDiscount ?> off)<br><span class="text-muted" style="font-size:.8rem">$<?= number_format($totalSales / 100, 0) ?> total</span></td>
        <td><?= htmlspecialchars($pricingDisplay) ?></td>
        <td><code><?= htmlspecialchars($ac['apiKeyPrefix'] ?? '') ?></code></td>
        <td data-created-at="<?= htmlspecialchars($ac['createdAt'] ?? '') ?>"><?= htmlspecialchars(substr($ac['createdAt'] ?? '', 0, 10)) ?></td>
        <td>
          <a href="<?= htmlspecialchars($adminBaseUrl) ?>/resellers?edit=<?= urlencode($ac['id'] ?? '') ?>" class="btn btn-sm btn-outline">Edit pricing</a>
          <form method="post" action="<?= htmlspecialchars($adminAction) ?>" style="display:inline" onsubmit="return confirm('Regenerate API key? The old key will stop working immediately.');">
            <?= $adminCsrfField ?>
            <input type="hidden" name="action" value="regenerate-reseller-key">
            <input type="hidden" name="account_id" value="<?= htmlspecialchars($ac['id'] ?? '') ?>">
            <button type="submit" class="btn btn-sm">Regenerate key</button>
          </form>
        </td>
      </tr>
      <?php endforeach; ?>
      <?php if (empty($resellerAccounts)): ?>
      <tr><td colspan="6" class="text-muted">No reseller accounts yet.</td></tr>
      <?php endif; ?>
      </tbody>
    </table>
  </div>
  <?php endif; ?>
  <?php endif; ?>
</div>
