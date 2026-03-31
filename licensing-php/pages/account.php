<?php
/** Account page. Data loaded via JS from /api/account/overview. */
$base = $basePath ?? '';
?>
<div class="wrap">
  <h1>My Account</h1>
  <p class="subtitle">Manage your profile, licenses, activations, and security. Each area is grouped below in tabs, similar to the Admin console.</p>
  <div id="noauth" class="msg msg-error hidden">Not signed in. <a href="<?= $base ?>/login?redirect=<?= urlencode($base . '/account') ?>" style="color:#fca5a5">Sign in</a> first.</div>
  <div id="authed" class="hidden">
    <nav class="admin-tabs account-tabs" role="tablist" aria-label="Account sections">
      <a href="#profile" class="account-tab-link admin-tab-active" data-account-tab="profile" role="tab" aria-selected="true" aria-controls="account-panel-profile" id="tab-label-profile">Profile</a>
      <a href="#licensing" class="account-tab-link" data-account-tab="licensing" role="tab" aria-selected="false" aria-controls="account-panel-licensing" id="tab-label-licensing">Licensing</a>
      <a href="#devices" class="account-tab-link" data-account-tab="devices" role="tab" aria-selected="false" aria-controls="account-panel-devices" id="tab-label-devices">Devices</a>
      <a href="#manager" class="account-tab-link" data-account-tab="manager" role="tab" aria-selected="false" aria-controls="account-panel-manager" id="tab-label-manager">BSAFE Manager</a>
      <a href="#recovery" class="account-tab-link" data-account-tab="recovery" role="tab" aria-selected="false" aria-controls="account-panel-recovery" id="tab-label-recovery">Recovery</a>
      <a href="#security" class="account-tab-link" data-account-tab="security" role="tab" aria-selected="false" aria-controls="account-panel-security" id="tab-label-security">Security</a>
    </nav>

    <div id="account-panel-profile" class="account-tab-panel" role="tabpanel" aria-labelledby="tab-label-profile" aria-hidden="false">
    <div class="card">
      <h3>Profile</h3>
      <div class="row">
        <div><label for="fullName">Full name</label><input id="fullName"></div>
        <div><label for="company">Company</label><input id="company"></div>
      </div>
      <div class="row mt-1">
        <div><label for="currentEmail">Current email</label><input id="currentEmail" readonly></div>
      </div>
      <label class="mt-1"><input id="mfa" type="checkbox" style="width:auto;display:inline;margin-right:.4rem">Enable email MFA</label>
      <div class="row mt-1">
        <div><label for="timezone">Timezone</label><select id="timezone"></select></div>
        <div><label for="dateLocale">Date format</label><select id="dateLocale">
          <option value="">Browser default</option>
          <option value="en-AU">Australia (dd/mm/yyyy)</option>
          <option value="en-GB">UK (dd/mm/yyyy)</option>
          <option value="en-US">US (mm/dd/yyyy)</option>
          <option value="en-CA">Canada (dd/mm/yyyy)</option>
          <option value="de-DE">Germany (dd.mm.yyyy)</option>
          <option value="fr-FR">France (dd/mm/yyyy)</option>
          <option value="ja-JP">Japan (yyyy/mm/dd)</option>
        </select></div>
      </div>
      <p class="text-muted mt-1" style="font-size:.85rem">Times use your timezone. Date order comes from Date format below, or Browser default (your browser language). If you leave Browser default, Australia and NZ timezones use dd/mm/yyyy-style order.</p>
      <button id="saveProfileBtn">Save profile</button>
      <p class="text-muted mt-1" style="font-size:.9rem"><a href="<?= $base ?>/refund-policy" target="_blank" rel="noopener">Refund policy</a> &middot; <a href="<?= $base ?>/user-agreement" target="_blank" rel="noopener">User Agreement</a></p>
    </div>
    <div id="resellerCard" class="card hidden" style="border-left:4px solid #7aa2f7">
      <h3>Reseller account</h3>
      <div id="resellerCardBody" class="text-muted"></div>
      <p class="mt-1"><a id="resellerFaqLink" href="">Reseller FAQ</a> - discount tiers and how to qualify for better rates.</p>
    </div>
    </div>

    <div id="account-panel-licensing" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-licensing" aria-hidden="true">
    <div class="card">
      <h3>Licenses</h3>
      <div id="licList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    <div id="billingPortalCard" class="card hidden">
      <h3>Subscription &amp; billing</h3>
      <p class="text-muted mb-1">Open Stripe&apos;s secure customer portal to update your payment method, download invoices, or <strong>cancel your subscription</strong>. You keep access until the end of the billing period you already paid for.</p>
      <button type="button" id="billingPortalBtn">Manage subscription &amp; payment methods</button>
      <span id="billingPortalStatus" class="text-muted" style="margin-left:.5rem"></span>
    </div>
    </div>

    <div id="account-panel-devices" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-devices" aria-hidden="true">
    <div class="card">
      <h3>Machines</h3>
      <div id="machList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    <div class="card">
      <h3>Linked identities</h3>
      <div id="idList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    </div>

    <div id="account-panel-manager" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-manager" aria-hidden="true">
    <div class="card">
      <h3>BSAFE Manager connection</h3>
      <p class="text-muted mb-1">Each on-prem BSAFE Manager that should show your licensing overview needs a pair of values (similar to Microsoft Entra): a <strong>manager app ID</strong> (<code>bsapp_</code>…) and a one-time <strong>manager key</strong> (<code>bsm_</code>…). In the Manager, open <strong>Settings</strong> and paste both under the licensing portal section. You can see the app ID again in the table below; the secret key is shown only once. Revoke a row if a manager is decommissioned or exposed. Up to 20 pairs per account.</p>
      <div class="row">
        <div><label for="mgrKeyLabel">Label (optional)</label><input id="mgrKeyLabel" type="text" placeholder="e.g. HQ backup server" maxlength="120" autocomplete="off"></div>
      </div>
      <button type="button" id="mgrKeyCreateBtn">Generate connection key</button>
      <div id="mgrKeyNewWrap" class="hidden mt-1" style="word-break:break-all">
        <p class="mb-1"><strong>Copy both values into BSAFE Manager now.</strong> The manager key is shown only once.</p>
        <p class="mb-1">Manager app ID: <code id="mgrKeyNewAppVal"></code> <button type="button" class="btn-outline btn-sm" id="mgrKeyCopyAppBtn">Copy</button></p>
        <p class="mb-0">Manager key: <code id="mgrKeyNewKeyVal"></code> <button type="button" class="btn-outline btn-sm" id="mgrKeyCopyKeyBtn">Copy</button></p>
      </div>
      <p id="mgrKeyStatus" class="text-muted mt-1" style="font-size:.9rem"></p>
      <h4 class="mt-1" style="font-size:1rem">Active keys</h4>
      <div id="mgrKeyList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    </div>

    <div id="account-panel-recovery" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-recovery" aria-hidden="true">
    <div class="card">
      <h3>Emergency token</h3>
      <p class="text-muted mb-1">Generate a repo-bound file for WinPE or air-gapped preload (<code>license-load-emergency</code>). Store as <code>bsafe-emergency.token</code> (e.g. in the repo root). Restore and read-only recovery do not require this file. No expiry, no usage limit.</p>
      <div class="row">
        <div><label for="emgLicenseId">License</label><select id="emgLicenseId"></select></div>
        <div><label for="emgRepoPath">Repo path</label><input id="emgRepoPath" placeholder="E:\backups or /mnt/backup"></div>
      </div>
      <button id="emgTokenBtn">Generate and download</button>
      <span id="emgTokenStatus" class="text-muted" style="margin-left:.5rem"></span>
    </div>
    </div>

    <div id="account-panel-security" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-security" aria-hidden="true">
    <div class="card">
      <h3>Change password</h3>
      <label for="currentPw">Current password</label>
      <div class="pw-wrap"><input id="currentPw" type="password" placeholder="Enter current password" autocomplete="current-password" maxlength="256"></div>
      <label for="newPw">New password</label>
      <div class="pw-wrap"><input id="newPw" type="password" placeholder="Min 8 chars, upper, lower, digit" autocomplete="new-password" maxlength="256"></div>
      <label for="newPw2">Confirm new password</label>
      <div class="pw-wrap"><input id="newPw2" type="password" placeholder="Repeat new password"></div>
      <button id="changePwBtn">Update password</button>
      <p class="text-muted mt-1">Use a strong password (8+ chars, upper, lower, digit).</p>
    </div>
    <div class="card" style="border-color:#dc2626">
      <h3 style="color:#dc2626">Delete account</h3>
      <p class="text-muted mb-1">Permanently delete your account and all associated data (licenses, machines, profile). This cannot be undone.</p>
      <label for="delPw">Confirm your password to delete</label>
      <div class="pw-wrap" style="max-width:20rem"><input id="delPw" type="password" placeholder="Enter your password"></div>
      <button id="deleteAccountBtn" style="background:#dc2626;margin-top:.5rem">Delete my account</button>
    </div>
    </div>

    <div id="upgrade-modal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.6);display:none;align-items:center;justify-content:center;z-index:1000">
      <div class="card" style="max-width:28rem;margin:1rem">
        <h3>Upgrade or change plan</h3>
        <p class="text-muted mb-1">Upgrade to a higher plan or convert your subscription to perpetual. Cannot change perpetual back to subscription.</p>
        <div id="upgrade-form">
          <label for="upgrade-new-plan">New plan</label>
          <select id="upgrade-new-plan"></select>
          <label for="upgrade-new-type">License type</label>
          <select id="upgrade-new-type">
            <option value="perpetual">Perpetual (one-time)</option>
            <option value="subscription">Subscription (monthly, auto-renew)</option>
          </select>
          <label for="upgrade-seats">Seats</label>
          <input type="number" id="upgrade-seats" min="1" max="500" value="1">
          <label for="upgrade-payment">Payment method</label>
          <select id="upgrade-payment">
            <option value="card">Card</option>
            <option value="paypal">PayPal</option>
          </select>
          <p id="upgrade-price" class="text-muted mt-1"></p>
          <div style="margin-top:1rem;display:flex;gap:.5rem">
            <button type="button" id="upgrade-pay-btn" class="btn">Pay and upgrade</button>
            <button type="button" id="upgrade-cancel" class="btn-outline">Cancel</button>
          </div>
        </div>
      </div>
    </div>
  </div>
