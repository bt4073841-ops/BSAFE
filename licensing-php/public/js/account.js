/* BSAFE account page: tabs, profile, licenses, security.
 * Boot data: #bsafe-account-overview (JSON), #authed[data-server-authed].
 * Requires app.js (window.api, escHtml, bsafeValidatePassword). */
(function () {
  'use strict';
  if (!document.querySelector('.account-tabs')) return;

  var TAB_KEYS = { profile: 1, licensing: 1, devices: 1, manager: 1, security: 1 };

  function activeTabKey() {
    var raw = (typeof location !== 'undefined' && location.hash)
      ? String(location.hash).replace(/^#/, '')
      : '';
    return TAB_KEYS[raw] ? raw : 'profile';
  }

  function applyAccountTab(key) {
    if (!TAB_KEYS[key]) key = 'profile';
    var panels = document.querySelectorAll('.account-tab-panel');
    var tabs = document.querySelectorAll('.account-tab-link');
    var i, p, t, tk;
    for (i = 0; i < panels.length; i++) {
      p = panels[i];
      if (p.id === 'account-panel-' + key) {
        p.classList.remove('hidden');
        p.setAttribute('aria-hidden', 'false');
      } else {
        p.classList.add('hidden');
        p.setAttribute('aria-hidden', 'true');
      }
    }
    for (i = 0; i < tabs.length; i++) {
      t = tabs[i];
      tk = String(t.getAttribute('data-account-tab') || t.getAttribute('href') || '').replace(/^#/, '');
      if (tk === key) {
        t.classList.add('admin-tab-active');
        t.setAttribute('aria-selected', 'true');
      } else {
        t.classList.remove('admin-tab-active');
        t.setAttribute('aria-selected', 'false');
      }
    }
  }

  function switchAccountTab(key, updateHash) {
    if (!TAB_KEYS[key]) key = 'profile';
    applyAccountTab(key);
    if (updateHash !== false && typeof location !== 'undefined' && typeof history !== 'undefined') {
      var target = '#' + key;
      if (location.hash !== target) {
        if (history.replaceState) {
          history.replaceState(null, '', target);
        } else {
          location.hash = target;
        }
      }
    }
  }

  function bindAccountTabs() {
    var root = document.getElementById('authed');
    if (!root || root.classList.contains('hidden')) return false;
    var tabs = root.querySelectorAll('.account-tab-link');
    if (!tabs.length) return false;

    var i, t, tabKey;
    for (i = 0; i < tabs.length; i++) {
      t = tabs[i];
      if (t.dataset.bsafeTabBound === '1') continue;
      t.dataset.bsafeTabBound = '1';
      tabKey = String(t.getAttribute('data-account-tab') || t.getAttribute('href') || '').replace(/^#/, '');
      t.addEventListener('click', function (e) {
        e.preventDefault();
        var k = String(this.getAttribute('data-account-tab') || this.getAttribute('href') || '').replace(/^#/, '');
        switchAccountTab(k, true);
      });
    }

    if (typeof window !== 'undefined') {
      window.addEventListener('hashchange', function () {
        applyAccountTab(activeTabKey());
      });
    }

    switchAccountTab(activeTabKey(), false);
    return true;
  }

  function initAccountTabs() {
    if (bindAccountTabs()) return;
    if (document.readyState === 'loading') {
      document.addEventListener('DOMContentLoaded', bindAccountTabs, { once: true });
    }
  }

  var base = window.BSAFE_BASE_PATH || '';
  function readServerOverview() {
    var el = document.getElementById('bsafe-account-overview');
    if (!el || !el.textContent) return null;
    try { return JSON.parse(el.textContent); } catch (e) { return null; }
  }
  function isServerAuthed() {
    var authed = document.getElementById('authed');
    return !!(authed && authed.getAttribute('data-server-authed') === '1' && !authed.classList.contains('hidden'));
  }
  function showAccountLoadError(msg) {
    var el = document.getElementById('accountLoadError');
    if (!el) return;
    el.textContent = msg || 'Could not load account data.';
    el.classList.remove('hidden');
  }
  function clearAccountLoadError() {
    var el = document.getElementById('accountLoadError');
    if (el) {
      el.textContent = '';
      el.classList.add('hidden');
    }
  }
  function populateTimezones(){
    var sel = document.getElementById('timezone');
    if (!sel) return;
    var tzs = ['UTC','Australia/Sydney','Australia/Melbourne','Australia/Perth','Australia/Brisbane','Australia/Adelaide','Australia/Darwin','Pacific/Auckland','America/New_York','America/Chicago','America/Denver','America/Los_Angeles','America/Toronto','America/Vancouver','Europe/London','Europe/Paris','Europe/Berlin','Europe/Amsterdam','Asia/Tokyo','Asia/Shanghai','Asia/Singapore','Asia/Dubai','Asia/Kolkata'];
    sel.innerHTML = tzs.map(function(t){ return '<option value="'+t+'">'+t.replace(/_/g,' ')+'</option>'; }).join('');
  }
  async function load(){
    populateTimezones();
    clearAccountLoadError();
    var serverAuthed = isServerAuthed();
    var j = readServerOverview();
    if (!j || j.error) {
      j = await window.api('/api/account/overview', 'GET', null, { redirectOn401: !serverAuthed });
    }
    if (j.redirecting) {
      if (serverAuthed) {
        showAccountLoadError('Your session may have expired. Try reloading this page, or sign in again.');
      }
      return;
    }
    if (j.error) {
      var signInUrl = base + '/login?redirect=' + encodeURIComponent(base + '/account') + '&reason=session_expired';
      if (j.unauthorized) {
        if (typeof console !== 'undefined' && console.info) console.info('Session expired; redirecting to login');
        window.location.href = signInUrl;
        return;
      }
      if (serverAuthed) {
        showAccountLoadError(j.error || 'Could not load account data. Tabs still work; try reloading.');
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
    try {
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
    var hasLocalPw = profile.local_password_auth !== false && profile.local_password_auth !== 0;
    window.__bsafeLocalPasswordAuth = hasLocalPw;
    var cpCard = document.getElementById('cardChangePassword');
    var extNotice = document.getElementById('cardExternalPasswordNotice');
    var delPwWrap = document.getElementById('delPwWrap');
    var delEmailWrap = document.getElementById('delConfirmEmailWrap');
    if (hasLocalPw) {
      if (cpCard) cpCard.classList.remove('hidden');
      if (extNotice) extNotice.classList.add('hidden');
      if (delPwWrap) delPwWrap.classList.remove('hidden');
      if (delEmailWrap) delEmailWrap.classList.add('hidden');
    } else {
      if (cpCard) cpCard.classList.add('hidden');
      if (extNotice) extNotice.classList.remove('hidden');
      if (delPwWrap) delPwWrap.classList.add('hidden');
      if (delEmailWrap) delEmailWrap.classList.remove('hidden');
    }
    document.getElementById('fullName').value = profile.full_name || '';
    document.getElementById('company').value = profile.company_name || '';
    document.getElementById('currentEmail').value = profile.email || '';
    renderMfa(profile);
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
      lh = '<ul class="lic-acc-list">';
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
        var planTitle = window.escHtml(l.planName || l.planId);
        var metaLine = window.escHtml(typeLabel) + ' · ' + window.escHtml(l.status) + ' · Seats ' + seatText + ' · Expires ' + window.escHtml(expiryFmt);
        lh += '<li><details class="lic-acc-item">';
        lh += '<summary><span class="lic-acc-title">' + planTitle + '</span><span class="lic-acc-meta">' + metaLine + '</span></summary>';
        lh += '<div class="lic-acc-body">';
        lh += '<p class="text-muted lic-acc-key-label">License key</p>';
        lh += '<div class="lic-acc-key-row"><code class="lic-acc-key-code">' + window.escHtml(l.licenseKey) + '</code>';
        lh += '<button type="button" class="btn-outline btn-sm license-copy-btn" data-key="' + window.escHtml(l.licenseKey) + '" title="Copy license key">Copy</button></div>';
        lh += '<div class="lic-acc-actions">' + upgradeBtn + '</div>';
        lh += '<p class="text-muted lic-acc-created">Created ' + window.escHtml(createdFmt) + '</p>';
        lh += '</div></details></li>';
      }
      lh += '</ul>';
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
    await loadManagerTokens();
    } catch (e) {
      if (typeof console !== 'undefined' && console.error) console.error('Account load failed', e);
      if (serverAuthed) {
        showAccountLoadError('Could not render account data. Try reloading the page.');
      }
    }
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
  function toggleHidden(id, hide){ var el = document.getElementById(id); if (el) el.classList.toggle('hidden', !!hide); }
  function currentMfaMethod(){
    var m = window.__mfa || { email:false, totp:false };
    return m.totp ? 'authenticator' : (m.email ? 'email' : 'none');
  }
  function renderMfa(profile){
    window.__mfa = { email: !!profile.mfa_email_enabled, totp: !!profile.totp_enabled };
    var cur = currentMfaMethod();
    var radios = document.querySelectorAll('input[name=mfaMethod]');
    for (var i = 0; i < radios.length; i++) radios[i].checked = (radios[i].value === cur);
    var st = document.getElementById('mfaStatus');
    if (st) st.textContent = cur === 'authenticator' ? 'Active: authenticator app.' : (cur === 'email' ? 'Active: email codes at sign-in.' : 'Two-factor is off.');
    toggleHidden('totpManage', cur !== 'authenticator');
    toggleHidden('totpSetup', true);
    toggleHidden('totpBackup', true);
  }
  async function onMfaMethodChange(e){
    var val = e.target.value;
    var cur = currentMfaMethod();
    if (val === cur) return;
    if (val === 'authenticator') { beginTotpSetup(); return; }
    if (val === 'email') {
      var body = { enabled: true };
      if (window.__mfa.totp && window.__bsafeLocalPasswordAuth) {
        var pw = prompt('Enter your password to switch to email codes:');
        if (!pw) { load(); return; }
        body.password = pw;
      }
      var r = await window.api('/api/auth/mfa/toggle', 'POST', body);
      if (r.status === 'ok') { window.setMsg('Email codes enabled.', 'success'); }
      else { window.setMsg(r.error || 'Failed.', 'error'); }
      load();
      return;
    }
    // val === 'none'
    var pw2 = '';
    if (window.__bsafeLocalPasswordAuth) {
      pw2 = prompt('Enter your password to turn off two-factor:');
      if (!pw2) { load(); return; }
    }
    var endpoint = (cur === 'authenticator') ? '/api/auth/totp/disable' : '/api/auth/mfa/toggle';
    var payload = (cur === 'authenticator') ? {} : { enabled: false };
    if (pw2) payload.password = pw2;
    var r2 = await window.api(endpoint, 'POST', payload);
    if (r2.status === 'ok') { window.setMsg('Two-factor turned off.', 'success'); }
    else { window.setMsg(r2.error || 'Failed.', 'error'); }
    load();
  }
  async function beginTotpSetup(){
    toggleHidden('totpManage', true);
    var r = await window.api('/api/auth/totp/setup/begin', 'POST', {});
    if (!r || r.status !== 'ok') { window.setMsg((r && r.error) || 'Could not start setup.', 'error'); load(); return; }
    var qr = document.getElementById('totpQr');
    if (qr) qr.innerHTML = r.qr_svg || '<span class="text-muted" style="line-height:1.4;display:inline-block">Use the setup key below.</span>';
    var sec = document.getElementById('totpSecret'); if (sec) sec.textContent = r.secret || '';
    var codeEl = document.getElementById('totpCode'); if (codeEl) codeEl.value = '';
    toggleHidden('totpSetup', false);
    if (codeEl) codeEl.focus();
  }
  function showBackupCodes(codes){
    var ul = document.getElementById('totpBackupList');
    if (ul) { ul.innerHTML = ''; (codes || []).forEach(function(c){ var li = document.createElement('li'); li.textContent = c; ul.appendChild(li); }); }
    window.__totpBackupCodes = (codes || []).slice();
    toggleHidden('totpBackup', false);
  }
  async function confirmTotp(){
    var codeEl = document.getElementById('totpCode');
    var code = codeEl ? String(codeEl.value || '').trim() : '';
    if (!/^\d{6}$/.test(code)) { window.setMsg('Enter the 6-digit code from your app.', 'error'); return; }
    var btn = document.getElementById('totpConfirmBtn'); if (btn) btn.disabled = true;
    var r = await window.api('/api/auth/totp/setup/confirm', 'POST', { code: code });
    if (btn) btn.disabled = false;
    if (r && r.status === 'ok') {
      toggleHidden('totpSetup', true);
      showBackupCodes(r.backup_codes || []);
      window.setMsg('Authenticator app enabled.', 'success');
      // Update state locally without a full reload so the backup codes stay visible.
      window.__mfa = { email: false, totp: true };
      var radios = document.querySelectorAll('input[name=mfaMethod]');
      for (var i = 0; i < radios.length; i++) radios[i].checked = (radios[i].value === 'authenticator');
      var st = document.getElementById('mfaStatus'); if (st) st.textContent = 'Active: authenticator app.';
    } else {
      window.setMsg((r && r.error) || 'That code did not match.', 'error');
    }
  }
  async function regenBackupCodes(){
    var pw = '';
    if (window.__bsafeLocalPasswordAuth) {
      pw = prompt('Enter your password to regenerate backup codes:');
      if (!pw) return;
    }
    var body = {}; if (pw) body.password = pw;
    var r = await window.api('/api/auth/totp/backup-codes', 'POST', body);
    if (r && r.status === 'ok') { showBackupCodes(r.backup_codes || []); window.setMsg('New backup codes generated. Your old codes no longer work.', 'success'); }
    else { window.setMsg((r && r.error) || 'Failed.', 'error'); }
  }
  async function deleteAccount(){
    var pwEl = document.getElementById('delPw');
    var emEl = document.getElementById('delConfirmEmail');
    var btn = document.getElementById('deleteAccountBtn');
    if (!btn) return;
    var payload;
    if (window.__bsafeLocalPasswordAuth) {
      if (!pwEl) return;
      var pw = String(pwEl.value || '').trim();
      if (!pw) { window.setMsg('Enter your password to confirm.', 'error'); return; }
      payload = { password: pw };
    } else {
      if (!emEl) return;
      var em = String(emEl.value || '').trim().toLowerCase();
      if (!em) { window.setMsg('Enter your full account email to confirm.', 'error'); return; }
      payload = { confirmEmail: em };
    }
    if (!confirm('Are you sure? This will permanently delete your account and all data. You will be signed out.')) return;
    btn.disabled = true;
    btn.textContent = 'Deleting...';
    var r = await window.api('/api/account/delete', 'POST', payload);
    if (r.status === 'ok') {
      window.setMsg('Account deleted. Redirecting...', 'success');
      setTimeout(function(){ window.location.href = base + '/'; }, 800);
    } else {
      window.setMsg(r.error || 'Failed.', 'error');
      btn.disabled = false;
      btn.textContent = 'Delete my account';
    }
  }
  document.getElementById('saveProfileBtn') && document.getElementById('saveProfileBtn').addEventListener('click', saveProfile);
  var mfaRadios = document.querySelectorAll('input[name=mfaMethod]');
  for (var mi = 0; mi < mfaRadios.length; mi++) mfaRadios[mi].addEventListener('change', onMfaMethodChange);
  var totpConfirmBtn = document.getElementById('totpConfirmBtn');
  if (totpConfirmBtn) totpConfirmBtn.addEventListener('click', confirmTotp);
  var totpCodeEl = document.getElementById('totpCode');
  if (totpCodeEl) totpCodeEl.addEventListener('keydown', function(e){ if (e.key === 'Enter') confirmTotp(); });
  var totpCancelBtn = document.getElementById('totpCancelBtn');
  if (totpCancelBtn) totpCancelBtn.addEventListener('click', function(){ toggleHidden('totpSetup', true); load(); });
  var totpBackupDoneBtn = document.getElementById('totpBackupDoneBtn');
  if (totpBackupDoneBtn) totpBackupDoneBtn.addEventListener('click', function(){ toggleHidden('totpBackup', true); load(); });
  var totpBackupCopyBtn = document.getElementById('totpBackupCopyBtn');
  if (totpBackupCopyBtn) totpBackupCopyBtn.addEventListener('click', function(){
    var codes = (window.__totpBackupCodes || []).join('\n');
    if (navigator.clipboard && codes) { navigator.clipboard.writeText(codes).then(function(){ window.setMsg('Backup codes copied.', 'success'); }, function(){ window.setMsg('Copy failed.', 'error'); }); }
  });
  var totpRegenBtn = document.getElementById('totpRegenBtn');
  if (totpRegenBtn) totpRegenBtn.addEventListener('click', regenBackupCodes);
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
  var changePwBtn = document.getElementById('changePwBtn');
  if (changePwBtn) changePwBtn.addEventListener('click', changePassword);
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
  function initAccountPage() {
    initAccountTabs();
    load();
  }
  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', initAccountPage);
  } else {
    initAccountPage();
  }
})();