</div>
<?php
$GLOBALS['account_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var ACCOUNT_TAB_KEYS = { profile: 1, licensing: 1, devices: 1, manager: 1, recovery: 1, security: 1 };
  function applyAccountTabFromHash() {
    var raw = (typeof location !== 'undefined' && location.hash) ? String(location.hash).replace(/^#/, '') : '';
    var key = ACCOUNT_TAB_KEYS[raw] ? raw : 'profile';
    var panels = document.querySelectorAll('.account-tab-panel');
    var tabs = document.querySelectorAll('.account-tab-link');
    var pi, p, j, t, tk;
    for (pi = 0; pi < panels.length; pi++) {
      p = panels[pi];
      if (p.id === 'account-panel-' + key) {
        p.classList.remove('hidden');
        p.setAttribute('aria-hidden', 'false');
      } else {
        p.classList.add('hidden');
        p.setAttribute('aria-hidden', 'true');
      }
    }
    for (j = 0; j < tabs.length; j++) {
      t = tabs[j];
      tk = String(t.getAttribute('href') || '').replace(/^#/, '');
      if (tk === key) {
        t.classList.add('admin-tab-active');
        t.setAttribute('aria-selected', 'true');
      } else {
        t.classList.remove('admin-tab-active');
        t.setAttribute('aria-selected', 'false');
      }
    }
  }
  function initAccountTabs() {
    if (!document.querySelector('.account-tab-link')) return;
    var tabs = document.querySelectorAll('.account-tab-link');
    var i, t;
    for (i = 0; i < tabs.length; i++) {
      t = tabs[i];
      t.addEventListener('click', function (e) {
        e.preventDefault();
        var h = this.getAttribute('href') || '#profile';
        if (typeof location !== 'undefined' && location.hash !== h) {
          location.hash = h;
        } else {
          applyAccountTabFromHash();
        }
      });
    }
    if (typeof window !== 'undefined') {
      window.addEventListener('hashchange', applyAccountTabFromHash);
    }
    if (typeof location !== 'undefined' && (!location.hash || location.hash === '#')) {
      if (history.replaceState) {
        history.replaceState(null, '', '#profile');
      }
    }
    applyAccountTabFromHash();
  }
  function populateTimezones(){
    var sel = document.getElementById('timezone');
    if (!sel) return;
    var tzs = ['UTC','Australia/Sydney','Australia/Melbourne','Australia/Perth','Australia/Brisbane','Australia/Adelaide','Australia/Darwin','Pacific/Auckland','America/New_York','America/Chicago','America/Denver','America/Los_Angeles','America/Toronto','America/Vancouver','Europe/London','Europe/Paris','Europe/Berlin','Europe/Amsterdam','Asia/Tokyo','Asia/Shanghai','Asia/Singapore','Asia/Dubai','Asia/Kolkata'];
    sel.innerHTML = tzs.map(function(t){ return '<option value="'+t+'">'+t.replace(/_/g,' ')+'</option>'; }).join('');
  }
  async function load(){
    populateTimezones();
    var j = await window.api('/api/account/overview');
    if (j.error) {
      var signInUrl = base + '/login?redirect=' + encodeURIComponent(base + '/account') + '&reason=session_expired';
      if (j.unauthorized) {
        if (typeof console !== 'undefined' && console.info) console.info('Session expired; redirecting to login');
        window.location.href = signInUrl;
        return;
      }
      document.getElementById('noauth').classList.remove('hidden');
      document.getElementById('authed').classList.add('hidden');
      var noauth = document.getElementById('noauth');
      noauth.innerHTML = '<a href="' + base + '/login?redirect=' + encodeURIComponent(base + '/account') + '" style="color:#fca5a5">Sign in</a> first.';
      return;
    }
    document.getElementById('noauth').classList.add('hidden');
    document.getElementById('authed').classList.remove('hidden');
    var resellerCard = document.getElementById('resellerCard');
    var resellerBody = document.getElementById('resellerCardBody');
    var faqLink = document.getElementById('resellerFaqLink');
    try {
      var r = await window.api('/api/reseller/me');
      if (r && !r.error && r.isReseller && resellerCard && resellerBody) {
        resellerCard.classList.remove('hidden');
        var html = 'Your reseller pricing: ';
        if (r.priceCentsOverride != null) {
          html += '$' + (r.priceCentsOverride / 100).toFixed(2) + ' per seat';
          if (r.discountPercent != null) html += ' (' + r.discountPercent + '% off list)';
          html += '. ';
        } else html += 'Contact support for your custom rate. ';
        html += 'To get a better discount: commit to higher volume, demonstrate consistent sales, or handle first-line support. ';
        if (faqLink) faqLink.href = base + (r.faqUrl || '/reseller-faq');
        resellerBody.innerHTML = html;
      } else if (resellerCard) resellerCard.classList.add('hidden');
    } catch (e) { if (resellerCard) resellerCard.classList.add('hidden'); }
    var profile = j.profile || {};
    document.getElementById('fullName').value = profile.full_name || '';
    document.getElementById('company').value = profile.company_name || '';
    document.getElementById('currentEmail').value = profile.email || '';
    var mfaEl = document.getElementById('mfa');
    if (mfaEl) mfaEl.checked = !!profile.mfa_email_enabled;
    var tzSel = document.getElementById('timezone');
    if (tzSel) tzSel.value = profile.timezone || 'UTC';
    var locSel = document.getElementById('dateLocale');
    if (locSel) locSel.value = profile.date_locale || '';
    window.__bsafeTz = profile.timezone || 'UTC';
    window.__bsafeLocale = profile.date_locale || '';
    var usedByLicense = {};
    if (j.machines) for (var i = 0; i < j.machines.length; i++) {
      var m = j.machines[i];
      usedByLicense[m.licenseId] = (usedByLicense[m.licenseId] || 0) + 1;
    }
    var lh = '';
    if (j.licenses && j.licenses.length) {
      lh = '<table><tr><th>Key</th><th>Plan</th><th>Type</th><th>Status</th><th>Seats (used / total)</th><th>Created</th><th>Expiry</th><th></th></tr>';
      for (var i = 0; i < j.licenses.length; i++) {
        var l = j.licenses[i];
        var used = usedByLicense[l.id] || 0;
        var total = Number(l.seatLimit) || 0;
        var free = Math.max(0, total - used);
        var seatText = total > 0 ? used + ' / ' + total + ' (' + free + ' free)' : String(total);
        var createdFmt = (window.bsafeFormatDate && l.createdAt) ? window.bsafeFormatDate(l.createdAt) : (window.formatDate && l.createdAt ? window.formatDate(l.createdAt) : (l.createdAt ? String(l.createdAt).slice(0, 19) : ''));
        var expiryFmt = (l.expiresAt && String(l.expiresAt).trim()) ? ((window.bsafeFormatDate && window.bsafeFormatDate(l.expiresAt)) || (window.formatDate && window.formatDate(l.expiresAt)) || String(l.expiresAt).slice(0, 19)) : 'Never';
        var typeLabel = (l.licenseType || '').toLowerCase() === 'perpetual' ? 'Perpetual' : 'Subscription';
        if (l.stripeSubscriptionId) {
          typeLabel += ' (auto-bill)';
          if (l.subscriptionCancelAtPeriodEnd) typeLabel += ', ends at expiry';
        }
        var isPerpetual = (l.licenseType || '').toLowerCase() === 'perpetual';
        var upgradeBtn = '<button type="button" class="btn-outline btn-sm upgrade-license-btn" data-lic-id="' + window.escHtml(l.id) + '" data-plan="' + window.escHtml(l.planId) + '" data-perpetual="' + (isPerpetual ? '1' : '0') + '" data-seats="' + total + '">Upgrade</button>';
        lh += '<tr><td><code>' + window.escHtml(l.licenseKey) + '</code> <button type="button" class="btn-outline btn-sm license-copy-btn" data-key="' + window.escHtml(l.licenseKey) + '" title="Copy license">Copy</button></td><td>' + window.escHtml(l.planName || l.planId) + '</td><td>' + window.escHtml(typeLabel) + '</td><td>' + window.escHtml(l.status) + '</td><td>' + seatText + '</td><td>' + window.escHtml(createdFmt) + '</td><td>' + window.escHtml(expiryFmt) + '</td><td>' + upgradeBtn + '</td></tr>';
      }
      lh += '</table>';
    } else lh = 'No licenses yet. <a href="' + base + '/store">Get one</a>';
    window.bsafeHydrate && window.bsafeHydrate('licList', lh);
    var bpCard = document.getElementById('billingPortalCard');
    var bpBtn = document.getElementById('billingPortalBtn');
    var bpStat = document.getElementById('billingPortalStatus');
    var stripeCid = profile.stripeCustomerId ? String(profile.stripeCustomerId).trim() : '';
    if (bpCard) {
      if (stripeCid) bpCard.classList.remove('hidden');
      else bpCard.classList.add('hidden');
    }
    if (bpBtn && bpBtn.dataset.bound !== '1') {
      bpBtn.dataset.bound = '1';
      bpBtn.addEventListener('click', async function() {
        if (bpStat) bpStat.textContent = '';
        bpBtn.disabled = true;
        var r = await window.api('/api/account/billing-portal', 'POST', {});
        bpBtn.disabled = false;
        if (r.url) { window.location.href = r.url; return; }
        if (bpStat) bpStat.textContent = r.error || 'Failed.';
        window.setMsg && window.setMsg(r.error || 'Could not open billing portal.', 'error');
      });
    }
    var copyBtns = document.querySelectorAll('#licList .license-copy-btn');
    for (var c = 0; c < copyBtns.length; c++) {
      var btn = copyBtns[c];
      if (btn.dataset.bound === '1') continue;
      btn.addEventListener('click', function() {
        var key = String(this.getAttribute('data-key') || '').trim();
        if (!key) return;
        try {
          navigator.clipboard.writeText(key);
          window.setMsg && window.setMsg('License copied to clipboard.', 'success');
        } catch (e) {
          window.setMsg && window.setMsg('Copy failed', 'error');
        }
      });
      btn.dataset.bound = '1';
    }
    var ih = '';
    if (j.identities && j.identities.length) {
      for (var i = 0; i < j.identities.length; i++) ih += window.escHtml(j.identities[i].provider) + ': ' + (window.escHtml(j.identities[i].email) || 'linked') + '<br>';
    } else ih = 'None linked.';
    window.bsafeHydrate && window.bsafeHydrate('idList', ih);
    var licKeyMap = {};
    if (j.licenses) for (var i = 0; i < j.licenses.length; i++) licKeyMap[j.licenses[i].id] = j.licenses[i].licenseKey;
    var mh = '';
    if (j.machines && j.machines.length) {
      mh = '<table><tr><th>Name</th><th>Machine ID</th><th>Status</th><th>Last seen</th><th></th></tr>';
      for (var i = 0; i < j.machines.length; i++) {
        var m = j.machines[i];
        var lk = (m.licenseKey || licKeyMap[m.licenseId] || '').trim();
        var lastSeenFmt = (window.bsafeFormatDate && m.lastSeenAt) ? window.bsafeFormatDate(m.lastSeenAt) : (window.formatDate && m.lastSeenAt ? window.formatDate(m.lastSeenAt) : (m.lastSeenAt || ''));
        mh += '<tr><td>' + window.escHtml(m.machineName) + '</td><td><code>' + window.escHtml(m.machineId) + '</code></td><td>' + window.escHtml(m.status) + '</td><td>' + window.escHtml(lastSeenFmt) + '</td><td>' + (lk ? '<button class="remove-machine-btn" data-lk="' + window.escHtml(lk) + '" data-mid="' + window.escHtml(m.machineId) + '" style="background:#dc2626;padding:.25rem .6rem;font-size:.8rem">Remove</button>' : '') + '</td></tr>';
      }
      mh += '</table>';
    } else mh = 'No machines activated.';
    window.bsafeHydrate && window.bsafeHydrate('machList', mh);
    var btns = document.querySelectorAll('#machList .remove-machine-btn');
    for (var b = 0; b < btns.length; b++) {
      var btn = btns[b];
      if (btn.dataset.bound === '1') continue;
      btn.addEventListener('click', async function(e){
        e.preventDefault();
        var licenseKey = String(this.dataset.lk || '').trim();
        var machineId = String(this.dataset.mid || '').trim();
        if (!licenseKey || !machineId) return;
        if (!confirm('Remove machine ' + JSON.stringify(machineId) + ' from this license?')) return;
        this.disabled = true;
        this.textContent = 'Removing...';
        var r = await window.api('/api/licenses/revoke', 'POST', { licenseKey: licenseKey, machineId: machineId });
        if (r.status === 'ok') { window.setMsg('Machine removed.', 'success'); load(); }
        else { window.setMsg(r.error || 'Failed.', 'error'); this.disabled = false; this.textContent = 'Remove'; }
      });
      btn.dataset.bound = '1';
    }
    var emgSel = document.getElementById('emgLicenseId');
    if (emgSel) {
      emgSel.innerHTML = '';
      if (j.licenses && j.licenses.length) {
        for (var i = 0; i < j.licenses.length; i++) {
          var l = j.licenses[i];
          if ((l.status || '') !== 'active') continue;
          var opt = document.createElement('option');
          opt.value = l.id;
          opt.textContent = (l.planName || l.planId) + ' (' + (l.licenseKey || '').slice(0, 20) + '...)';
          emgSel.appendChild(opt);
        }
      }
      if (!emgSel.options.length) {
        var opt = document.createElement('option');
        opt.value = '';
        opt.textContent = 'No active licenses';
        emgSel.appendChild(opt);
      }
    }
    await loadManagerTokens();
  }
  async function loadManagerTokens(){
    var listEl = document.getElementById('mgrKeyList');
    var newWrap = document.getElementById('mgrKeyNewWrap');
    if (!listEl) return;
    var r = await window.api('/api/account/manager-tokens', 'GET');
    if (r.error || r.status !== 'ok') {
      listEl.innerHTML = '<span class="text-muted">' + window.escHtml(r.error || 'Could not load keys.') + '</span>';
      return;
    }
    var tokens = r.tokens || [];
    if (!tokens.length) {
      listEl.innerHTML = 'No connection keys yet. Generate one above.';
      return;
    }
    var h = '<table><tr><th>Label</th><th>Manager app ID</th><th>Created</th><th>Last used</th><th></th></tr>';
    for (var i = 0; i < tokens.length; i++) {
      var t = tokens[i];
      var c = t.createdAt ? ((window.bsafeFormatDate && window.bsafeFormatDate(t.createdAt)) || String(t.createdAt).slice(0, 19).replace('T', ' ')) : '';
      var lu = t.lastUsedAt ? ((window.bsafeFormatDate && window.bsafeFormatDate(t.lastUsedAt)) || String(t.lastUsedAt).slice(0, 19).replace('T', ' ')) : 'Never';
      var apid = String(t.appPublicId || '').trim();
      var appCell = apid
        ? '<code>' + window.escHtml(apid) + '</code> <button type="button" class="btn-outline btn-sm mgr-copy-appid" data-appid="' + window.escHtml(apid) + '">Copy</button>'
        : '<span class="text-muted">Legacy key</span>';
      var tid = window.escHtml(t.id);
      var lbl = window.escHtml(t.label || '');
      var lblVal = window.escHtml(t.label || '');
      h += '<tr><td><div class="mgr-label-wrap" data-token-id="' + tid + '"><div class="mgr-label-view">';
      h += '<span class="mgr-label-display">' + lbl + '</span> ';
      h += '<button type="button" class="btn-outline btn-sm mgr-label-edit">Rename</button></div>';
      h += '<div class="mgr-label-editor hidden" style="display:none;align-items:center;gap:.35rem;flex-wrap:wrap;margin-top:.25rem">';
      h += '<input type="text" class="mgr-label-input" maxlength="120" style="min-width:12rem" value="' + lblVal + '">';
      h += '<button type="button" class="btn-primary btn-sm mgr-label-save">Save</button>';
      h += '<button type="button" class="btn-outline btn-sm mgr-label-cancel">Cancel</button></div></div></td>';
      h += '<td style="word-break:break-all">' + appCell + '</td><td>' + window.escHtml(c) + '</td><td>' + window.escHtml(lu) + '</td>';
      h += '<td><button type="button" class="btn-outline btn-sm mgr-key-revoke" data-id="' + tid + '" style="color:#dc2626;border-color:#dc2626">Revoke</button></td></tr>';
    }
    h += '</table>';
    window.bsafeHydrate && window.bsafeHydrate('mgrKeyList', h);
    var appCopyBtns = document.querySelectorAll('#mgrKeyList .mgr-copy-appid');
    for (var ac = 0; ac < appCopyBtns.length; ac++) {
      var ab = appCopyBtns[ac];
      if (ab.dataset.bound === '1') continue;
      ab.addEventListener('click', function(){
        var id = String(this.getAttribute('data-appid') || '').trim();
        if (!id) return;
        try {
          navigator.clipboard.writeText(id);
          window.setMsg && window.setMsg('App ID copied.', 'success');
        } catch (e) { window.setMsg && window.setMsg('Copy failed', 'error'); }
      });
      ab.dataset.bound = '1';
    }
    var revBtns = document.querySelectorAll('#mgrKeyList .mgr-key-revoke');
    for (var j = 0; j < revBtns.length; j++) {
      var rb = revBtns[j];
      if (rb.dataset.bound === '1') continue;
      rb.addEventListener('click', async function(){
        var id = String(this.getAttribute('data-id') || '').trim();
        if (!id || !confirm('Revoke this connection key? Managers using it will lose access immediately.')) return;
        this.disabled = true;
        var dr = await window.api('/api/account/manager-tokens/' + encodeURIComponent(id), 'DELETE');
        if (dr.status === 'ok') {
          window.setMsg && window.setMsg('Key revoked.', 'success');
          if (newWrap) newWrap.classList.add('hidden');
          await loadManagerTokens();
        } else {
          window.setMsg && window.setMsg(dr.error || 'Failed.', 'error');
          this.disabled = false;
        }
      });
      rb.dataset.bound = '1';
    }
    var labelWraps = document.querySelectorAll('#mgrKeyList .mgr-label-wrap');
    for (var lw = 0; lw < labelWraps.length; lw++) {
      var wrap = labelWraps[lw];
      if (wrap.dataset.bound === '1') continue;
      wrap.dataset.bound = '1';
      var tokenId = String(wrap.getAttribute('data-token-id') || '').trim();
      var view = wrap.querySelector('.mgr-label-view');
      var editor = wrap.querySelector('.mgr-label-editor');
      var inp = wrap.querySelector('.mgr-label-input');
      var disp = wrap.querySelector('.mgr-label-display');
      var editBtn = wrap.querySelector('.mgr-label-edit');
      var saveBtn = wrap.querySelector('.mgr-label-save');
      var cancelBtn = wrap.querySelector('.mgr-label-cancel');
      function showView() {
        if (view) view.style.display = '';
        if (editor) { editor.classList.add('hidden'); editor.style.display = 'none'; }
      }
      function showEditor() {
        if (view) view.style.display = 'none';
        if (editor) { editor.classList.remove('hidden'); editor.style.display = 'inline-flex'; }
        if (inp && disp) inp.value = disp.textContent || '';
        if (inp) inp.focus();
      }
      if (editBtn) editBtn.addEventListener('click', function () { showEditor(); });
      if (cancelBtn) cancelBtn.addEventListener('click', function () { showView(); });
      if (saveBtn) saveBtn.addEventListener('click', async function () {
        if (!tokenId || !inp) return;
        var nextLabel = String(inp.value || '').trim() || 'BSAFE Manager';
        saveBtn.disabled = true;
        var pr = await window.api('/api/account/manager-tokens/' + encodeURIComponent(tokenId), 'PATCH', { label: nextLabel });
        saveBtn.disabled = false;
        if (pr.status === 'ok') {
          window.setMsg && window.setMsg('Label updated.', 'success');
          await loadManagerTokens();
        } else {
          window.setMsg && window.setMsg(pr.error || 'Failed to update label.', 'error');
        }
      });
    }
  }
  async function createManagerConnectionKey(){
    var labelInp = document.getElementById('mgrKeyLabel');
    var statusEl = document.getElementById('mgrKeyStatus');
    var newWrap = document.getElementById('mgrKeyNewWrap');
    var label = labelInp ? String(labelInp.value || '').trim() : '';
    if (statusEl) statusEl.textContent = '';
    var r = await window.api('/api/account/manager-tokens', 'POST', { label: label || 'BSAFE Manager' });
    if (r.status === 'ok' && r.token) {
      var appEl = document.getElementById('mgrKeyNewAppVal');
      var keyEl = document.getElementById('mgrKeyNewKeyVal');
      if (appEl) appEl.textContent = r.appId || '';
      if (keyEl) keyEl.textContent = r.token;
      if (newWrap) newWrap.classList.remove('hidden');
      window.setMsg && window.setMsg('Connection pair created. Copy both values into the Manager; the manager key will not be shown again.', 'success');
      await loadManagerTokens();
    } else {
      if (statusEl) statusEl.textContent = r.error || 'Failed to create key.';
      window.setMsg && window.setMsg(r.error || 'Failed.', 'error');
    }
  }
  async function generateEmergencyToken(){
    var sel = document.getElementById('emgLicenseId');
    var repoInput = document.getElementById('emgRepoPath');
    var statusEl = document.getElementById('emgTokenStatus');
    var licenseId = sel ? sel.value : '';
    var repoPath = repoInput ? String(repoInput.value || '').trim() : '';
    if (!licenseId) { if (statusEl) statusEl.textContent = 'Select a license.'; return; }
    if (!repoPath) { if (statusEl) statusEl.textContent = 'Enter repo path.'; return; }
    var csrfEl = document.querySelector('meta[name="csrf-token"]');
    if (!csrfEl || !csrfEl.content) {
      if (statusEl) statusEl.textContent = 'Security token missing. Please refresh the page and try again.';
      return;
    }
    if (statusEl) statusEl.textContent = 'Generating...';
    try {
      var base = window.BSAFE_BASE_PATH || '';
      var url = (base + '/api/account/emergency-token').replace(/([^:])\/\/+/, '$1/');
      var headers = { 'Content-Type': 'application/json', 'X-CSRF-Token': csrfEl.content };
      var r = await fetch(url, { method: 'POST', credentials: 'same-origin', headers: headers, body: JSON.stringify({ licenseId: licenseId, repoPath: repoPath }) });
      if (!r.ok) {
        var j = await r.json().catch(function(){ return {}; });
        var err = j.error || 'Failed.';
        if (r.status === 403) err = 'Session expired or invalid. Please refresh the page and try again.';
        else if (r.status === 401) err = 'Please sign in again.';
        if (statusEl) statusEl.textContent = err;
        return;
      }
      var blob = await r.blob();
      var a = document.createElement('a');
      a.href = URL.createObjectURL(blob);
      a.download = 'bsafe-emergency.token';
      a.click();
      URL.revokeObjectURL(a.href);
      if (statusEl) statusEl.textContent = 'Downloaded. Save to your repo folder.';
    } catch (e) {
      if (statusEl) statusEl.textContent = 'Failed: ' + (e && e.message ? e.message : 'error');
    }
  }
  async function changePassword(){
    var curPw = document.getElementById('currentPw');
    var newPw = document.getElementById('newPw');
    var newPw2 = document.getElementById('newPw2');
    if (!curPw || !newPw || !newPw2) return;
    var cp = String(curPw.value || '');
    var np = String(newPw.value || '').trim();
    var np2 = String(newPw2.value || '').trim();
    if (!cp) { window.setMsg('Please enter your current password.', 'error'); return; }
    var pwCheck = await window.bsafeValidatePassword(np);
    if (!pwCheck.ok) { window.setMsg(pwCheck.error, 'error'); return; }
    if (np !== np2) { window.setMsg('New passwords do not match.', 'error'); return; }
    var r = await window.api('/api/account/password', 'POST', { currentPassword: cp, newPassword: np });
    if (r.status === 'ok') {
      window.setMsg('Password updated.', 'success');
      curPw.value = ''; newPw.value = ''; newPw2.value = '';
    } else {
      window.setMsg(r.error || 'Failed.', 'error');
    }
  }
  async function saveProfile(){
    var tzSel = document.getElementById('timezone');
    var locSel = document.getElementById('dateLocale');
    var tz = tzSel ? tzSel.value : 'UTC';
    var loc = locSel ? locSel.value : '';
    var r = await window.api('/api/account/profile', 'POST', { fullName: document.getElementById('fullName').value, companyName: document.getElementById('company').value, timezone: tz, dateLocale: loc });
    if (r.status === 'ok') { window.__bsafeTz = tz; window.__bsafeLocale = loc; window.setMsg('Profile saved.', 'success'); load(); }
    else window.setMsg(r.error || 'Failed.', 'error');
  }
  async function toggleMfa(){
    var mfaEl = document.getElementById('mfa');
    var enabled = mfaEl && mfaEl.checked;
    if (!enabled) {
      var pw = prompt('Enter your password to disable MFA:');
      if (!pw) { mfaEl.checked = true; return; }
    }
    var body = { enabled: enabled };
    if (!enabled) body.password = pw;
    var r = await window.api('/api/auth/mfa/toggle', 'POST', body);
    if (r.status === 'ok') { window.setMsg(enabled ? 'MFA enabled.' : 'MFA disabled.', 'success'); load(); }
    else { window.setMsg(r.error || 'Failed.', 'error'); if (mfaEl) mfaEl.checked = !enabled; }
  }
  async function deleteAccount(){
    var pwEl = document.getElementById('delPw');
    var btn = document.getElementById('deleteAccountBtn');
    if (!pwEl || !btn) return;
    var pw = String(pwEl.value || '').trim();
    if (!pw) { window.setMsg('Enter your password to confirm.', 'error'); return; }
    if (!confirm('Are you sure? This will permanently delete your account and all data. You will be signed out.')) return;
    btn.disabled = true;
    btn.textContent = 'Deleting...';
    var r = await window.api('/api/account/delete', 'POST', { password: pw });
    if (r.status === 'ok') {
      window.setMsg('Account deleted. Redirecting...', 'success');
      setTimeout(function(){ window.location.href = base + '/'; }, 800);
    } else {
      window.setMsg(r.error || 'Failed.', 'error');
      btn.disabled = false;
      btn.textContent = 'Delete my account';
    }
  }
  document.getElementById('saveProfileBtn').addEventListener('click', saveProfile);
  var mfaEl = document.getElementById('mfa');
  if (mfaEl) mfaEl.addEventListener('change', toggleMfa);
  var mgrCreate = document.getElementById('mgrKeyCreateBtn');
  if (mgrCreate) mgrCreate.addEventListener('click', createManagerConnectionKey);
  function bindMgrCopy(btnId, valId, okMsg){
    var b = document.getElementById(btnId);
    if (!b) return;
    b.addEventListener('click', function(){
      var el = document.getElementById(valId);
      var t = el ? String(el.textContent || '').trim() : '';
      if (!t) return;
      try {
        navigator.clipboard.writeText(t);
        window.setMsg && window.setMsg(okMsg, 'success');
      } catch (e) { window.setMsg && window.setMsg('Copy failed', 'error'); }
    });
  }
  bindMgrCopy('mgrKeyCopyAppBtn', 'mgrKeyNewAppVal', 'App ID copied.');
  bindMgrCopy('mgrKeyCopyKeyBtn', 'mgrKeyNewKeyVal', 'Manager key copied.');
  var emgBtn = document.getElementById('emgTokenBtn');
  if (emgBtn) emgBtn.addEventListener('click', generateEmergencyToken);
  document.getElementById('changePwBtn').addEventListener('click', changePassword);
  var delBtn = document.getElementById('deleteAccountBtn');
  if (delBtn) delBtn.addEventListener('click', deleteAccount);
  var upgradeModal = document.getElementById('upgrade-modal');
  var upgradeLicenseId = '';
  var upgradePlans = [];
  var upgradeIsPerpetual = false;
  var upgradeBilling = { hasCard: true, hasPaypal: false };
  function syncUpgradePayMethod(){
    var payEl = document.getElementById('upgrade-payment');
    var typeEl = document.getElementById('upgrade-new-type');
    if (!payEl || !typeEl) return;
    var isSub = (typeEl.value || '') === 'subscription';
    if (payEl.options[0]) payEl.options[0].disabled = !upgradeBilling.hasCard;
    if (payEl.options[1] && payEl.options[1].value === 'paypal') {
      payEl.options[1].disabled = isSub || !upgradeBilling.hasPaypal;
      if (isSub && payEl.value === 'paypal') payEl.value = 'card';
    }
  }
  var authedEl = document.getElementById('authed');
  if (authedEl) authedEl.addEventListener('click', async function(e){
    var btn = e.target.closest('.upgrade-license-btn');
    if (!btn) return;
    upgradeLicenseId = btn.getAttribute('data-lic-id') || '';
    var currentPlan = btn.getAttribute('data-plan') || '';
    upgradeIsPerpetual = btn.getAttribute('data-perpetual') === '1';
    var seats = parseInt(btn.getAttribute('data-seats') || '1', 10);
    if (!upgradeLicenseId) return;
    var plansRes = await window.api('/api/plans');
    var billRes = await window.api('/api/store/billing');
    if (billRes && !billRes.error) {
      upgradeBilling.hasCard = !!billRes.hasCard;
      upgradeBilling.hasPaypal = !!billRes.hasPaypal;
    }
    upgradePlans = (plansRes && plansRes.plans) ? plansRes.plans : [];
    var sel = document.getElementById('upgrade-new-plan');
    if (sel) {
      sel.innerHTML = '';
      var addPlan = function(p){ if (p.id !== 'trial' && p.id !== 'reseller' && p.id !== 'enterprise') { var o = document.createElement('option'); o.value = p.id; o.textContent = p.name + (p.priceCents != null ? ' ($' + (p.priceCents/100).toFixed(2) + '/mo)' : '') + (p.priceCentsPerpetual != null ? ' or $' + (p.priceCentsPerpetual/100).toFixed(0) + ' perpetual' : ''); sel.appendChild(o); } };
      for (var i = 0; i < upgradePlans.length; i++) addPlan(upgradePlans[i]);
      sel.value = currentPlan || (sel.options[0] ? sel.options[0].value : '');
      if (!sel.options.length) {
        window.setMsg && window.setMsg('Could not load plans. Try again.', 'error');
        return;
      }
    }
    var typeSel = document.getElementById('upgrade-new-type');
    if (typeSel) {
      typeSel.value = upgradeIsPerpetual ? 'perpetual' : 'subscription';
      typeSel.options[1].disabled = upgradeIsPerpetual;
    }
    var seatsInp = document.getElementById('upgrade-seats');
    if (seatsInp) seatsInp.value = seats;
    updateUpgradePrice();
    syncUpgradePayMethod();
    if (upgradeModal) { upgradeModal.classList.remove('hidden'); upgradeModal.style.display = 'flex'; }
  });
  function updateUpgradePrice(){
    var planSel = document.getElementById('upgrade-new-plan');
    var typeSel = document.getElementById('upgrade-new-type');
    var seatsInp = document.getElementById('upgrade-seats');
    var planId = planSel ? planSel.value : '';
    var typeVal = typeSel ? typeSel.value : 'perpetual';
    var seats = parseInt(seatsInp ? seatsInp.value : '1', 10);
    var plan = upgradePlans.find(function(p){ return p.id === planId; });
    var el = document.getElementById('upgrade-price');
    if (!plan || !el) return;
    var cents = typeVal === 'perpetual' && plan.priceCentsPerpetual != null ? plan.priceCentsPerpetual : (plan.priceCents != null ? plan.priceCents : null);
    if (cents != null && cents > 0) el.textContent = 'Total: $' + ((cents * seats) / 100).toFixed(2); else el.textContent = 'Contact for pricing.';
    syncUpgradePayMethod();
  }
  var upPlan = document.getElementById('upgrade-new-plan');
  var upType = document.getElementById('upgrade-new-type');
  var upSeats = document.getElementById('upgrade-seats');
  if (upPlan) upPlan.addEventListener('change', updateUpgradePrice);
  if (upType) upType.addEventListener('change', updateUpgradePrice);
  if (upSeats) upSeats.addEventListener('input', updateUpgradePrice);
  var upCancel = document.getElementById('upgrade-cancel');
  if (upCancel) upCancel.addEventListener('click', function(){ if (upgradeModal) { upgradeModal.classList.add('hidden'); upgradeModal.style.display = 'none'; } });
  if (upgradeModal) upgradeModal.addEventListener('click', function(e){ if (e.target === upgradeModal) { upgradeModal.classList.add('hidden'); upgradeModal.style.display = 'none'; } });
  var upPayBtn = document.getElementById('upgrade-pay-btn');
  if (upPayBtn) upPayBtn.addEventListener('click', async function(){
    var planSel = document.getElementById('upgrade-new-plan');
    var planId = planSel ? planSel.value : '';
    var typeEl = document.getElementById('upgrade-new-type');
    var seatsEl = document.getElementById('upgrade-seats');
    var payEl = document.getElementById('upgrade-payment');
    var newType = typeEl ? typeEl.value : 'perpetual';
    var seats = parseInt(seatsEl ? seatsEl.value : '1', 10);
    var paymentMethod = payEl ? payEl.value : 'card';
    if (!planId || !upgradeLicenseId) return;
    var btn = this;
    btn.disabled = true;
    btn.textContent = 'Redirecting...';
    try {
      var r = await window.api('/api/store/create-upgrade-checkout', 'POST', { licenseId: upgradeLicenseId, newPlanId: planId, newType: newType, seats: seats, paymentMethod: paymentMethod });
      if (r.checkoutUrl) { window.location.href = r.checkoutUrl; return; }
      window.setMsg(r.error || 'Failed.', 'error');
    } catch (e) { window.setMsg('Request failed.', 'error'); }
    btn.disabled = false;
    btn.textContent = 'Pay and upgrade';
  });
  initAccountTabs();
  load();
})();
</script>
SCRIPT;
