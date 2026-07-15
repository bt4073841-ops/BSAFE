/* BSAFE Manager Dashboard - main application logic */
'use strict';

const API = '/api';
const LIC_SERVER_URL = 'https://www.bsafesoft.com';
/** Licensing server URL for remote license-activate (portal base from settings when configured). */
var effectiveLicenseServerUrl = LIC_SERVER_URL;
/** True after last /api/settings load when portal credential is stored on the Manager. */
var portalJwtConfigured = false;
/** License tab: allow --dont-verify-cert only when Manager host has HKLM\SOFTWARE\bsafe\Manager ShowLicenseDontVerifyCert = 1. */
var showLicenseDontVerifyUi = false;
/** Licenses from last successful portal overview (for License tab dropdown). */
var portalAccountLicenses = [];
var csrfToken = '';

// ---------------------------------------------------------------------------
// Mobile sidebar toggle
// ---------------------------------------------------------------------------
function toggleSidebar() {
  var sb = document.getElementById('sidebar');
  var ov = document.getElementById('sidebarOverlay');
  if (!sb) return;
  sb.classList.toggle('open');
  if (ov) ov.classList.toggle('show');
}
function closeSidebar() {
  var sb = document.getElementById('sidebar');
  var ov = document.getElementById('sidebarOverlay');
  if (sb) sb.classList.remove('open');
  if (ov) ov.classList.remove('show');
}

// ---------------------------------------------------------------------------
// Toast notification system
// ---------------------------------------------------------------------------
function showToast(message, type = 'info', duration = 4000) {
  const container = document.getElementById('toastContainer');
  if (!container) return;
  const el = document.createElement('div');
  el.className = 'toast toast-' + type;
  el.textContent = message;
  el.onclick = function () {
    el.classList.add('toast-out');
    setTimeout(function () { el.remove(); }, 300);
  };
  container.appendChild(el);
  setTimeout(function () {
    if (el.parentNode) {
      el.classList.add('toast-out');
      setTimeout(function () { el.remove(); }, 300);
    }
  }, duration);
}

// ---------------------------------------------------------------------------
// Central API wrapper
// ---------------------------------------------------------------------------
async function api(method, path, body = null) {
  const opts = { method: method, headers: {} };
  if (body !== null) {
    opts.headers['Content-Type'] = 'application/json';
    opts.body = JSON.stringify(body);
  }
  if (csrfToken && (method === 'POST' || method === 'PUT' || method === 'PATCH' || method === 'DELETE')) {
    opts.headers['X-CSRF-Token'] = csrfToken;
  }
  try {
    const r = await fetch(path, opts);
    let data = null;
    const ct = r.headers.get('content-type') || '';
    if (ct.indexOf('json') >= 0) {
      data = await r.json().catch(function () { return null; });
    } else {
      const txt = await r.text().catch(function () { return ''; });
      try { data = JSON.parse(txt); } catch (_) { data = txt; }
    }
    if (r.status === 401) {
      window.location.href = '/login';
      return { ok: false, data: data, status: 401, error: 'Unauthorized' };
    }
    if (r.status === 403) {
      var errDetail = (data && data.error) ? data.error : 'Forbidden';
      if (errDetail.indexOf('CSRF') >= 0) {
        showToast('Session expired. Refreshing...', 'error');
        setTimeout(function () { window.location.reload(); }, 1500);
      } else {
        showToast('Permission denied: ' + errDetail, 'error');
      }
      return { ok: false, data: data, status: 403, error: errDetail };
    }
    if (r.status >= 500 && r.status !== 502 && r.status !== 504) {
      showToast('Server error', 'error');
      return { ok: false, data: data, status: r.status, error: 'Server error' };
    }
    if (!r.ok) {
      const errMsg = (data && data.error) ? data.error : 'Request failed';
      return { ok: false, data: data, status: r.status, error: errMsg };
    }
    return { ok: true, data: data, status: r.status, error: null };
  } catch (e) {
    showToast('Connection failed', 'error');
    return { ok: false, data: null, status: 0, error: e.message || 'Network error' };
  }
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
let reports = [], agents = [], activities = [], machineCommands = [], scheduledCommands = [], groups = [];
/** Persisted agent log events (backup schedule, retention, etc.) from POST /api/agent_log; survives agent offline. */
let agentLogs = [];
let managerCfg = null, currentUser = '', currentRole = '', selMachine = '', selPlan = '';
let agentSearchTerm = '', machineSearchTerm = '';
/** When set, Recent Reports table shows only rows with this result (success | warning | failure). Cleared when opening Reports from the sidebar. */
let reportResultFilter = '';
let selectedAgents = new Set();

let queueCommandInFlight = false;
let disconnectInFlight = false;
let commandPollHandle = null;
let schedEditCommandId = '';

// Recover tab: mirrors Configurator repo browser (remote agent / headless servers)
var recoverSelectedManifest = '';
var recoverSelectedSnapshotKind = ''; // 'volume' | 'disk' | ''
var recoverManifestBrowsePath = '\\';
var recoverManifestLastItems = [];
var recoverBrowseSelected = null; // { path, type, name }
var recoverManifestBrowseDelegated = false;
/** Recover sub-tab layout: home | browse | image | baremetal (matches agent wizard steps). */
var recoverUiView = 'home';
/** When set, overrides the agent default repo for this recover session. */
var recoverOverrideRepo = '';
/** SMB creds from the last remote-fs browse dialog (used for list_snapshots after picking a UNC repo). */
var recoverSessionUncUser = '';
var recoverSessionUncPass = '';
/** Cached disk volume rows for the currently selected .bdm. */
var recoverDiskVolumes = [];
/** Bumped on each loadRemoteSnapshots() so stale IPC completions do not overwrite the table. */
var recoverSnapshotsLoadGen = 0;
/** Cached repo preview flags for flow UI (encrypted / unlockOk / counts). */
var recoverRepoMeta = { encrypted: false, unlockOk: true, hasPassword: false, manifestCount: 0, diskManifestCount: 0 };
/** Base64 BSFRKE1 escrow uploaded from this browser session (sent to agent per IPC). */
var recoverEscrowB64Session = '';
var recoverEscrowUploadName = '';
/** recover flow: none | opening | unlock | pick_snapshot | browse | ready */
var recoverFlowStep = 'none';

function recoverLoadingHtml(message) {
  return '<div class="recover-loading" role="status" aria-live="polite"><span class="recover-spinner" aria-hidden="true"></span><span>' + escHtml(message || 'Working...') + '</span></div>';
}

function recoverShowFlowBanner(show) {
  var el = document.getElementById('recoverFlowBanner');
  if (el) el.style.display = show ? '' : 'none';
}

function recoverUpdateFlowUi() {
  var banner = document.getElementById('recoverFlowBanner');
  var unlock = document.getElementById('recoverUnlockPanel');
  var statusEl = document.getElementById('recoverFlowStatus');
  var repo = recoverEffectiveRepo();
  if (!repo || recoverFlowStep === 'none') {
    recoverShowFlowBanner(false);
    if (unlock) unlock.style.display = 'none';
    if (statusEl) statusEl.textContent = '';
    return;
  }
  recoverShowFlowBanner(true);
  var enc = recoverRepoMeta.encrypted === true || recoverRepoMeta.encrypted === '1';
  var unlocked = !enc || recoverRepoMeta.unlockOk === true || recoverRepoMeta.unlockOk === '1';
  var needsUnlock = enc && !unlocked;
  if (unlock) {
    unlock.style.display = needsUnlock ? '' : 'none';
    unlock.classList.toggle('recover-unlock-panel--urgent', needsUnlock && recoverFlowStep === 'unlock');
  }
  if (banner) {
    function stepClass(id) {
      if (recoverFlowStep === id) return ' recover-flow-step--active';
      var order = ['opening', 'unlock', 'pick_snapshot', 'browse'];
      var cur = order.indexOf(recoverFlowStep);
      var mine = order.indexOf(id);
      if (cur < 0) return '';
      if (mine < cur) return ' recover-flow-step--done';
      if (needsUnlock && id === 'unlock' && mine > cur) return ' recover-flow-step--blocked';
      if (!needsUnlock && id === 'unlock') return ' recover-flow-step--skip';
      return '';
    }
    var h = '<div class="recover-flow-steps" role="list" aria-label="Recovery steps">';
    h += '<div class="recover-flow-step' + stepClass('opening') + '" role="listitem"><span class="recover-flow-step-num">1</span><span class="recover-flow-step-text"><strong>Open repository</strong><span class="detail">Path on the agent</span></span></div>';
    if (enc) {
      h += '<div class="recover-flow-step' + stepClass('unlock') + '" role="listitem"><span class="recover-flow-step-num">2</span><span class="recover-flow-step-text"><strong>Unlock encrypted repo</strong><span class="detail">bsafe.bse password</span></span></div>';
    }
    var snapNum = enc ? '3' : '2';
    var browseNum = enc ? '4' : '3';
    h += '<div class="recover-flow-step' + stepClass('pick_snapshot') + '" role="listitem"><span class="recover-flow-step-num">' + snapNum + '</span><span class="recover-flow-step-text"><strong>Choose snapshot</strong><span class="detail">Pick a row in the list</span></span></div>';
    h += '<div class="recover-flow-step' + stepClass('browse') + '" role="listitem"><span class="recover-flow-step-num">' + browseNum + '</span><span class="recover-flow-step-text"><strong>Browse or extract</strong><span class="detail">Files inside the snapshot</span></span></div>';
    h += '</div>';
    banner.innerHTML = h;
  }
  if (statusEl) {
    statusEl.style.display = repo && recoverFlowStep !== 'none' ? '' : 'none';
    var msg = '';
    if (recoverFlowStep === 'opening') msg = 'Connecting to the agent and reading repository info...';
    else if (recoverFlowStep === 'unlock') msg = 'This backup is encrypted. Enter the repository password below, then click Unlock & continue.';
    else if (recoverFlowStep === 'pick_snapshot') {
      var n = parseInt(recoverRepoMeta.manifestCount || '0', 10) + parseInt(recoverRepoMeta.diskManifestCount || '0', 10);
      msg = n > 0
        ? ('Found ' + n + ' snapshot' + (n !== 1 ? 's' : '') + '. Click a row in the list below to open the file browser.')
        : 'No snapshots found at this path. Check the folder or SMB credentials.';
    } else if (recoverFlowStep === 'browse') {
      msg = recoverSelectedManifest
        ? ('Browsing ' + recoverSelectedManifest + '. Double-click folders; select a file to extract.')
        : 'Select a volume snapshot to browse files.';
    }
    statusEl.textContent = msg;
  }
  var snapHint = document.getElementById('recoverSnapHint');
  if (snapHint && recoverFlowStep === 'opening') snapHint.textContent = 'Loading snapshots...';
}

function normalizeRecoverRepoPath(raw) {
  var t = String(raw || '').trim();
  if (!t) return '';
  var norm = t.replace(/\//g, '\\');
  while (norm.length > 1 && (norm[norm.length - 1] === '\\' || norm[norm.length - 1] === '/')) norm = norm.slice(0, -1);
  // Accept either the plain (bsafe.bst) or encrypted (bsafe.bse) repo database;
  // an encrypted repo only has bsafe.bse on disk. Strip it to get the repo folder.
  if (/\\bsafe\.bs[te]$/i.test(norm) || /^bsafe\.bs[te]$/i.test(norm)) {
    var cut = norm.lastIndexOf('\\');
    return cut > 0 ? norm.substring(0, cut) : norm;
  }
  if (/\.bsm$/i.test(norm)) {
    var m = norm.match(/^(.*)\\([^\\]+)\\manifests\\[^\\]+\.bsm$/i);
    if (m) return m[1];
  }
  if (/\.bdm$/i.test(norm)) {
    var m2 = norm.match(/^(.*)\\([^\\]+)\\disks\\[^\\]+\.bdm$/i);
    if (m2) return m2[1];
  }
  return norm;
}

function recoverEffectiveRepo() {
  if (recoverOverrideRepo) return recoverOverrideRepo;
  var ag = agents.find(function (a) { return a.machine === selMachine; });
  var r = (ag && ag.repo) ? String(ag.repo).trim() : '';
  return r ? normalizeRecoverRepoPath(r) : '';
}

function recoverSetRepo(path, opts) {
  recoverOpenRepoAsync(path, opts);
}

async function recoverOpenRepoAsync(path, opts) {
  opts = opts || {};
  var norm = normalizeRecoverRepoPath(path);
  recoverOverrideRepo = norm;
  var inp = document.getElementById('recoverRepoInput');
  if (inp) inp.value = norm || '';
  var autoDest = recoverDestNameForRepo(norm);
  var destSel = document.getElementById('recoverBrowseDestSelect');
  if (destSel && autoDest) destSel.value = autoDest;
  recoverSelectedManifest = '';
  recoverSelectedSnapshotKind = '';
  recoverManifestBrowsePath = '\\';
  recoverBrowseSelected = null;
  recoverManifestLastItems = [];
  recoverFlowStep = 'opening';
  recoverUpdateFlowUi();
  if (opts.goBrowse) rcvShowView('browse');
  showToast('Opening repository on the agent...', 'info');
  await loadRepoPreview();
  if (recoverRepoMeta.encrypted && recoverRepoMeta.unlockOk !== '1' && !recoverCryptoSupplied()) {
    recoverFlowStep = 'unlock';
    recoverUpdateFlowUi();
    var pwEl = document.getElementById('recoverBrowseEncryptPw');
    if (pwEl) {
      try { pwEl.focus(); } catch (_) {}
    }
    var unlockMsg = document.getElementById('recoverUnlockMsg');
    if (unlockMsg) unlockMsg.innerHTML = '<div class="detail">Enter the repository password from the backup plan, or use the <strong>recovery escrow</strong> section below if you only have the offline .bsescrow file and recovery passphrase.</div>';
    await loadRemoteSnapshots();
    recoverUpdateFlowUi();
    return;
  }
  recoverFlowStep = 'pick_snapshot';
  recoverUpdateFlowUi();
  await loadRemoteSnapshots();
  recoverUpdateFlowUi();
}

function recoverResetRepo() {
  recoverOverrideRepo = '';
  recoverFlowStep = 'none';
  recoverRepoMeta = { encrypted: false, unlockOk: true, hasPassword: false, manifestCount: 0, diskManifestCount: 0 };
  recoverEscrowB64Session = '';
  recoverEscrowUploadName = '';
  recoverClearEscrowUpload();
  var ag = agents.find(function (a) { return a.machine === selMachine; });
  var def = (ag && ag.repo) ? normalizeRecoverRepoPath(ag.repo) : '';
  var inp = document.getElementById('recoverRepoInput');
  if (inp) inp.value = def;
  recoverUpdateFlowUi();
  loadRepoPreview();
  loadRemoteSnapshots();
}

function recoverApplyRepoInput() {
  var inp = document.getElementById('recoverRepoInput');
  if (!inp) return;
  var v = inp.value.trim();
  if (!v) { recoverResetRepo(); return; }
  recoverOpenRepoAsync(v, { goBrowse: recoverUiView === 'browse' });
}

async function loadRepoPreview() {
  var el = document.getElementById('recoverRepoPreview');
  if (!el) return;
  var repo = recoverEffectiveRepo();
  if (!repo) {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">No repository path. On <strong>Recover → Browse files</strong> use <strong>Browse repository</strong>, or enter a path above.</span>';
    recoverRefreshRepoEncryptHint();
    recoverUpdateFlowUi();
    return;
  }
  el.innerHTML = recoverLoadingHtml('Reading repository on the agent...');
  var fields = { repo: repo };
  recoverApplyDestCreds(fields);
  var r = await agentIpc('recover_repo_preview', fields);
  if (!ipcOk(r)) {
    el.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>';
    recoverRefreshRepoEncryptHint();
    return;
  }
  var d;
  try { d = JSON.parse(ipcFields(r).data || '{}'); } catch (_) { d = {}; }
  if (!d.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(d.error || 'Unknown error') + '</div>'; recoverRefreshRepoEncryptHint(); recoverUpdateFlowUi(); return; }
  recoverRepoMeta = {
    encrypted: d.encrypted === '1',
    unlockOk: d.encrypted !== '1' || d.unlockOk === '1',
    hasPassword: d.hasPassword === '1',
    manifestCount: parseInt(d.manifestCount || '0', 10) || 0,
    diskManifestCount: parseInt(d.diskManifestCount || '0', 10) || 0
  };
  var h = '<div class="recover-preview-grid">';
  if (d.encrypted === '1' && d.unlockOk !== '1') {
    h += '<div class="recover-preview-item" style="grid-column:1/-1"><span class="recover-preview-label">Encrypted repo</span><span class="recover-preview-value" style="color:var(--yellow-text)"><strong>bsafe.bse</strong> detected. Enter the encryption password in the panel below and click <strong>Unlock &amp; continue</strong> before browsing files.</span></div>';
  } else if (d.encrypted === '1') {
    h += '<div class="recover-preview-item" style="grid-column:1/-1"><span class="recover-preview-label">Encrypted repo</span><span class="recover-preview-value" style="color:var(--green-text)">Unlocked. You can pick a snapshot and browse files.</span></div>';
  }
  if (d.computerName) h += '<div class="recover-preview-item"><span class="recover-preview-label">Computer</span><span class="recover-preview-value">' + escHtml(d.computerName) + '</span></div>';
  if (d.volumes) h += '<div class="recover-preview-item"><span class="recover-preview-label">Volumes</span><span class="recover-preview-value">' + escHtml(d.volumes) + '</span></div>';
  var mCount = parseInt(d.manifestCount || '0', 10);
  var dCount = parseInt(d.diskManifestCount || '0', 10);
  h += '<div class="recover-preview-item"><span class="recover-preview-label">Snapshots</span><span class="recover-preview-value">' + mCount + ' volume' + (mCount !== 1 ? 's' : '') + ', ' + dCount + ' disk' + (dCount !== 1 ? 's' : '') + '</span></div>';
  if (d.lastStarted) h += '<div class="recover-preview-item"><span class="recover-preview-label">Last backup</span><span class="recover-preview-value">' + escHtml(d.lastStarted) + (d.lastResult ? ' (' + escHtml(d.lastResult) + ')' : '') + '</span></div>';
  if (d.latestTs) h += '<div class="recover-preview-item"><span class="recover-preview-label">Latest snapshot</span><span class="recover-preview-value">' + escHtml(d.latestTs) + (d.latestVolume ? ' - ' + escHtml(d.latestVolume) : '') + '</span></div>';
  if (d.lastError) h += '<div class="recover-preview-item"><span class="recover-preview-label">Last error</span><span class="recover-preview-value" style="color:var(--red-text)">' + escHtml(d.lastError) + '</span></div>';
  h += '</div>';
  el.innerHTML = h;
  recoverRefreshRepoEncryptHint();
  recoverUpdateFlowUi();
}

function recoverDestNameForRepo(repo) {
  var norm = normalizeRecoverRepoPath(repo || '');
  if (!norm) return '';
  var normLower = norm.toLowerCase();
  for (var i = 0; i < cachedDestinations.length; i++) {
    var d = cachedDestinations[i];
    var p = normalizeRecoverRepoPath(d.repo || d.Repo || d.path || d.Path || '');
    if (p && p.toLowerCase() === normLower) return String(d.name || d.Name || '').trim();
  }
  return '';
}

function recoverApplyDestCreds(fields) {
  if (!fields) return;
  var repo = fields.repo || recoverEffectiveRepo();
  var destName = recoverDestNameForRepo(repo);
  var destSel = document.getElementById('recoverBrowseDestSelect');
  if (destSel && destSel.value) destName = String(destSel.value || '').trim() || destName;
  if (destName) fields.destination = destName;
  if (repo && /^\\\\/.test(repo)) {
    if (!fields.unc_user && recoverSessionUncUser) fields.unc_user = recoverSessionUncUser;
    if (fields.unc_password == null && recoverSessionUncPass) fields.unc_password = recoverSessionUncPass;
  }
  recoverApplyEscrowFields(fields);
  if (!recoverHasEscrowFile()) {
    var pw = recoverEffectiveEncryptionPw();
    if (pw && !fields.password) fields.password = pw;
  }
}

function recoverUint8ToBase64(bytes) {
  var s = '';
  for (var i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
  return btoa(s);
}

function recoverEffectiveEscrowPath() {
  var el = document.getElementById('recoverEscrowPath');
  return String(el && el.value || '').trim();
}

function recoverEffectiveEscrowRecoveryPw() {
  var el = document.getElementById('recoverEscrowRecoveryPw');
  return recoverNormalizeEncryptPw(el && el.value);
}

function recoverEffectiveEscrowBinding() {
  var el = document.getElementById('recoverEscrowBinding');
  return String(el && el.value || '').trim().replace(/^[\r\n\uFEFF]+|[\r\n\uFEFF]+$/g, '');
}

function recoverHasEscrowFile() {
  return !!(recoverEscrowB64Session || recoverEffectiveEscrowPath());
}

function recoverCryptoSupplied() {
  if (recoverEffectiveEncryptionPw()) return true;
  return recoverHasEscrowFile() && recoverEffectiveEscrowRecoveryPw().length >= 8;
}

function recoverApplyEscrowFields(fields) {
  if (!fields || !recoverHasEscrowFile()) return;
  if (recoverEscrowB64Session) fields.recovery_escrow_b64 = recoverEscrowB64Session;
  else if (recoverEffectiveEscrowPath()) fields.recovery_escrow = recoverEffectiveEscrowPath();
  var rpw = recoverEffectiveEscrowRecoveryPw();
  if (rpw) fields.recovery_password = rpw;
  var bind = recoverEffectiveEscrowBinding();
  if (bind) fields.escrow_binding_repo_path = bind;
}

function recoverBrowseEscrowOnAgent() {
  openRemoteFsBrowser(null, {
    pick: 'file',
    modalTitle: 'Select .bsescrow file on the agent',
    onApply: function (p) {
      var el = document.getElementById('recoverEscrowPath');
      if (el) el.value = p;
      recoverEscrowB64Session = '';
      recoverEscrowUploadName = '';
      var lab = document.getElementById('recoverEscrowUploadLabel');
      if (lab) lab.textContent = '';
    }
  });
}

function recoverOnEscrowFileUpload(input) {
  var f = input && input.files && input.files[0];
  if (!f) return;
  if (f.size !== 124) {
    showToast('Not a valid .bsescrow file (expected 124 bytes).', 'error');
    input.value = '';
    return;
  }
  var reader = new FileReader();
  reader.onload = function () {
    recoverEscrowB64Session = recoverUint8ToBase64(new Uint8Array(reader.result));
    recoverEscrowUploadName = f.name || 'escrow.bsescrow';
    var pathEl = document.getElementById('recoverEscrowPath');
    if (pathEl) pathEl.value = '';
    var lab = document.getElementById('recoverEscrowUploadLabel');
    if (lab) lab.textContent = 'Uploaded from this PC: ' + recoverEscrowUploadName;
  };
  reader.onerror = function () {
    showToast('Could not read the escrow file.', 'error');
  };
  reader.readAsArrayBuffer(f);
}

function recoverClearEscrowUpload() {
  recoverEscrowB64Session = '';
  recoverEscrowUploadName = '';
  var lab = document.getElementById('recoverEscrowUploadLabel');
  if (lab) lab.textContent = '';
  var up = document.getElementById('recoverEscrowFileUpload');
  if (up) up.value = '';
}

/** Strip paste noise only; preserve leading/trailing spaces to match Agent when saving passwords. */
function recoverNormalizeEncryptPw(raw) {
  return String(raw ?? '').replace(/^[\r\n\uFEFF]+|[\r\n\uFEFF]+$/g, '');
}

/** Repo encryption override for manifest browse/extract (empty lets the agent use Credential Manager). */
function recoverEffectiveEncryptionPw() {
  var el = document.getElementById('recoverBrowseEncryptPw');
  var v = recoverNormalizeEncryptPw(el && el.value);
  return /\S/.test(v) ? v : '';
}

async function recoverRefreshRepoEncryptHint() {
  var note = document.getElementById('recoverRepoEncryptCredNote');
  if (!note) return;
  var repo = recoverEffectiveRepo();
  if (!repo || typeof selMachine === 'undefined' || !selMachine) {
    note.style.display = 'none';
    note.textContent = '';
    return;
  }
  note.style.display = 'block';
  var r = await agentIpc('has_repo_encrypt_password', { repo: repo });
  if (ipcOk(r) && String(ipcFields(r).has || '') === '1') {
    note.innerHTML =
      'Credential Manager on this agent already has a stored repo encryption password for this path (usually from <strong>Add plan</strong> with encryption). Leave the box empty so browse/extract reuse it.';
  } else {
    note.innerHTML =
      'Encrypted repo: type the password here, click <strong>Save to agent</strong> to reuse later, or set it when saving an encrypted backup plan on this machine.';
  }
}

async function recoverTryUnlockPassword() {
  var repo = recoverEffectiveRepo();
  var msgEl = document.getElementById('recoverUnlockMsg');
  if (!repo) {
    showToast('Set the repository path first.', 'error');
    return;
  }
  var useEscrow = recoverHasEscrowFile();
  var pw = recoverEffectiveEncryptionPw();
  var rpw = recoverEffectiveEscrowRecoveryPw();
  if (useEscrow) {
    if (!rpw || rpw.length < 8) {
      showToast('Enter the recovery escrow passphrase (at least 8 characters).', 'error');
      if (msgEl) msgEl.innerHTML = '<div class="msg-err">Recovery escrow passphrase is required when using a .bsescrow file.</div>';
      return;
    }
  } else if (!pw) {
    showToast('Enter the repository encryption password, or choose an escrow file below.', 'error');
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">Password is required to unlock bsafe.bse (unless using recovery escrow).</div>';
    return;
  } else if (pw.length < 8) {
    showToast('Password must be at least 8 characters.', 'error');
    return;
  }
  if (msgEl) msgEl.innerHTML = recoverLoadingHtml(useEscrow ? 'Checking escrow on the agent...' : 'Checking password on the agent...');
  var fields = { repo: repo };
  recoverApplyDestCreds(fields);
  var r = await agentIpc('recover_repo_preview', fields);
  if (!ipcOk(r)) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>';
    return;
  }
  var d;
  try { d = JSON.parse(ipcFields(r).data || '{}'); } catch (_) { d = {}; }
  if (!d.ok || d.unlockOk !== '1') {
    if (useEscrow) {
      if (msgEl) msgEl.innerHTML = '<div class="msg-err">Escrow unlock failed. Check the .bsescrow file, recovery passphrase, and binding-path override (from recovery_kit.txt) if the repo path changed.</div>';
    } else {
      if (msgEl) msgEl.innerHTML = '<div class="msg-err">That password did not unlock this repository. If you lost the repo password, use recovery escrow below.</div>';
    }
    return;
  }
  if (!useEscrow && pw) {
    var sr = await agentIpc('set_repo_encrypt_password', { repo: repo, password: pw });
    if (!ipcOk(sr)) {
      if (msgEl) msgEl.innerHTML = '<div class="msg-err">Unlocked for this session but could not save to the agent: ' + escHtml(ipcErrMsg(sr)) + '</div>';
    } else {
      if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Repository unlocked. Loading snapshots...</div>';
    }
  } else {
    if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Repository unlocked via escrow. Loading snapshots...</div>';
  }
  recoverFlowStep = 'pick_snapshot';
  await loadRepoPreview();
  await loadRemoteSnapshots();
  recoverUpdateFlowUi();
  showToast('Repository unlocked. Pick a snapshot to browse files.', 'success');
}

async function recoverSaveEncryptPasswordToAgent() {
  var repo = recoverEffectiveRepo();
  if (!repo) {
    showToast('Set the repository path first.', 'error');
    return;
  }
  var pw = recoverEffectiveEncryptionPw();
  if (!pw) {
    showToast('Type the encryption password in the box first.', 'error');
    return;
  }
  if (pw.length < 8) {
    showToast('Password must be at least 8 characters.', 'error');
    return;
  }
  var r = await agentIpc('set_repo_encrypt_password', { repo: repo, password: pw });
  if (!ipcOk(r)) {
    showToast(ipcErrMsg(r), 'error');
    return;
  }
  showToast('Encryption password stored on the agent (Credential Manager).', 'success');
  recoverRefreshRepoEncryptHint();
  await loadRepoPreview();
  await loadRemoteSnapshots();
  recoverUpdateFlowUi();
}

function recoverBrowseForRepo() {
  openRemoteFsBrowser('recoverRepoInput', {
    pick: 'any',
    modalTitle: 'Browse for backup repository',
    onApply: function (p) { recoverSetRepo(p); }
  });
}

/** Recover → Browse files: open agent filesystem at This PC (or current repo), pick bsafe.bst or repo folder; UNC creds are in the dialog (SMB sign-in). */
function recoverBrowsePickRepository() {
  var seed = recoverEffectiveRepo() || '';
  openRemoteFsBrowser(null, {
    pick: 'any',
    seedPath: seed,
    modalTitle: 'Browse for backup repository',
    onApply: function (p) {
      recoverOpenRepoAsync(p, { goBrowse: true });
      loadRemoteDestinations().then(function () { recoverPopulateDestDropdown(); });
    }
  });
}

function recoverFindBst() {
  var repo = recoverEffectiveRepo();
  openRemoteFsBrowser(null, {
    pick: 'file',
    seedPath: repo || '',
    onApply: function (path) {
      recoverSetRepo(path);
    }
  });
  setTimeout(function () { remoteFsFindBst(); }, 300);
}

function updateRecoverCrumbHtml() {
  var el = document.getElementById('recoverCrumb');
  if (!el) return;
  var v = recoverUiView;
  if (v === 'home') {
    el.innerHTML = '<span class="bc-current">Recover</span>';
  } else if (v === 'browse') {
    el.innerHTML = '<a href="#" class="bc-link" onclick="rcvShowView(\'home\');return false">Recover</a><span class="bc-sep">&#8250;</span><span class="bc-current">Browse files</span>';
  } else if (v === 'image') {
    el.innerHTML = '<a href="#" class="bc-link" onclick="rcvShowView(\'home\');return false">Recover</a><span class="bc-sep">&#8250;</span><span class="bc-current">Restore to Image</span>';
  } else if (v === 'baremetal') {
    el.innerHTML = '<a href="#" class="bc-link" onclick="rcvShowView(\'home\');return false">Recover</a><span class="bc-sep">&#8250;</span><span class="bc-current">Bare Metal Recovery</span>';
  }
}

function rcvShowView(v) {
  recoverUiView = v;
  var home = document.getElementById('rcvHome');
  var browse = document.getElementById('rcvBrowse');
  var img = document.getElementById('rcvImage');
  var bm = document.getElementById('rcvBareMetal');
  var rv = document.getElementById('rcvRestoreVerifyWrap');
  function vis(el, on) { if (el) el.style.display = on ? '' : 'none'; }
  vis(home, v === 'home');
  vis(browse, v === 'browse');
  vis(img, v === 'image');
  vis(bm, v === 'baremetal');
  vis(rv, v === 'image' || v === 'baremetal');
  updateRecoverCrumbHtml();
  recoverUpdateFlowUi();
}

// ---------------------------------------------------------------------------
// Dashboard WebSocket connection
// ---------------------------------------------------------------------------
let dashWs = null;
let dashWsReady = false;
let dashWsReconnectTimer = null;
const dashWsPending = {};  // reqId -> { resolve, reject, timer }

// E3: track the highest event sequence we've successfully processed so we
// can ask the manager for a delta on reconnect instead of either (a)
// silently missing events that fired during the gap or (b) doing a full
// /api/* refresh on every disconnect blip. dashWsLastSeq is null until we
// see our first sequenced frame from the server.
let dashWsLastSeq = null;
let dashWsResuming = false;

function dashWsConnect() {
  if (dashWs && (dashWs.readyState === WebSocket.CONNECTING || dashWs.readyState === WebSocket.OPEN)) return;
  const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
  dashWs = new WebSocket(proto + '//' + location.host + '/ws/dashboard');

  dashWs.onopen = function () {
    dashWsReady = true;
    if (dashWsReconnectTimer) { clearTimeout(dashWsReconnectTimer); dashWsReconnectTimer = null; }
    // Subscribe to all agent events for the dashboard overview
    dashWs.send(JSON.stringify({ type: 'subscribe', machine: '*' }));
    if (dashWsLastSeq != null) {
      // E3: ask the manager to replay any events that were broadcast while
      // we were disconnected. dashWsResuming gates the initial /api/* full
      // refresh: if the server can satisfy the resume, we skip the heavy
      // refresh; if not (resume_failed or no seq buffered), we fall back.
      dashWsResuming = true;
      try { dashWs.send(JSON.stringify({ type: 'resume', last_seq: dashWsLastSeq })); } catch (_) { dashWsResuming = false; }
      var info = document.getElementById('refreshInfo');
      if (info) info.textContent = 'Reconnecting - catching up';
    } else {
      refresh();
    }
    touchLiveIndicator();
  };

  dashWs.onmessage = function (ev) {
    var msg;
    try { msg = JSON.parse(ev.data); } catch (_) { return; }
    dashWsDispatch(msg);
  };

  dashWs.onclose = function () {
    dashWsReady = false;
    dashWs = null;
    // Reject all pending queries
    for (var key in dashWsPending) {
      var p = dashWsPending[key];
      clearTimeout(p.timer);
      p.resolve({ ok: false, error: 'WebSocket disconnected' });
      delete dashWsPending[key];
    }
    // Auto-reconnect after 3s
    if (!dashWsReconnectTimer) {
      dashWsReconnectTimer = setTimeout(function () {
        dashWsReconnectTimer = null;
        dashWsConnect();
      }, 3000);
    }
  };

  dashWs.onerror = function () {
    // onclose will fire after this
  };
}

function activityMergeKey(a) {
  if (!a) return '';
  return String(a.machine || '') + '|' + normalizePlanName(a.plan_name) + '|' + String(a.operation || '') + '|' + String(a.volume || '');
}

function upsertActivityLocal(act) {
  if (!act || !act.machine) return;
  var k = activityMergeKey(act);
  var idx = -1;
  for (var i = 0; i < activities.length; i++) {
    if (activityMergeKey(activities[i]) === k) { idx = i; break; }
  }
  if (idx >= 0) activities[idx] = act;
  else activities.push(act);
  if (activities.length > 600) {
    activities.sort(function (a, b) { return String(b.timestamp || '').localeCompare(String(a.timestamp || '')); });
    activities.length = 600;
  }
}

function upsertReportLocal(rep) {
  if (!rep || !rep.machine) return;
  var plan = normalizePlanName(rep.plan_name || 'default');
  var finished = String(rep.finished || '');
  if (finished) {
    for (var i = 0; i < reports.length; i++) {
      var r = reports[i];
      if (r.machine === rep.machine &&
          String(r.operation || '').toLowerCase() === String(rep.operation || '').toLowerCase() &&
          normalizePlanName(r.plan_name) === plan &&
          String(r.finished || '') === finished) {
        reports[i] = rep;
        return;
      }
    }
  }
  reports.unshift(rep);
  if (reports.length > 600) reports.length = 600;
}

function upsertAgentLogLocal(log) {
  if (!log || !log.machine) return;
  var id = log.id || '';
  var ix = -1;
  if (id) {
    for (var i = 0; i < agentLogs.length; i++) {
      if (agentLogs[i].id === id) { ix = i; break; }
    }
  }
  if (ix >= 0) agentLogs[ix] = log;
  else {
    agentLogs.push(log);
    if (agentLogs.length > 1400) agentLogs.splice(0, agentLogs.length - 1400);
  }
}

function touchLiveIndicator() {
  var info = document.getElementById('refreshInfo');
  if (info && dashWsReady) info.textContent = 'Live - last event ' + fmtNowTime();
}

function dashWsDispatch(msg) {
  var type = msg.type || '';

  // E3: every server-originated broadcast carries a monotonic "seq" field.
  // Record the latest one we've seen so a future reconnect can ask for the
  // delta. Non-broadcast frames (ipc_result, hello, ping, resync, resume_*)
  // don't carry seq, which is fine; we just don't update.
  if (typeof msg.seq === 'number' && (dashWsLastSeq == null || msg.seq > dashWsLastSeq)) {
    dashWsLastSeq = msg.seq;
  }

  if (type === 'ipc_result') {
    var reqId = msg.reqId || '';
    var pending = dashWsPending[reqId];
    if (pending) {
      clearTimeout(pending.timer);
      delete dashWsPending[reqId];
      pending.resolve(msg.result || { ok: false, error: 'Empty result' });
    }
    return;
  }

  if (type === 'activity_update' && msg.activity) {
    upsertActivityLocal(msg.activity);
    touchLiveIndicator();
    renderSummary();
    renderActivity();
    renderAgents();
    renderMachines();
    renderTable();
    if (selMachine) renderMachinePanel();
    return;
  }
  if (type === 'activity_cleared' && msg.machine) {
    activities = activities.filter(function(a) {
      return !(a.status === 'running' && a.machine === msg.machine);
    });
    touchLiveIndicator();
    renderSummary();
    renderActivity();
    renderAgents();
    renderMachines();
    renderTable();
    if (selMachine) renderMachinePanel();
    return;
  }
  if (type === 'report_update' && msg.report) {
    upsertReportLocal(msg.report);
    touchLiveIndicator();
    renderSummary();
    renderAgents();
    renderMachines();
    renderTable();
    if (selMachine) renderMachinePanel();
    return;
  }
  if (type === 'agent_log_update' && msg.agent_log) {
    upsertAgentLogLocal(msg.agent_log);
    touchLiveIndicator();
    renderSummary();
    renderAgents();
    renderMachines();
    renderTable();
    if (selMachine) renderMachinePanel();
    return;
  }

  if (type === 'agent_heartbeat') {
    dashWsOnHeartbeat(msg);
    touchLiveIndicator();
    return;
  }
  if (type === 'agent_ack') {
    dashWsOnAck(msg);
    return;
  }
  if (type === 'agent_result') {
    dashWsOnResult(msg);
    return;
  }
  if (type === 'agent_connected' || type === 'agent_disconnected') {
    debouncedRefresh();
    return;
  }
  if (type === 'hello') {
    // E3: prime our seq cursor on first connect so we don't try to resume
    // from 0 (which would either replay every buffered event or, more
    // commonly, be older than the ring window and force a full refresh).
    if (dashWsLastSeq == null && typeof msg.current_seq === 'number') {
      dashWsLastSeq = msg.current_seq;
    }
    return;
  }
  if (type === 'resume_complete') {
    // E3: server replayed everything we missed. Re-render from the merged
    // state and skip the full refresh that would otherwise fire on
    // reconnect.
    dashWsResuming = false;
    try { console.log('Manager resume complete: replayed=' + (msg.replayed || 0)); } catch (_) {}
    touchLiveIndicator();
    renderSummary(); renderActivity(); renderAgents(); renderMachines(); renderTable();
    if (selMachine) renderMachinePanel();
    return;
  }
  if (type === 'resume_failed') {
    // E3: requested seq is older than the manager's ring buffer (we were
    // offline too long, or the server restarted). Fall back to a full
    // /api/* refresh and re-anchor to the server's current seq.
    dashWsResuming = false;
    if (typeof msg.current === 'number') dashWsLastSeq = msg.current;
    try { console.warn('Manager resume failed (' + (msg.reason || '') + '), doing full refresh'); } catch (_) {}
    if (typeof debouncedRefresh === 'function') debouncedRefresh();
    var infoR = document.getElementById('refreshInfo');
    if (infoR) infoR.textContent = 'Reconnected - refreshing';
    return;
  }
  if (type === 'ping') {
    if (dashWs && dashWsReady) dashWs.send(JSON.stringify({ type: 'pong' }));
    return;
  }
  if (type === 'resync') {
    // E2: the manager's per-client outbox overflowed (we couldn't keep up
    // with the live event stream), so it dropped the queue and is asking
    // us to re-fetch. Schedule a full refresh so the dashboard ends up
    // consistent with server state instead of rendering stale data.
    try { console.warn('Manager requested resync:', msg.reason || ''); } catch (_) {}
    if (typeof msg.current_seq === 'number') dashWsLastSeq = msg.current_seq;  // E3: re-anchor
    if (typeof debouncedRefresh === 'function') debouncedRefresh();
    var info = document.getElementById('refreshInfo');
    if (info) info.textContent = 'Resyncing (server backlog overflow)';
    return;
  }
}

function dashWsOnHeartbeat(msg) {
  var machine = msg.machine || '';
  if (!machine) return;
  var payload = msg.payload || {};
  var mLower = String(machine).toLowerCase();
  // Update agent heartbeat data in local state
  for (var i = 0; i < agents.length; i++) {
    if (String(agents[i].machine || '').toLowerCase() === mLower) {
      if (payload.version) agents[i].version = payload.version;
      if (payload.os) agents[i].os = payload.os;
      agents[i].last_seen = new Date().toISOString();
      if (payload.licensed !== undefined) agents[i].licensed = payload.licensed;
      else if (payload.license_state && /^(active|inactive|expired|revoked)$/i.test(String(payload.license_state)))
        agents[i].licensed = String(payload.license_state).toLowerCase() === 'active';
      if ('license_state' in payload) agents[i].license_state = payload.license_state || '';
      if ('license_plan' in payload) agents[i].license_plan = payload.license_plan || '';
      if ('license_plan_id' in payload) agents[i].license_plan_id = payload.license_plan_id || '';
      if (msg.ws_connected !== undefined && msg.ws_connected !== null) {
        agents[i].ws_connected = !!msg.ws_connected;
      }
      break;
    }
  }
  renderSummary();
  renderAgents();
  if (String(selMachine || '').toLowerCase() === mLower) {
    renderMachinePanel();
    updateLiveChannelBanners();
  }
}

function dashWsOnAck(msg) {
  if (selMachine === msg.machine) loadMachineCommands();
}

function dashWsOnResult(msg) {
  if (selMachine === msg.machine) loadMachineCommands();
}

// ---------------------------------------------------------------------------
// Helpers - identity / permissions
// ---------------------------------------------------------------------------
function mkReqId() {
  return 'req-' + Date.now().toString(36) + '-' + Math.random().toString(36).slice(2, 10);
}
function canManageUsers() { return currentRole === 'admin' || currentRole === 'superadmin'; }
function canManageSites() { return currentRole === 'admin' || currentRole === 'superadmin'; }
function canOperateAgents() { return currentRole === 'admin' || currentRole === 'superadmin' || currentRole === 'operator'; }

// ---------------------------------------------------------------------------
// Helpers - formatting
// ---------------------------------------------------------------------------
/** BCP 47 tag from Settings, or undefined for browser default (navigator / OS locale). */
function managerDisplayLocale() {
  try {
    var o = localStorage.getItem('bsafe-display-locale');
    if (o == null) return undefined;
    o = String(o).trim();
    if (!o) return undefined;
    return o;
  } catch (_) {
    return undefined;
  }
}

function safePortalBaseUrl(raw, fallback) {
  var candidate = String(raw || '').trim() || String(fallback || '').trim();
  if (!candidate) return '';
  try {
    var u = new URL(candidate, window.location.href);
    var h = String(u.hostname || '').toLowerCase();
    var local = h === 'localhost' || h === '127.0.0.1' || h === '::1' || h === '[::1]';
    if (u.protocol !== 'https:' && !(u.protocol === 'http:' && local)) return '';
    var path = u.pathname ? u.pathname.replace(/\/+$/, '') : '';
    return u.origin + path;
  } catch (_) {
    return '';
  }
}

function safePortalAccountUrl(raw, fallback) {
  var base = safePortalBaseUrl(raw, fallback);
  return base ? (base + '/account') : '';
}

var FMT_TS_MONTH_EN = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];

/** e.g. 1 -> "1st", 12 -> "12th", 23 -> "23rd" (avoids 03/03 style ambiguity). */
function ordinalDayEn(dayOfMonth) {
  var n = Math.floor(Number(dayOfMonth));
  if (!isFinite(n) || n < 1 || n > 31) return String(dayOfMonth);
  var mod100 = n % 100;
  if (mod100 >= 11 && mod100 <= 13) return n + 'th';
  switch (n % 10) {
    case 1: return n + 'st';
    case 2: return n + 'nd';
    case 3: return n + 'rd';
    default: return n + 'th';
  }
}

function fmtTs(s) {
  if (!s) return '-';
  const iso = String(s).replace(/(\d{4}-\d{2}-\d{2})T(\d{2})-(\d{2})-(\d{2})Z/, '$1T$2:$3:$4Z');
  const d = new Date(iso);
  if (isNaN(d.getTime())) return '-';
  var datePart = ordinalDayEn(d.getDate()) + ' of ' + FMT_TS_MONTH_EN[d.getMonth()] + ' ' + d.getFullYear();
  var loc = managerDisplayLocale();
  var timePart;
  try {
    timePart = new Intl.DateTimeFormat(loc, { timeStyle: 'medium' }).format(d);
  } catch (_) {
    try {
      timePart = new Intl.DateTimeFormat(undefined, { timeStyle: 'medium' }).format(d);
    } catch (__) {
      timePart = loc ? d.toLocaleTimeString(loc) : d.toLocaleTimeString();
    }
  }
  return datePart + ', ' + timePart;
}

function fmtNowTime() {
  var loc = managerDisplayLocale();
  try {
    return new Intl.DateTimeFormat(loc, { timeStyle: 'medium' }).format(new Date());
  } catch (_) {
    return loc ? new Date().toLocaleTimeString(loc) : new Date().toLocaleTimeString();
  }
}
function fmtSize(b) {
  var v = Number(b);
  if (!isFinite(v) || v < 0) return '-';
  if (v === 0) return '0 B';
  const u = ['B', 'KB', 'MB', 'GB', 'TB'];
  let i = 0;
  while (v >= 1024 && i < 4) { v /= 1024; i++; }
  return i === 0 ? v + ' B' : v.toFixed(1) + ' ' + u[i];
}
function fmtSizeBytes(v) {
  var n = parseInt(String(v || '0'), 10);
  if (isNaN(n) || n < 0) return '-';
  return fmtSize(n);
}
/** Agent IPC query_result: ok may be boolean or "1" */
function ipcOk(r) {
  if (!r) return false;
  return r.ok === true || r.ok === 1 || r.ok === '1' || r.ok === 'true';
}
function ipcErrMsg(r) {
  if (!r) return 'Failed';
  return r.message || r.error || 'Failed';
}
function ipcDataArray(r) {
  if (!r) return [];
  var d = r.data;
  if ((d == null || d === '') && r.fields && r.fields.data != null && r.fields.data !== '') d = r.fields.data;
  if (d == null || d === '') return [];
  if (Array.isArray(d)) return d;
  if (typeof d === 'string') {
    try { var p = JSON.parse(d); return Array.isArray(p) ? p : []; } catch (_) { return []; }
  }
  return [];
}
/** Extra IPC key/value pairs from agent (not top-level ok/message/data). WS includes type/id/verb; HTTP ipc fallback omits those. */
function ipcFields(r) {
  if (!r || typeof r !== 'object') return {};
  var f = r.fields;
  return f && typeof f === 'object' ? f : {};
}
function escAttr(s) {
  return String(s == null ? '' : s).replace(/&/g, '&amp;').replace(/"/g, '&quot;').replace(/</g, '&lt;');
}
/** decodeURIComponent without throwing on malformed sequences (e.g. odd % in paths). */
function safeDecodeUri(s) {
  try {
    return decodeURIComponent(String(s || ''));
  } catch (e) {
    return String(s || '');
  }
}
function fmtDur(s) {
  if (!s) return '-';
  if (s < 60) return s + 's';
  if (s < 3600) return Math.floor(s / 60) + 'm ' + (s % 60) + 's';
  return Math.floor(s / 3600) + 'h ' + Math.floor((s % 3600) / 60) + 'm';
}

/**
 * Human label for a telemetry phase. Retention (gc_*) and repack (repack_*)
 * phases are mapped so operators see "Cleaning up..." instead of a cryptic raw
 * token, matching the agent GUI.
 */
function phaseLabel(phase) {
  var p = String(phase == null ? '' : phase).trim().toLowerCase();
  if (!p) return '';
  var map = {
    gc_lock: 'Preparing cleanup', gc_scan: 'Cleaning up: scanning snapshots',
    gc_liveset: 'Cleaning up: computing live data', gc_index: 'Cleaning up: rewriting index',
    gc_packs: 'Cleaning up: removing old data', gc_manifests: 'Cleaning up: removing old snapshots',
    gc_finalize: 'Cleaning up: finalizing', seal: 'Finalizing', commit: 'Committing',
    repo_lock: 'Preparing'
  };
  if (map[p]) return map[p];
  if (p.indexOf('gc_') === 0) return 'Cleaning up (retention)';
  if (p.indexOf('repack_') === 0) return 'Repacking';
  return phase;
}

/**
 * An ETA is only meaningful while bytes are actively streaming. Flush/finalize
 * (seal, commit) and retention/repack phases hold the byte counter flat, so the
 * last-computed ETA there is stale and balloons to tens of hours - the "stuck at
 * ~60 h" symptom. Suppress the ETA for those phases.
 */
function phaseShowsEta(phase) {
  var p = String(phase == null ? '' : phase).trim().toLowerCase();
  return p.indexOf('backup_data') === 0 || p === 'disk_raw' || p === 'disk_raw_volume' || p === 'restore';
}

/** Format an ETA in seconds, suppressing absurd (stale) values. Returns '' if not shown. */
function fmtEta(sec, phase) {
  var s = parseInt(sec || 0, 10);
  if (!(s > 0)) return '';
  if (!phaseShowsEta(phase)) return '';
  if (s > 14 * 24 * 3600) return ''; // sanity cap: nothing legitimately shows > 14 days
  return fmtDur(s) + ' left';
}

// ---------------------------------------------------------------------------
// Helpers - encoding / DOM
// ---------------------------------------------------------------------------
function escHtml(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) {
    return ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c];
  });
}
/** Clamp to 0..100 integer for use in style="width:%" only (avoids CSS injection). */
function safeProgressWidthPct(n) {
  var x = typeof n === 'number' ? n : parseFloat(n);
  if (!isFinite(x)) return 0;
  x = Math.round(x);
  if (x < 0) return 0;
  if (x > 100) return 100;
  return x;
}
function jsAttrString(s) {
  return String(s == null ? '' : s)
    .replace(/\\/g, '\\\\')
    .replace(/'/g, "\\'")
    .replace(/\r/g, '\\r')
    .replace(/\n/g, '\\n');
}
function normalizePlanName(p) { var v = String(p == null ? '' : p).trim(); return v ? v : 'default'; }
function domSafeId(s) { return String(s == null ? '' : s).replace(/[^a-zA-Z0-9_-]/g, '_'); }

function toggleBlock(id) {
  var el = document.getElementById(id);
  if (!el) return;
  el.style.display = (el.style.display === 'none' || !el.style.display) ? 'block' : 'none';
}

function detailCell(idPrefix, text) {
  var v = String(text == null ? '' : text);
  if (!v) return '<span style="color:var(--muted)">-</span>';
  var short = v.length > 80 ? escHtml(v.slice(0, 77)) + '...' : escHtml(v);
  if (v.length <= 80) return '<span>' + short + '</span>';
  var id = 'x-' + idPrefix + '-' + Math.random().toString(36).slice(2, 7);
  return '<div><span>' + short + '</span> <button class="btn btn-sm" style="padding:.1rem .35rem;margin-left:.35rem" onclick="toggleBlock(\'' + id + '\')">View</button>'
    + '<div id="' + id + '" style="display:none;margin-top:.4rem;white-space:pre-wrap;word-break:break-word;font-size:.76rem;color:var(--muted);max-width:540px">' + escHtml(v) + '</div></div>';
}

function deliveryCell(c) {
  var a = Number((c && c.ack_count) || 0);
  var r = Number((c && c.result_count) || 0);
  var da = Number((c && c.dup_ack_count) || 0);
  var dr = Number((c && c.dup_result_count) || 0);
  return '<div style="white-space:nowrap">ack ' + a + ' / result ' + r + '</div>'
    + '<div style="font-size:.74rem;color:var(--muted);white-space:nowrap">dup ack ' + da + ' / dup result ' + dr + '</div>';
}

// ---------------------------------------------------------------------------
// Helpers - badges, dots, status
// ---------------------------------------------------------------------------
function badge(r) {
  var raw = String(r == null ? '' : r);
  var t = raw.toLowerCase();
  var c =
    t === 'success' || t === 'ok' ? 'success'
    : t === 'warning' || t === 'warn' ? 'warning'
    : t === 'cancelled' || t === 'expired' ? 'cancelled'
    : t === 'idle' || t === 'unknown' || t === 'info' || t === 'debug' || t === 'trace' ? 'neutral'
    : t === 'failure' || t === 'fail' || t === 'failed' || t === 'error' || t === 'err' ? 'failure'
    : 'neutral';
  return '<span class="badge badge-' + c + '">' + escHtml(raw) + '</span>';
}

/** Audit log outcomes (ok, success, failure, initiated, …); do not treat "ok" as failure. */
function auditOutcomeBadge(outcome) {
  var raw = String(outcome == null ? '' : outcome);
  var t = raw.toLowerCase();
  var c =
    t === 'success' || t === 'ok' || t === 'pass' || t === 'passed' ? 'success'
    : t === 'failure' || t === 'fail' || t === 'failed' || t === 'error' || t === 'denied' || t === 'rejected' ? 'failure'
    : t === 'warning' || t === 'warn' ? 'warning'
    : t === 'cancelled' || t === 'expired' ? 'cancelled'
    : 'neutral';
  return '<span class="badge badge-' + c + '">' + escHtml(raw || '—') + '</span>';
}

/** Badge styling from normalized status key; label is user-facing text (Commands queue, etc.). */
function statusDisplayBadge(statusRaw, labelText) {
  var st = String(statusRaw || '').toLowerCase();
  var show = labelText != null ? String(labelText) : String(statusRaw || '');
  var c = (st === 'completed' || st === 'success') ? 'success'
    : (st === 'pending' || st === 'running') ? 'warning'
    : (st === 'cancelled' || st === 'expired') ? 'cancelled'
    : (st === 'idle' || st === 'unknown') ? 'neutral'
    : 'failure';
  return '<span class="badge badge-' + c + '">' + escHtml(show) + '</span>';
}
function dot(r) {
  var t = String(r == null ? '' : r).toLowerCase();
  if (t === 'success' || t === 'ok') return 'dot-green';
  if (t === 'warning' || t === 'warn') return 'dot-yellow';
  if (t === 'failure' || t === 'fail' || t === 'failed' || t === 'error') return 'dot-red';
  if (t === 'cancelled') return 'dot-yellow';
  return 'dot-gray';
}

/** Whitelist for CSS class suffix (never concatenate raw API status into HTML class names). */
function opBadgeClass(status) {
  var s = String(status || '').toLowerCase();
  if (s === 'running') return 'op-running';
  if (s === 'success') return 'op-success';
  if (s === 'failure' || s === 'failed') return 'op-failure';
  if (s === 'cancelled' || s === 'expired') return 'op-cancelled';
  return 'op-running';
}

function actForM(m, p) {
  p = p || '';
  var pn = normalizePlanName(p);
  return activities.filter(function (a) { return a.machine === m && (!p || normalizePlanName(a.plan_name) === pn); });
}

/** Latest completed backup outcome for an agent (POST /api/report first, then /api/activity). */
function lastBackupOutcome(machine, plan) {
  var planN = normalizePlanName(plan || 'default');
  var pickNewest = function (rows, tsKey) {
    var best = null;
    var bestTs = '';
    for (var i = 0; i < rows.length; i++) {
      var ts = String(rows[i][tsKey] || '');
      if (!best || ts > bestTs) { best = rows[i]; bestTs = ts; }
    }
    return best;
  };
  var backupReports = reports.filter(function (r) {
    return r.machine === machine && String(r.operation || '').toLowerCase() === 'backup';
  });
  var planReports = backupReports.filter(function (r) { return normalizePlanName(r.plan_name) === planN; });
  var bestR = pickNewest(planReports.length ? planReports : backupReports, 'finished');
  if (bestR) {
    return {
      result: bestR.result,
      when: bestR.finished,
      error: bestR.error,
      volume: bestR.volume,
      source: 'report'
    };
  }
  var acts = actForM(machine, plan).filter(function (a) {
    return String(a.operation || '').toLowerCase() === 'backup' && a.status !== 'running';
  });
  if (!acts.length && plan) {
    acts = actForM(machine, '').filter(function (a) {
      return String(a.operation || '').toLowerCase() === 'backup' && a.status !== 'running';
    });
  }
  acts.sort(function (a, b) { return String(b.timestamp || '').localeCompare(String(a.timestamp || '')); });
  if (acts.length) {
    var a = acts[0];
    return { result: a.status, when: a.timestamp, error: a.error, volume: a.volume, source: 'activity' };
  }
  return null;
}

function lastBackupLineHtml(machine, plan, run) {
  if (run && String(run.operation || '').toLowerCase() === 'backup') {
    return '<div class="detail" style="margin-top:4px"><strong>Last backup:</strong> <span class="badge badge-warning">Running</span></div>';
  }
  var lb = lastBackupOutcome(machine, plan);
  if (!lb) {
    return '<div class="detail" style="margin-top:4px"><strong>Last backup:</strong> <span class="badge badge-neutral">Unknown</span>'
      + ' <span style="color:var(--muted);font-size:.8rem">(no outcome received yet)</span></div>';
  }
  var line = '<div class="detail" style="margin-top:4px"><strong>Last backup:</strong> ' + badge(lb.result)
    + ' <span style="color:var(--muted)">' + fmtTs(lb.when) + '</span>';
  if (lb.volume) line += ' <span style="color:var(--muted)">' + escHtml(lb.volume) + '</span>';
  line += '</div>';
  if (lb.error && (String(lb.result || '').toLowerCase() === 'failure' || String(lb.result || '').toLowerCase() === 'warning')) {
    line += '<div class="detail" style="color:var(--red);font-size:.8rem">' + escHtml(lb.error) + '</div>';
  }
  return line;
}

function runForM(m, p) {
  p = p || '';
  var pn = normalizePlanName(p);
  return activities.find(function (a) { return a.machine === m && (!p || normalizePlanName(a.plan_name) === pn) && a.status === 'running'; });
}
function cardBorder(m, p) {
  p = p || '';
  var run = runForM(m, p);
  if (run) return 'mc-running';
  var lb = lastBackupOutcome(m, p);
  if (lb) {
    var lr = String(lb.result || '').toLowerCase();
    if (lr === 'failure' || lr === 'failed' || lr === 'error') return 'mc-failure';
    if (lr === 'cancelled') return 'mc-cancelled';
  }
  var acts = actForM(m, p).filter(function (x) { return x.status !== 'running'; });
  if (acts.length) {
    acts.sort(function (a, b) { return String(b.timestamp || '').localeCompare(String(a.timestamp || '')); });
    var s = acts[0].status;
    if (s === 'failure') return 'mc-failure';
    if (s === 'cancelled') return 'mc-cancelled';
  }
  return 'mc-idle';
}
function statusLine(m, p) {
  p = p || '';
  var run = runForM(m, p);
  if (run) {
    var opUp = escHtml(String(run.operation || '').toUpperCase());
    var t = '<div class="status-line" style="color:var(--green)">' + opUp + ' running';
    if (run.phase) t += ' (' + escHtml(run.phase) + ')';
    if (run.bytes_processed) t += ' - ' + fmtSize(run.bytes_processed);
    t += '</div>';
    if (run.progress_pct >= 0) {
      var pw = safeProgressWidthPct(run.progress_pct);
      t += '<div class="progress-bar" style="margin-top:4px"><div class="progress-fill" style="width:' + pw + '%"></div></div>';
    }
    return t;
  }
  var acts = actForM(m, p).filter(function (x) { return x.status !== 'running'; });
  acts.sort(function (a, b) { return String(b.timestamp || '').localeCompare(String(a.timestamp || '')); });
  if (acts.length) {
    var a = acts[0];
    var col = a.status === 'success' ? 'var(--green)' : a.status === 'failure' ? 'var(--red)' : 'var(--muted)';
    return '<div class="status-line" style="color:' + col + '">' + escHtml(a.operation) + ' ' + escHtml(a.status) + ' - ' + fmtTs(a.timestamp) + '</div>';
  }
  return '<div class="status-line" style="color:var(--muted)">Idle</div>';
}

// ---------------------------------------------------------------------------
// Agent heartbeat / license helpers
// ---------------------------------------------------------------------------
function agentHeartbeatState(a) {
  if (!a.last_seen) return 'never';
  var d = new Date(a.last_seen);
  if (isNaN(d)) return 'never';
  var age = Date.now() - d.getTime();
  if (age < 90000) return 'online';
  if (age < 300000) return 'stale';
  return 'offline';
}
function agentOnline(a) { return agentHeartbeatState(a) === 'online'; }
function agentWsTruthy(v) {
  return v === true || v === 1 || v === '1' || v === 'true';
}
function agentWsConnected(a) {
  return !!(a && agentWsTruthy(a.ws_connected));
}
function findAgentRecord(machine) {
  var m = String(machine || '').toLowerCase();
  for (var i = 0; i < agents.length; i++) {
    if (String(agents[i].machine || '').toLowerCase() === m) return agents[i];
  }
  return null;
}
function agentRemoteChannelBadge(a) {
  if (!agentOnline(a)) return '';
  if (agentWsConnected(a)) {
    return '<span class="badge badge-success" style="font-size:.65rem" title="WebSocket /ws/agent is connected; live backup controls work">live</span>';
  }
  return '<span class="badge badge-warning" style="font-size:.65rem" title="Only HTTP heartbeat; WebSocket to Manager is down. Fix proxy/firewall or use queued commands.">poll only</span>';
}
function agentOnlineBadge(a) {
  var st = agentHeartbeatState(a);
  if (st === 'online') return '<span class="badge badge-success" style="font-size:.65rem">heartbeat</span>';
  if (st === 'stale') return '<span class="badge badge-warning" style="font-size:.65rem">stale</span>';
  if (st === 'never') return '<span class="badge badge-neutral" style="font-size:.65rem">never seen</span>';
  return '<span class="badge badge-neutral" style="font-size:.65rem">offline - ' + fmtTs(a.last_seen) + '</span>';
}
function updateLiveChannelBanners() {
  var ids = ['backupWsBanner', 'recoverWsBanner'];
  var show = false;
  var inner = '';
  if (selMachine) {
    var ag = findAgentRecord(selMachine);
    if (ag && agentOnline(ag) && !agentWsConnected(ag)) {
      show = true;
      inner = '<strong>Remote control unavailable.</strong> This PC is sending heartbeats but has no live WebSocket to this Manager (<code>/ws/agent</code>). Backup and Recover actions on this page need that channel. Check firewalls and reverse proxies (allow WebSocket upgrade). You can still use <strong>Commands</strong> to queue work; scheduled backups on the agent are unaffected.';
    }
  }
  for (var bi = 0; bi < ids.length; bi++) {
    var el = document.getElementById(ids[bi]);
    if (!el) continue;
    if (show) {
      el.style.display = '';
      el.style.borderColor = 'var(--warning, #ca8a04)';
      el.style.background = 'rgba(234, 179, 8, 0.08)';
      el.innerHTML = inner;
    } else {
      el.style.display = 'none';
      el.innerHTML = '';
    }
  }
}
function licensedTruthy(v) {
  return v === true || v === 1 || v === '1' || v === 'true' || v === 'yes';
}
function licensedFalsy(v) {
  return v === false || v === 0 || v === '0' || v === 'false' || v === 'no';
}
function agentLicenseState(a) {
  var raw = String(a.license_state || '').toLowerCase();
  if (raw === 'unknown') raw = '';
  if (raw === 'active' || raw === 'inactive' || raw === 'expired' || raw === 'revoked') return raw;
  if (licensedTruthy(a.licensed)) return 'active';
  if (licensedFalsy(a.licensed)) return 'inactive';
  return 'unknown';
}
function agentLicenseBadge(a) {
  var st = agentLicenseState(a);
  if (st === 'active') return '<span class="badge badge-success" style="font-size:.65rem">licensed</span>';
  if (st === 'expired') return '<span class="badge badge-warning" style="font-size:.65rem">expired</span>';
  if (st === 'revoked') return '<span class="badge badge-failure" style="font-size:.65rem">revoked</span>';
  if (st === 'inactive') return '<span class="badge badge-neutral" style="font-size:.65rem">not licensed</span>';
  return '<span class="badge badge-neutral" style="font-size:.65rem">license unknown</span>';
}

// ---------------------------------------------------------------------------
// Dashboard metric cards (template + navigation)
// ---------------------------------------------------------------------------
var DASHBOARD_METRIC_PANELS = { dashboard: true, alerts: true, agents: true, reports: true, commands: true, groups: true, settings: true, portal: true, audit: true, users: true, machine: true };
var DASHBOARD_METRIC_REPORT_FILTERS = { success: true, warning: true, failure: true };
var DASHBOARD_METRIC_SCROLL_IDS = { activitySection: true, sectionMachines: true };

/**
 * One dashboard stat tile. Pass panel (+ optional reportFilter, scrollTo) for a shortcut; omit panel for a static card.
 * spec: { panel?, reportFilter?, scrollTo?, title, valueHtml, subHtml?, valueClass?, cardStyle?, ariaLabel? }
 */
function dashMetricCard(spec) {
  spec = spec || {};
  var panel = spec.panel || '';
  var clickable = !!DASHBOARD_METRIC_PANELS[panel];
  var rf = spec.reportFilter || '';
  if (rf && !DASHBOARD_METRIC_REPORT_FILTERS[rf]) rf = '';
  var scrollTo = spec.scrollTo || '';
  if (scrollTo && !DASHBOARD_METRIC_SCROLL_IDS[scrollTo]) scrollTo = '';
  var cls = 'card' + (clickable ? ' dash-metric-card' : '');
  var attrs = '';
  if (clickable) {
    var a11y = spec.ariaLabel || (spec.title + '. Open related view.');
    attrs = ' tabindex="0" role="button" aria-label="' + escHtml(a11y) + '" data-dash-panel="' + panel + '"';
    if (rf) attrs += ' data-dash-report-filter="' + rf + '"';
    if (scrollTo) attrs += ' data-dash-scroll="' + scrollTo + '"';
  }
  return '<div class="' + cls + '"' + (spec.cardStyle ? (' style="' + spec.cardStyle + '"') : '') + attrs + '>'
    + '<h3>' + escHtml(spec.title) + '</h3>'
    + '<div class="value' + (spec.valueClass ? (' ' + spec.valueClass) : '') + '">' + spec.valueHtml + '</div>'
    + (spec.subHtml ? ('<div class="sub">' + spec.subHtml + '</div>') : '')
    + '</div>';
}

function dashboardMetricNavigate(card) {
  if (!card) return;
  var panel = card.getAttribute('data-dash-panel') || '';
  if (!DASHBOARD_METRIC_PANELS[panel]) return;
  var rf = card.getAttribute('data-dash-report-filter') || '';
  if (rf && !DASHBOARD_METRIC_REPORT_FILTERS[rf]) rf = '';
  var scrollId = card.getAttribute('data-dash-scroll') || '';
  if (scrollId && !DASHBOARD_METRIC_SCROLL_IDS[scrollId]) scrollId = '';
  showTab(panel, null, { reportResultFilter: rf });
  if (scrollId) {
    setTimeout(function () {
      var t = document.getElementById(scrollId);
      if (t) t.scrollIntoView({ behavior: 'smooth', block: 'start' });
    }, 0);
  }
}

function onDashboardMetricClick(ev) {
  var card = ev.target.closest('.dash-metric-card');
  if (!card) return;
  dashboardMetricNavigate(card);
}

function onDashboardMetricKeydown(ev) {
  if (ev.key !== 'Enter' && ev.key !== ' ') return;
  var card = ev.target.closest('.dash-metric-card');
  if (!card) return;
  var host = document.getElementById('summaryCards');
  if (!host || !host.contains(card)) return;
  ev.preventDefault();
  dashboardMetricNavigate(card);
}

function setupDashboardMetricNav() {
  var host = document.getElementById('summaryCards');
  if (!host || host.dataset.dashNavBound === '1') return;
  host.dataset.dashNavBound = '1';
  host.addEventListener('click', onDashboardMetricClick);
  host.addEventListener('keydown', onDashboardMetricKeydown);
}

function clearReportResultFilter() {
  reportResultFilter = '';
  renderTable();
}

/** Reports rows shown in the global Recent Reports table (respects reportResultFilter). */
function reportsMatchingTableFilter() {
  if (!reportResultFilter) return reports;
  return reports.filter(function (r) { return r.result === reportResultFilter; });
}

// ---------------------------------------------------------------------------
// Render: summary cards
// ---------------------------------------------------------------------------
function renderSummary() {
  var el = document.getElementById('summaryCards');
  if (!el) return;
  var fail = reports.filter(function (r) { return r.result === 'failure'; }).length;
  var onlineN = agents.filter(agentOnline).length;
  var liveN = agents.filter(function (a) { return agentOnline(a) && agentWsConnected(a); }).length;
  var onSub = onlineN > 0
    ? ('<span style="color:var(--green)">' + onlineN + ' heartbeat</span>'
      + (liveN === onlineN && liveN > 0
        ? ' | <span style="color:var(--green)">all live WS</span>'
        : ' | <span style="color:var(--muted)">' + liveN + ' live WS</span>'))
    : '<span style="color:var(--muted)">0 heartbeat</span>';
  var parts = [];
  parts.push(dashMetricCard({
    panel: 'agents', title: 'Registered Agents', ariaLabel: 'Registered agents, open Agents',
    valueHtml: String(agents.length), subHtml: onSub
  }));
  parts.push(dashMetricCard({
    panel: 'reports', reportFilter: 'failure', title: 'Failures', ariaLabel: 'Backup failures from agent reports, open Reports',
    valueHtml: String(fail), valueClass: fail > 0 ? 'status-fail' : '',
    subHtml: 'Failed backup reports from agents'
  }));
  el.innerHTML = parts.join('');
  renderFleetAlerts();
}

function renderFleetAlerts() {
  var el = document.getElementById('fleetAlertsSection');
  if (!el) return;
  var rows = agentLogs.filter(function (l) { return l.level === 'warning' || l.level === 'error'; })
    .sort(function (a, b) { return String(b.timestamp || '').localeCompare(String(a.timestamp || '')); });
  if (!rows.length) {
    el.style.display = '';
    el.innerHTML = '<div class="panel-card fleet-alerts-card">'
      + '<div class="section-header" style="margin-bottom:.5rem">'
      + '<h2 style="margin:0">Agent backup and retention alerts</h2>'
      + '<button type="button" class="btn btn-ghost btn-sm" onclick="showTab(\'dashboard\')">Back to dashboard</button>'
      + '</div>'
      + '<div class="empty">No stored agent backup or retention alerts.</div>'
      + '</div>';
    return;
  }
  el.style.display = '';
  var h = '<div class="panel-card fleet-alerts-card">';
  h += '<div class="section-header" style="margin-bottom:.5rem">';
  h += '<h2 style="margin:0">Agent backup and retention alerts</h2>';
  h += '<div style="display:flex;gap:.5rem;flex-wrap:wrap;justify-content:flex-end">';
  if (canOperateAgents()) h += '<button type="button" class="btn btn-sm btn-outline-danger" id="clearFleetAlertsBtn" onclick="clearFleetAlerts()">Clear alerts</button>';
  h += '<button type="button" class="btn btn-ghost btn-sm" onclick="showTab(\'dashboard\')">Back to dashboard</button>';
  h += '</div>';
  h += '</div>';
  h += '<p class="detail" style="margin:0 0 .75rem 0">Warnings and errors pushed from agents and stored on the Manager. Open a machine and use the <strong>Logs</strong> tab for the full timeline, including successful scheduled runs.</p>';
  h += '<div id="fleetAlertsMsg" class="detail" style="margin:0 0 .75rem 0"></div>';
  h += '<ul class="fleet-alerts-list">';
  for (var i = 0; i < rows.length; i++) {
    var lg = rows[i];
    var mSafe = jsAttrString(lg.machine);
    var pSafe = jsAttrString(lg.plan_name || 'default');
    h += '<li><span class="fleet-alerts-ts">' + escHtml(fmtTs(lg.timestamp)) + '</span> ';
    h += badge(lg.level) + ' <button type="button" class="btn btn-ghost btn-sm" onclick="openMachine(\'' + mSafe + '\',\'' + pSafe + '\')">' + escHtml(lg.machine) + '</button>';
    h += '<div class="detail" style="margin:.2rem 0 0 0">' + escHtml(lg.message || '') + '</div>';
    if (lg.error_snippet) h += '<div class="detail" style="margin:.15rem 0 0 0;color:var(--red)">' + escHtml(lg.error_snippet) + '</div>';
    h += '</li>';
  }
  h += '</ul></div>';
  el.innerHTML = h;
}

async function clearFleetAlerts() {
  var alertCount = agentLogs.filter(function (l) { return l.level === 'warning' || l.level === 'error'; }).length;
  if (!alertCount) return;
  if (!confirm('Clear all ' + alertCount + ' visible agent backup and retention alerts?')) return;
  var btn = document.getElementById('clearFleetAlertsBtn');
  var msg = document.getElementById('fleetAlertsMsg');
  if (btn) { btn.disabled = true; btn.textContent = 'Clearing...'; }
  if (msg) msg.textContent = '';
  var res = await api('DELETE', API + '/agent_logs/alerts');
  if (btn) { btn.disabled = false; btn.textContent = 'Clear alerts'; }
  if (!res.ok) {
    if (msg) msg.innerHTML = '<span class="status-fail">' + escHtml(res.error || 'Clear failed.') + '</span>';
    return;
  }
  agentLogs = agentLogs.filter(function (l) { return l.level !== 'warning' && l.level !== 'error'; });
  renderSummary();
  renderFleetAlerts();
  if (selMachine) renderMachinePanel();
  showToast('Cleared ' + ((res.data && res.data.removed) || alertCount) + ' alerts', 'success');
}

// ---------------------------------------------------------------------------
// Render: agent cards
// ---------------------------------------------------------------------------
function renderAgents() {
  var el = document.getElementById('agentGrid');
  if (!el) return;
  var q = agentSearchTerm.trim().toLowerCase();
  var list = agents.filter(function (a) {
    if (!q) return true;
    var blob = [a.machine, a.label, normalizePlanName(a.plan_name), a.repo, a.os, a.version, a.plan_type, a.license_state, (a.licensed === true ? 'licensed' : 'not licensed')].map(function (x) { return String(x || '').toLowerCase(); }).join(' ');
    return blob.indexOf(q) >= 0;
  });
  if (!list.length) {
    el.innerHTML = '<div class="empty">' + (agents.length ? 'No agents match current filter.' : 'No agents registered yet.') + '</div>';
    return;
  }
  var showCheck = canOperateAgents();
  el.innerHTML = list.map(function (a) {
    var plan = a.plan_name || 'default';
    var run = runForM(a.machine, plan);
    var lb = lastBackupOutcome(a.machine, plan);
    var hb = agentHeartbeatState(a);
    var on = hb === 'online';
    var licenseState = agentLicenseState(a);
    var licenseDetailText = licenseState === 'active'
      ? ('License: ACTIVE' + (a.license_plan_id ? (' (' + a.license_plan_id + ')') : ''))
      : ('License: ' + licenseState.toUpperCase());
    var machineSafe = jsAttrString(a.machine);
    var planSafe = jsAttrString(plan);
    var dc = run ? 'dot-pulse' : lb ? dot(lb.result) : (hb === 'online' ? 'dot-green' : hb === 'stale' ? 'dot-yellow' : 'dot-gray');
    var bc = run ? 'mc-running' : cardBorder(a.machine, plan);
    var agKey = a.machine + '||' + plan;
    var chk = '';
    if (showCheck) {
      var isChecked = selectedAgents.has(agKey) ? ' checked' : '';
      chk = '<input type="checkbox"' + isChecked + ' onclick="event.stopPropagation();toggleAgentSelect(\'' + machineSafe + '\',\'' + planSafe + '\')">';
    }
    return '<div class="agent-card ' + bc + '" onclick="openMachine(\'' + machineSafe + '\',\'' + planSafe + '\')">'
      + chk
      + '<div class="dot ' + dc + '"></div><div class="info">'
      + '<div class="name">' + escHtml(a.label || a.machine) + ' <span class="badge badge-neutral" style="font-size:.7rem">' + escHtml(plan) + '</span> ' + agentOnlineBadge(a) + ' ' + agentRemoteChannelBadge(a) + ' ' + agentLicenseBadge(a) + '</div>'
      + '<div class="detail">' + (a.repo ? ('Repo: ' + escHtml(a.repo)) : '') + '</div>'
      + '<div class="detail">' + escHtml(licenseDetailText) + '</div>'
      + '<div class="detail">' + escHtml(a.plan_type || 'incremental') + ' ' + escHtml(a.os || '') + ' ' + (a.version ? ('v' + escHtml(a.version)) : '') + '</div>'
      + '<div class="detail">Registered: ' + fmtTs(a.registered) + '</div>'
      + lastBackupLineHtml(a.machine, plan, run)
      + (run ? statusLine(a.machine, plan) : '') + '</div></div>';
  }).join('');
}

// ---------------------------------------------------------------------------
// Render: machine cards (from reports)
// ---------------------------------------------------------------------------
function renderMachines() {
  var el = document.getElementById('machineGrid');
  if (!el) return;
  var map = {};
  for (var i = 0; i < reports.length; i++) {
    var r = reports[i];
    if (!map[r.machine] || r.finished > map[r.machine].finished) map[r.machine] = r;
  }
  var q = machineSearchTerm.trim().toLowerCase();
  var entries = Object.values(map).filter(function (r) {
    if (!q) return true;
    var blob = [r.machine, r.operation, r.volume, r.result].map(function (x) { return String(x || '').toLowerCase(); }).join(' ');
    return blob.indexOf(q) >= 0;
  }).sort(function (a, b) { return a.machine.localeCompare(b.machine); });
  if (!entries.length) {
    el.innerHTML = '<div class="empty">' + (Object.keys(map).length ? 'No machines match current filter.' : 'No machines reporting yet.') + '</div>';
    return;
  }
  el.innerHTML = entries.map(function (r) {
    var run = runForM(r.machine);
    var dc = run ? 'dot-pulse' : dot(r.result);
    var bc = cardBorder(r.machine);
    var machineSafe = jsAttrString(r.machine);
    return '<div class="agent-card ' + bc + '" onclick="openMachine(\'' + machineSafe + '\')">'
      + '<div class="dot ' + dc + '"></div><div class="info">'
      + '<div class="name">' + escHtml(r.machine) + '</div>'
      + '<div class="detail">Last: ' + escHtml(r.operation) + ' ' + escHtml(r.result) + ' - ' + fmtTs(r.finished) + '</div>'
      + '<div class="detail">' + (r.volume ? 'Volume: ' + escHtml(r.volume) : '') + ' ' + (r.duration_seconds ? fmtDur(r.duration_seconds) : '') + '</div>'
      + statusLine(r.machine) + '</div></div>';
  }).join('');
}

// ---------------------------------------------------------------------------
// Render: reports table
// ---------------------------------------------------------------------------
function renderTable() {
  var el = document.getElementById('reportTable');
  if (!el) return;
  var list = reportsMatchingTableFilter();
  if (!reports.length) { el.innerHTML = '<div class="empty">No reports received yet.</div>'; return; }
  var filterBar = '';
  if (reportResultFilter) {
    filterBar = '<div class="filter-row" style="margin-bottom:.65rem">Showing <strong>' + escHtml(reportResultFilter) + '</strong> only. '
      + '<button type="button" class="btn btn-ghost btn-sm" onclick="clearReportResultFilter()">Show all</button></div>';
  }
  if (!list.length) {
    el.innerHTML = filterBar + '<div class="empty">No reports match the current filter.</div>';
    return;
  }
  var h = filterBar + '<table><thead><tr><th>Time</th><th>Op</th><th>Result</th><th>Machine</th><th>Vol</th><th>Duration</th><th>Bytes</th><th>Manifest</th></tr></thead><tbody>';
  for (var i = 0; i < Math.min(list.length, 100); i++) {
    var r = list[i];
    h += '<tr><td>' + fmtTs(r.finished) + '</td><td>' + escHtml(r.operation) + '</td><td>' + badge(r.result) + '</td><td>' + escHtml(r.machine) + '</td><td>' + escHtml(r.volume || '') + '</td><td>' + fmtDur(r.duration_seconds) + '</td><td>' + fmtSize(r.bytes_processed) + '</td><td style="font-size:.75rem;color:var(--muted)">' + escHtml(r.manifest || '') + '</td></tr>';
    if (r.error) h += '<tr><td colspan="8" style="color:var(--red);font-size:.8rem;padding-left:2rem">ERROR: ' + escHtml(r.error) + '</td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

// ---------------------------------------------------------------------------
// Render: live activity
// ---------------------------------------------------------------------------
function renderActivity() {
  var sec = document.getElementById('activitySection');
  var el = document.getElementById('activityGrid');
  if (!sec || !el) return;
  if (!activities.length) { sec.style.display = 'none'; return; }
  sec.style.display = '';
  el.innerHTML = activities.map(function (a) {
    var isR = a.status === 'running';
    var dc = isR ? 'dot-pulse' : a.status === 'success' ? 'dot-green' : a.status === 'failure' ? 'dot-red' : 'dot-gray';
    var oc = opBadgeClass(a.status);
    var prog = '';
    if (isR && a.progress_pct >= 0) prog = '<div class="progress-bar"><div class="progress-fill" style="width:' + safeProgressWidthPct(a.progress_pct) + '%"></div></div>';
    // Only failures get the red error tail. For success / cancelled / running
    // events we sometimes still receive non-empty `a.error` text (older agents,
    // or telemetry tails captured as stderr), but painting that in red on a
    // SUCCESS card makes operators think a clean backup actually failed. Show
    // the text muted on non-failure status so it is informational, not alarming.
    var err = '';
    if (a.error) {
      if (a.status === 'failure') {
        err = '<div class="detail" style="color:var(--red)">' + escHtml(a.error) + '</div>';
      } else {
        err = '<div class="detail" style="color:var(--muted)">' + escHtml(a.error) + '</div>';
      }
    }
    var machineSafe = jsAttrString(a.machine);
    var planSafe = jsAttrString(a.plan_name || 'default');
    return '<div class="activity-card" style="cursor:pointer" onclick="openMachine(\'' + machineSafe + '\',\'' + planSafe + '\')"><div class="dot ' + dc + '"></div><div class="info"><div class="name">'
      + escHtml(a.machine) + ' / ' + escHtml(a.plan_name || 'default') + '<span class="op-badge ' + oc + '">' + escHtml(a.operation) + ' ' + escHtml(a.status) + '</span></div>'
      + (a.volume ? '<div class="detail">Volume: ' + escHtml(a.volume) + '</div>' : '')
      + (a.phase ? '<div class="detail">Phase: ' + escHtml(phaseLabel(a.phase)) + '</div>' : '')
      + (a.bytes_processed ? '<div class="detail">Processed: ' + fmtSize(a.bytes_processed) + '</div>' : '')
      + '<div class="detail">' + fmtTs(a.timestamp) + '</div>' + prog + err + '</div></div>';
  }).join('');
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Human-readable log translation helpers
// ---------------------------------------------------------------------------
function translateLogError(err) {
  if (!err) return null;
  var t = err.toLowerCase();
  if (t.indexOf('insufficient free space') >= 0 || t.indexOf('disk full') >= 0 || t.indexOf('not enough space') >= 0)
    return 'Destination is out of space. Free up space or choose a different destination.';
  if (t.indexOf('cannot access') >= 0 || t.indexOf('cannot reach') >= 0 || t.indexOf('network share') >= 0)
    return 'Network share unavailable. Check credentials and connectivity.';
  // Audit: previously matched any line containing "vss", "shadow copy" or
  // "snapshot" - that included benign INFO lines like "VSS not supported,
  // using direct read" or "Disabling USN acceleration/delta ... full
  // used-block enumeration ... snapshot ...", which produced a false
  // "VSS snapshot failed" hint on a clean backup.
  if (t.indexOf('vss failed') >= 0 || t.indexOf('vsssnapshot') >= 0 ||
      t.indexOf('dosnapshotset') >= 0 || t.indexOf('vss create') >= 0 ||
      t.indexOf('shadow copy service') >= 0 || t.indexOf('snapshot failed') >= 0 ||
      t.indexOf('createvssbackupcomponents') >= 0 || t.indexOf('snapshot creation') >= 0)
    return 'VSS snapshot failed. Try again; if it persists, check the Windows Volume Shadow Copy service is running.';
  // Audit: previously matched any "license" / "not allowed" substring, which
  // tripped on harmless lines that merely mention the license subsystem.
  if (t.indexOf('license invalid') >= 0 || t.indexOf('licence invalid') >= 0 ||
      t.indexOf('license expired') >= 0 || t.indexOf('licence expired') >= 0 ||
      t.indexOf('license required') >= 0 || t.indexOf('licence required') >= 0 ||
      t.indexOf('license check failed') >= 0 || t.indexOf('licence check failed') >= 0 ||
      t.indexOf('not licensed') >= 0 || t.indexOf('error.license') >= 0)
    return 'License issue. Check the license in Manager settings.';
  if (t.indexOf('access denied') >= 0 || t.indexOf('permission denied') >= 0)
    return 'Permission denied. Check destination share write permissions.';
  if (t.indexOf('timeout') >= 0 || t.indexOf('timed out') >= 0)
    return 'Operation timed out. System or network may be under load.';
  if (t.indexOf('no decryption key supplied') >= 0 || t.indexOf('missing --password') >= 0)
    return 'Encryption password is not stored on the agent. Edit the plan, enter the encryption password, and save it again.';
  if (t.indexOf('encryption failed') >= 0 || t.indexOf('decryption failed') >= 0 ||
      t.indexOf('password mismatch') >= 0 || t.indexOf('wrong password') >= 0)
    return 'Encryption key issue. Check the plan password settings.';
  if (t.indexOf('cancelled') >= 0) return null;
  return null;
}

function summarizeLogItem(item) {
  var op = item._op || '', status = item._status || '', err = item._error || '';
  var opLabel = op === 'backup' ? 'Backup'
              : op === 'restore' ? 'Restore'
              : op === 'gc' ? 'Cleanup'
              : op ? escHtml(op.charAt(0).toUpperCase() + op.slice(1)) : 'Operation';
  var hint = translateLogError(err);
  var summary = '';
  if (item.source === 'activity') {
    if (status === 'success')           summary = opLabel + ' completed.';
    else if (status === 'cancelled')    summary = opLabel + ' was cancelled.';
    else if (status === 'failure' || status === 'failed') summary = opLabel + ' failed.';
    else if (status === 'running')      summary = opLabel + ' in progress.';
    else                                summary = opLabel + ' ' + escHtml(status) + '.';
  } else if (item.source === 'report') {
    if (status === 'success')           summary = opLabel + ' completed successfully.';
    else if (status === 'failure' || status === 'failed') summary = opLabel + ' failed.';
    else                                summary = opLabel + ' ' + escHtml(status) + '.';
  } else if (item.source === 'command') {
    if (status === 'success' || status === 'completed') summary = 'Command completed.';
    else if (status === 'failed' || status === 'failure') summary = 'Command failed.';
    else summary = 'Command ' + escHtml(status) + '.';
  } else if (item.source === 'agent_log') {
    var et = item._eventType || '';
    var src = item._logSource || '';
    var bits = [];
    if (et) bits.push(escHtml(et.replace(/_/g, ' ')));
    if (op) bits.push(opLabel);
    if (src) bits.push('via ' + escHtml(src));
    summary = bits.length ? bits.join(' · ') + '.' : escHtml(item.msg || '');
  } else {
    summary = escHtml(item.msg || '');
  }
  if (hint) summary += '<br><span style="color:var(--accent-blue);font-style:italic;font-size:.75rem">-&gt; ' + escHtml(hint) + '</span>';
  return summary;
}

// Render: machine logs (merged timeline)
// ---------------------------------------------------------------------------
function buildMachineLogItems() {
  var m = selMachine, pRaw = selPlan || '', p = normalizePlanName(selPlan || '');
  var items = [];
  for (var i = 0; i < activities.length; i++) {
    var a = activities[i];
    if (a.machine !== m) continue;
    if (pRaw && normalizePlanName(a.plan_name) !== p) continue;
    var msg = (a.operation || 'operation') + ' ' + (a.status || '');
    if (a.phase) msg += ' phase=' + a.phase;
    if (a.error) msg += ' error=' + a.error;
    if (a.bytes_processed) msg += ' processed=' + fmtSize(a.bytes_processed);
    items.push({ ts: a.timestamp || '', source: 'activity', level: (a.status || 'info'), msg: msg,
                 _op: a.operation || '', _status: a.status || '', _error: a.error || '' });
  }
  for (var i = 0; i < reports.length; i++) {
    var r = reports[i];
    if (r.machine !== m) continue;
    if (pRaw && normalizePlanName(r.plan_name) !== p) continue;
    var msg = (r.operation || 'operation') + ' ' + (r.result || '');
    if (r.volume) msg += ' volume=' + r.volume;
    if (r.error) msg += ' error=' + r.error;
    if (r.manifest) msg += ' manifest=' + r.manifest;
    items.push({ ts: r.finished || r.started || '', source: 'report', level: (r.result || 'info'), msg: msg,
                 _op: r.operation || '', _status: r.result || '', _error: r.error || '' });
  }
  for (var i = 0; i < machineCommands.length; i++) {
    var c = machineCommands[i];
    if (c.machine !== m) continue;
    if (pRaw && normalizePlanName(c.plan_name) !== p) continue;
    var msg = (c.command || 'command') + ' ' + (c.status || '');
    if (c.args) msg += ' args=' + c.args;
    if (c.result) msg += ' result=' + c.result;
    items.push({ ts: c.finished || c.created || '', source: 'command', level: (c.status || 'info'), msg: msg,
                 _op: c.command || '', _status: c.status || '', _error: '' });
  }
  for (var i = 0; i < agentLogs.length; i++) {
    var lg = agentLogs[i];
    if (lg.machine !== m) continue;
    if (pRaw && normalizePlanName(lg.plan_name || 'default') !== p) continue;
    var msg = (lg.event_type || 'agent').replace(/_/g, ' ') + ': ' + (lg.message || '');
    if (lg.operation) msg += ' | op=' + lg.operation;
    if (lg.source) msg += ' | source=' + lg.source;
    if (lg.exit_code !== undefined && lg.exit_code !== null && String(lg.exit_code) !== '') msg += ' | exit=' + lg.exit_code;
    if (lg.schedule_mode) msg += ' | schedule=' + lg.schedule_mode;
    if (lg.schedule_time_spec) msg += ' @' + lg.schedule_time_spec;
    if (lg.repo) msg += ' | repo=' + lg.repo;
    if (lg.error_snippet) msg += ' | err=' + lg.error_snippet;
    items.push({
      ts: lg.timestamp || '',
      source: 'agent_log',
      level: lg.level || 'info',
      msg: msg,
      _op: lg.operation || '',
      _status: lg.level || '',
      _error: lg.error_snippet || '',
      _eventType: lg.event_type || '',
      _logSource: lg.source || ''
    });
  }
  items.sort(function (a, b) { return String(b.ts || '').localeCompare(String(a.ts || '')); });
  return items;
}

function renderMachineLogs() {
  var el = document.getElementById('machLogsTable');
  if (!el) return;
  var logs = buildMachineLogItems();
  if (!logs.length) { el.innerHTML = '<div class="empty">No machine log events yet.</div>'; return; }
  var h = '<table><thead><tr><th>Time</th><th>Source</th><th>Level</th><th>What happened</th><th style="font-size:.75rem;color:#7a8ab0">Detail</th></tr></thead><tbody>';
  for (var i = 0; i < Math.min(logs.length, 150); i++) {
    var x = logs[i];
    h += '<tr><td>' + escHtml(fmtTs(x.ts)) + '</td><td>' + escHtml(x.source) + '</td><td>' + badge(x.level) + '</td>'
      + '<td>' + summarizeLogItem(x) + '</td>'
      + '<td style="font-size:.75rem;color:#6a7a90;max-width:300px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" title="' + escHtml(x.msg) + '">' + escHtml(x.msg) + '</td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

// ---------------------------------------------------------------------------
// Render: manager setup box (Connection Key)
// ---------------------------------------------------------------------------
// Fetch the raw API key from the server. Requires admin role and is audited
// server-side. Caches in managerCfg.apiKey for subsequent UI flows.
async function revealApiKey() {
  var res = await api('GET', API + '/manager/config?reveal=1');
  if (!res.ok) {
    var msg = (res.data && res.data.error && res.data.error.message)
      ? res.data.error.message
      : ('HTTP ' + (res.status || 0));
    showToast('Could not reveal API key: ' + msg, 'error');
    return null;
  }
  if (!managerCfg) managerCfg = {};
  managerCfg.apiKey = res.data.apiKey || '';
  managerCfg.apiKeyMasked = res.data.apiKeyMasked || managerCfg.apiKeyMasked || '';
  return managerCfg.apiKey;
}

async function copySetupApiKey() {
  var t = (managerCfg && managerCfg.apiKey) ? managerCfg.apiKey : '';
  if (!t) {
    t = await revealApiKey();
    if (!t) return;
    renderManagerSetup();
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(t);
      showToast('Connection Key copied to clipboard', 'success');
      return;
    }
  } catch (_) { /* fall through */ }
  try {
    var input = document.getElementById('setupApiKeyField');
    if (input) {
      input.focus();
      input.select();
      input.setSelectionRange(0, input.value.length);
      if (document.execCommand('copy')) {
        showToast('Connection Key copied to clipboard', 'success');
        return;
      }
    }
  } catch (_) { /* ignore */ }
  showToast('Could not copy (clipboard blocked)', 'error');
}

async function revealSetupApiKey() {
  var k = await revealApiKey();
  if (k) {
    renderManagerSetup();
    showToast('Connection Key revealed (audited).', 'info');
  }
}

async function revealSettingsApiKey() {
  var k = await revealApiKey();
  if (!k) return;
  showToast('Connection Key revealed (audited).', 'info');
  // Re-run the settings load to repaint with the now-cached raw key.
  loadSettings();
  var btn = document.getElementById('settingsApiKeyRevealBtn');
  if (btn) btn.style.display = 'none';
}

function renderManagerSetup() {
  var el = document.getElementById('managerSetupBox');
  if (!el) return;
  var hasKeyInfo = managerCfg && (managerCfg.apiKey || managerCfg.apiKeyMasked);
  if (!canOperateAgents() || !hasKeyInfo) { el.style.display = 'none'; return; }
  el.style.display = '';
  var displayValue = (managerCfg && managerCfg.apiKey)
    ? managerCfg.apiKey
    : ((managerCfg && managerCfg.apiKeyMasked) ? managerCfg.apiKeyMasked : '');
  var revealed = !!(managerCfg && managerCfg.apiKey);
  el.innerHTML =
    '<h3>Agent Setup</h3>'
    + '<div class="detail">Use this Connection Key when enrolling agents.'
    + (revealed ? ' <strong>Visible.</strong>' : ' Click <em>Reveal</em> to show the full key (admin only, audited).')
    + '</div>'
    + '<div class="setup-row setup-row-key">'
    + '<label for="setupApiKeyField">Connection Key</label>'
    + '<input id="setupApiKeyField" class="input-api-key" type="text" readonly value="' + escHtml(displayValue) + '">'
    + (revealed
        ? ''
        : '<button type="button" class="btn btn-ghost btn-sm setup-copy-btn" onclick="revealSetupApiKey()" title="Reveal full key (admin)">Reveal</button>')
    + '<button type="button" class="btn btn-ghost btn-sm setup-copy-btn" onclick="copySetupApiKey()" title="Copy Connection Key">Copy</button>'
    + '</div>';
}

// ---------------------------------------------------------------------------
// Machine sub-tab switching
// ---------------------------------------------------------------------------
var currentMachineTab = 'overview';

function machineOverviewTabTitle(tab) {
  var m = { backup: 'Backup', recover: 'Recover', reports: 'Reports', license: 'License', commands: 'Commands', logs: 'Logs' };
  return m[tab] || tab;
}

/** From Overview metric cards: switch machine sub-tab (tab button highlight via showMachineTab). */
function showMachineTabFromOverview(tab) {
  if (!tab) return;
  showMachineTab(tab, null);
}

/** Wrap overview stat card; optional tab opens that sub-tab when clicked (see machInfoCards delegation). */
function overviewMetricCard(heading, innerHtml, tab) {
  var h = '<h3>' + escHtml(heading) + '</h3>' + innerHtml;
  if (!tab) return '<div class="card">' + h + '</div>';
  var title = machineOverviewTabTitle(tab);
  var a11y = 'Open ' + title + ' tab';
  return '<div class="card card-metric-link" data-mtab-goto="' + escHtml(tab) + '" tabindex="0" role="link" aria-label="' + escHtml(a11y) + '" title="' + escHtml(a11y) + '">' + h + '</div>';
}

function showMachineTab(name, btn) {
  currentMachineTab = name;
  var panels = document.querySelectorAll('.mtab-panel');
  for (var i = 0; i < panels.length; i++) panels[i].classList.remove('active');
  var target = document.getElementById('mtab' + name.charAt(0).toUpperCase() + name.slice(1));
  if (target) target.classList.add('active');
  var tabs = document.querySelectorAll('.mtab');
  for (var i = 0; i < tabs.length; i++) tabs[i].classList.remove('active');
  if (btn) btn.classList.add('active');
  else {
    var found = document.querySelector('.mtab[data-mtab="' + name + '"]');
    if (found) found.classList.add('active');
  }
  if (name === 'backup') {
    bkShowView('home');
    updateLiveChannelBanners();
    loadRemoteDestinations();
    loadRemotePlans();
  }
  if (name === 'recover') {
    updateLiveChannelBanners();
    rcvShowView('home');
    ensureManifestBrowseDelegate();
    var rp = document.getElementById('recoverAddLocPanel');
    var tb = document.getElementById('recoverAddLocToggleBtn');
    if (rp) rp.style.display = 'none';
    if (tb) tb.textContent = 'Advanced: backup locations';
    recoverClearAddLocationForm();
    recoverOverrideRepo = '';
    var repoInp = document.getElementById('recoverRepoInput');
    if (repoInp) repoInp.value = recoverEffectiveRepo();
    loadRemoteDestinations().then(function () { recoverPopulateDestDropdown(); });
    loadRepoPreview();
    loadRemoteSnapshots();
  }
  if (name === 'destinations') {
    updateLiveChannelBanners();
    loadDestTab();
  }
  if (name === 'logs') {
    renderMachineLogs();
  }
  if (name === 'commands') {
    updateCmdArgsHint();
    loadMachineCommands();
  }
  if (name === 'license') {
    updateLicServerUrlDisplay();
    rebuildLicKeyPortalSelect();
    loadRemoteLicenseStatus();
  }
}

// ---------------------------------------------------------------------------
// Remote IPC query helper (WebSocket-based with HTTP fallback)
// ---------------------------------------------------------------------------
async function agentIpc(verb, fields, machineForQuery) {
  var targetMachine = (machineForQuery != null && String(machineForQuery).trim() !== '')
    ? String(machineForQuery).trim()
    : '';
  if (!targetMachine) {
    ensureMachineContext();
    targetMachine = String(selMachine || '').trim();
  }
  if (!targetMachine) return { ok: false, error: 'No machine selected' };

  // Try WebSocket first
  if (dashWs && dashWsReady) {
    var reqId = mkReqId();
    return new Promise(function (resolve) {
      var timer = setTimeout(function () {
        delete dashWsPending[reqId];
        resolve({ ok: false, error: 'Agent did not respond in time. The service may be busy or unreachable.' });
      }, 16000);
      dashWsPending[reqId] = { resolve: resolve, timer: timer };
      dashWs.send(JSON.stringify({
        type: 'query',
        machine: targetMachine,
        verb: verb,
        reqId: reqId,
        fields: fields || {}
      }));
    });
  }

  // HTTP fallback if WebSocket is not connected
  var res = await api('POST', API + '/agents/' + encodeURIComponent(targetMachine) + '/ipc', { verb: verb, fields: fields || {} });
  if (!res.ok) {
    var msg = (res.data && res.data.error) ? res.data.error : (res.error || 'IPC query failed');
    if (res.status === 502) msg = 'No live WebSocket (/ws/agent). The agent may be on HTTP-only mode. See the yellow banner on Backup or the poll only badge on Agents.';
    if (res.status === 504) msg = 'Agent did not respond in time. The service may be busy or unreachable.';
    return { ok: false, error: msg };
  }
  return res.data || res;
}

function ipcKvHtml(obj) {
  if (!obj || typeof obj !== 'object') return '';
  var keys = Object.keys(obj);
  if (!keys.length) return '<span class="detail" style="color:var(--muted)">No data</span>';
  var h = '<dl class="ipc-kv">';
  for (var i = 0; i < keys.length; i++) {
    h += '<dt>' + escHtml(keys[i]) + '</dt><dd>' + escHtml(obj[keys[i]]) + '</dd>';
  }
  h += '</dl>';
  return h;
}

// ---------------------------------------------------------------------------
// Backup wizard (Start › Where › What › When › Plans)
// ---------------------------------------------------------------------------
/** 0 intro, 1 locations, 2 plan what, 3 plan when, 4 list */
var bkWizardStep = 0;
var cachedDestinations = [];
var planVolumes = [];
var editingPlanName = '';
/** When opening Edit Plan from the list, select this repo in planDest after locations load. */
var pendingPlanEditRepo = '';
var bkPlanEncryptHooked = false;
var bkPlanDraftTimer = null;
/** True while applying agent plan or draft (skip draft save). */
var bkPlanLoadingFromAgent = false;

function bkPlanDraftStorageKey() {
  var m = String(selMachine || '').trim();
  var repo = bkWizardPlanRepoTrimmed();
  if (!m || !repo) return '';
  return 'bsafeMgrPlanDraft_v1\t' + m + '\t' + repo;
}

function savePlanFormDraft() {
  if (bkPlanLoadingFromAgent) return;
  if (editingPlanName) return;
  var key = bkPlanDraftStorageKey();
  if (!key || typeof sessionStorage === 'undefined') return;
  try {
    var schedDays = [];
    var sd = document.querySelectorAll('.sched-day:checked');
    for (var i = 0; i < sd.length; i++) schedDays.push(sd[i].value);
    var d = {
      planName: (document.getElementById('planName') && document.getElementById('planName').value) || '',
      planType: (document.getElementById('planType') && document.getElementById('planType').value) || 'incremental',
      keepDays: (document.getElementById('planKeepDays') && document.getElementById('planKeepDays').value) || '7',
      encrypt: !!(document.getElementById('planEncrypt') && document.getElementById('planEncrypt').checked),
      transient: !!(document.getElementById('planTransient') && document.getElementById('planTransient').checked),
      planVolumes: planVolumes.slice(),
      schedDays: schedDays,
      schedInterval: (document.getElementById('schedInterval') && document.getElementById('schedInterval').value) || 'daily',
      schedStart: (document.getElementById('schedStart') && document.getElementById('schedStart').value) || '02:00',
      schedEnd: (document.getElementById('schedEnd') && document.getElementById('schedEnd').value) || '06:00'
    };
    sessionStorage.setItem(key, JSON.stringify(d));
  } catch (_) {}
}

function schedulePlanFormDraftSave() {
  if (bkWizardStep !== 2 && bkWizardStep !== 3) return;
  if (editingPlanName) return;
  if (bkPlanLoadingFromAgent) return;
  clearTimeout(bkPlanDraftTimer);
  bkPlanDraftTimer = setTimeout(savePlanFormDraft, 500);
}

function clearPlanFormDraft() {
  var key = bkPlanDraftStorageKey();
  if (!key || typeof sessionStorage === 'undefined') return;
  try {
    sessionStorage.removeItem(key);
  } catch (_) {}
}

function restorePlanFormDraftIfAny() {
  if (editingPlanName) return;
  var key = bkPlanDraftStorageKey();
  if (!key || typeof sessionStorage === 'undefined') return;
  var raw;
  try {
    raw = sessionStorage.getItem(key);
  } catch (_) {
    return;
  }
  if (!raw) return;
  var d;
  try {
    d = JSON.parse(raw);
  } catch (_) {
    return;
  }
  if (!d || typeof d !== 'object') return;
  bkPlanLoadingFromAgent = true;
  try {
    var pv = d.planVolumes;
    if (Array.isArray(pv)) {
      planVolumes = pv.map(function (x) {
        return String(x);
      }).filter(Boolean);
      renderPlanVolumes();
    }
    if (d.planName != null && document.getElementById('planName')) document.getElementById('planName').value = d.planName;
    if (d.planType && document.getElementById('planType')) document.getElementById('planType').value = d.planType;
    if (d.keepDays != null && document.getElementById('planKeepDays')) document.getElementById('planKeepDays').value = String(d.keepDays);
    var checks = document.querySelectorAll('.sched-day');
    for (var i = 0; i < checks.length; i++) checks[i].checked = false;
    if (Array.isArray(d.schedDays)) {
      for (var s = 0; s < d.schedDays.length; s++) {
        var v = d.schedDays[s];
        for (var j = 0; j < checks.length; j++) {
          if (checks[j].value === v) checks[j].checked = true;
        }
      }
    }
    if (d.schedInterval && document.getElementById('schedInterval')) document.getElementById('schedInterval').value = d.schedInterval;
    if (d.schedStart && document.getElementById('schedStart')) document.getElementById('schedStart').value = d.schedStart;
    if (d.schedEnd && document.getElementById('schedEnd')) document.getElementById('schedEnd').value = d.schedEnd;
    var enc = document.getElementById('planEncrypt');
    if (enc && typeof d.encrypt === 'boolean') {
      enc.checked = d.encrypt;
      var encRow = document.getElementById('planEncryptPwRow');
      if (encRow) encRow.style.display = enc.checked ? '' : 'none';
    }
    if (d.transient != null) {
      var tr = document.getElementById('planTransient');
      if (tr) tr.checked = !!d.transient;
    }
    var msgEl = document.getElementById('planFormMsg');
    if (msgEl && planVolumes.length)
      msgEl.innerHTML = '<div class="detail">Restored in-progress selections from this browser tab (repository + machine).</div>';
  } finally {
    bkPlanLoadingFromAgent = false;
  }
}

function planBackupSourcesValidationMessage() {
  var typeEl = document.getElementById('planType');
  var type = (typeEl && typeEl.value) || 'incremental';
  if (type === 'bare_metal') {
    for (var i = 0; i < planVolumes.length; i++) {
      if (/^disk:\d+$/i.test(String(planVolumes[i]).trim())) return '';
    }
    return 'Bare metal needs at least one physical disk in the list. Click Load volumes, choose Disk 0, Disk 1, …, and Add for each disk to include.';
  }
  if (!planVolumes.length)
    return 'Add at least one source volume. The repository is only the destination; it does not choose what to back up.';
  return '';
}

function applyPlanScheduleToForm(mode, timeSpec) {
  mode = String(mode || '').toLowerCase();
  timeSpec = String(timeSpec || '');
  var checks = document.querySelectorAll('.sched-day');
  for (var i = 0; i < checks.length; i++) checks[i].checked = false;
  var si = document.getElementById('schedInterval');
  var ss = document.getElementById('schedStart');
  var se = document.getElementById('schedEnd');
  if (mode === 'none' || !timeSpec) return;
  var parts = timeSpec.split('@');
  if (parts.length === 3) {
    var daysPart = parts[0];
    var intervalPart = parts[1];
    var windowPart = parts[2];
    var days = daysPart.split(',');
    for (var d = 0; d < days.length; d++) {
      var dv = String(days[d] || '')
        .trim()
        .toLowerCase();
      for (var j = 0; j < checks.length; j++) {
        if (checks[j].value === dv) checks[j].checked = true;
      }
    }
    if (si) {
      if (intervalPart === '24h') si.value = 'daily';
      else if (/^\d+h$/.test(intervalPart)) {
        var want = intervalPart;
        if (si.querySelector('option[value="' + want + '"]')) si.value = want;
        else si.value = 'daily';
      } else si.value = 'daily';
    }
    var win = windowPart.split('-');
    if (win.length === 2 && ss && se) {
      ss.value = win[0].trim().substring(0, 5);
      se.value = win[1].trim().substring(0, 5);
    }
    return;
  }
  if (mode === 'daily' && /^\d{2}:\d{2}$/.test(timeSpec)) {
    schedSelectAll();
    if (si) si.value = 'daily';
    if (ss) ss.value = timeSpec;
    if (se) {
      var h = parseInt(timeSpec.slice(0, 2), 10);
      var m = parseInt(timeSpec.slice(3, 5), 10);
      m += 60;
      h += Math.floor(m / 60);
      m = m % 60;
      if (h >= 24) h = 23;
      se.value = (h < 10 ? '0' : '') + h + ':' + (m < 10 ? '0' : '') + m;
    }
    return;
  }
  if (mode === 'weekly' && /^[a-z]{3}@\d{2}:\d{2}$/i.test(timeSpec)) {
    var wparts = timeSpec.split('@');
    var dayv = String(wparts[0] || '')
      .trim()
      .toLowerCase();
    for (var wj = 0; wj < checks.length; wj++) {
      if (checks[wj].value === dayv) checks[wj].checked = true;
    }
    if (si) si.value = 'daily';
    if (ss && wparts[1]) ss.value = wparts[1].trim().substring(0, 5);
    if (se && wparts[1]) se.value = wparts[1].trim().substring(0, 5);
  }
}

function applyPlanRecordToForm(rec) {
  if (!rec || typeof rec !== 'object') return;
  bkPlanLoadingFromAgent = true;
  try {
    if (rec.type && document.getElementById('planType')) document.getElementById('planType').value = rec.type;
    var kd = rec.keepDays || rec.keep_days;
    if (kd != null && document.getElementById('planKeepDays')) document.getElementById('planKeepDays').value = String(kd);
    var encVal = rec.encrypt;
    var enc = document.getElementById('planEncrypt');
    if (enc) {
      enc.checked = encVal === 'yes' || encVal === '1' || encVal === 'true';
      var encRow = document.getElementById('planEncryptPwRow');
      if (encRow) encRow.style.display = enc.checked ? '' : 'none';
    }
    var epw = document.getElementById('planEncryptPw');
    if (epw) epw.value = '';
    var it = rec.includeTransient || rec.include_transient;
    var tr = document.getElementById('planTransient');
    if (tr) tr.checked = it === 'yes' || it === '1' || it === 'true';
    var volRaw = rec.volume || '';
    if (volRaw) {
      planVolumes = String(volRaw)
        .split(',')
        .map(function (s) {
          return s.trim();
        })
        .filter(Boolean);
    } else planVolumes = [];
    renderPlanVolumes();
    applyPlanScheduleToForm(rec.schedule || rec.schedule_mode || '', rec.time || rec.scheduleTimeUtc || '');
  } finally {
    bkPlanLoadingFromAgent = false;
  }
}

async function loadPlanIntoFormFromAgent(repo, planName) {
  if (!repo || !planName) return;
  var msgEl = document.getElementById('planFormMsg');
  var r = await agentIpc('plan_list', { repo: repo });
  if (!ipcOk(r)) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(r.error || r.message || 'Could not load plan') + '</div>';
    return;
  }
  var data = r.data;
  var plans = null;
  if (data) {
    try {
      plans = typeof data === 'string' ? JSON.parse(data) : data;
    } catch (_) {}
  }
  if (!Array.isArray(plans)) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">Unexpected plan list response.</div>';
    return;
  }
  var rec = null;
  for (var i = 0; i < plans.length; i++) {
    var p = plans[i];
    if (p && String(p.name || '') === planName) {
      rec = p;
      break;
    }
  }
  if (!rec) {
    if (msgEl)
      msgEl.innerHTML = '<div class="msg-err">Plan "' + escHtml(planName) + '" was not found at this repository.</div>';
    return;
  }
  applyPlanRecordToForm(rec);
  if (msgEl)
    msgEl.innerHTML =
      '<div class="detail">Loaded settings from the agent. Enter the encryption password only if you are changing it; Credential Manager is used when the box is empty.</div>';
}

function bkWizardSkipToPlans() {
  bkWizardShowStep(4);
}

function bkPlanRefreshTitles() {
  var titleEl = document.getElementById('planFormTitle');
  var subEl = document.getElementById('planFormSub');
  var editing = !!editingPlanName;
  if (bkWizardStep === 2) {
    if (titleEl) titleEl.textContent = editing ? 'Edit plan: what to back up' : 'What to back up';
    if (subEl)
      subEl.textContent =
        'Choose the backup repository (destination), retention, source volumes, and encryption. New repositories default to encrypted storage.';
  } else if (bkWizardStep === 3) {
    if (titleEl) titleEl.textContent = editing ? 'Edit plan: when to back up' : 'When to back up';
    if (subEl) subEl.textContent = 'Set the schedule. After you save, you can run immediately from the plan list; otherwise the first run is at the next scheduled time.';
  }
}

function bkWizardShowStep(step) {
  bkWizardStep = step;
  var ids = ['bkHome', 'bkDest', 'bkPlanForm', 'bkPlanList'];
  for (var i = 0; i < ids.length; i++) {
    var el = document.getElementById(ids[i]);
    if (el) el.style.display = 'none';
  }
  var whatEl = document.getElementById('bkPlanStepWhat');
  var whenEl = document.getElementById('bkPlanStepWhen');
  if (whatEl) whatEl.style.display = '';
  if (whenEl) whenEl.style.display = 'none';

  if (step === 0) {
    var h = document.getElementById('bkHome');
    if (h) h.style.display = '';
  } else if (step === 1) {
    var d = document.getElementById('bkDest');
    if (d) d.style.display = '';
  } else if (step === 2) {
    var pf = document.getElementById('bkPlanForm');
    if (pf) pf.style.display = '';
    if (whatEl) whatEl.style.display = '';
    if (whenEl) whenEl.style.display = 'none';
    bkPlanRefreshTitles();
    bkPreparePlanFormPanel();
  } else if (step === 3) {
    var pf3 = document.getElementById('bkPlanForm');
    if (pf3) pf3.style.display = '';
    if (whatEl) whatEl.style.display = 'none';
    if (whenEl) whenEl.style.display = '';
    bkPlanRefreshTitles();
  } else if (step === 4) {
    var pl = document.getElementById('bkPlanList');
    if (pl) pl.style.display = '';
    loadRemotePlans();
  }

  bkWizardUpdateCrumb();
  bkWizardUpdateFooter();
}

function ensurePlanFormEncryptHook() {
  if (bkPlanEncryptHooked) return;
  var enc = document.getElementById('planEncrypt');
  if (!enc) return;
  enc.addEventListener('change', function () {
    var row = document.getElementById('planEncryptPwRow');
    if (row) row.style.display = this.checked ? '' : 'none';
    bkWizardUpdateFooter();
    schedulePlanFormDraftSave();
  });
  bkPlanEncryptHooked = true;
}

function bkPreparePlanFormPanel() {
  ensurePlanFormEncryptHook();
  populatePlanDestDropdown().then(async function () {
    if (pendingPlanEditRepo) {
      var sel = document.getElementById('planDest');
      var want = pendingPlanEditRepo;
      pendingPlanEditRepo = '';
      if (sel && want) {
        sel.value = want;
        if (sel.value !== want) {
          for (var j = 0; j < sel.options.length; j++) {
            if (String(sel.options[j].value).toLowerCase() === want.toLowerCase()) {
              sel.value = sel.options[j].value;
              break;
            }
          }
        }
      }
    }
    var sel0 = document.getElementById('planDest');
    var effRepo = (sel0 && sel0.value || '').trim();
    var pn = editingPlanName;
    if (pn && effRepo) await loadPlanIntoFormFromAgent(effRepo, pn);
    else restorePlanFormDraftIfAny();
    loadPlanDiskVolumes();
    bkWizardUpdateFooter();
  });
  var sel = document.getElementById('planDest');
  if (sel && !sel._bkFooterHook) {
    sel._bkFooterHook = true;
    sel.addEventListener('change', function () {
      bkWizardUpdateFooter();
      schedulePlanFormDraftSave();
    });
  }
  ['planName', 'planKeepDays', 'planEncryptPw'].forEach(function (id) {
    var el = document.getElementById(id);
    if (el && !el._bkFh) {
      el._bkFh = true;
      el.addEventListener('input', function () {
        bkWizardUpdateFooter();
        schedulePlanFormDraftSave();
      });
    }
  });
  var trans = document.getElementById('planTransient');
  if (trans && !trans._bkFh) {
    trans._bkFh = true;
    trans.addEventListener('change', function () {
      bkWizardUpdateFooter();
      schedulePlanFormDraftSave();
    });
  }
  var ptype = document.getElementById('planType');
  if (ptype && !ptype._bkFh) {
    ptype._bkFh = true;
    ptype.addEventListener('change', function () {
      bkWizardUpdateFooter();
      schedulePlanFormDraftSave();
    });
  }
  if (!document.body._bkSchedDraftHooked) {
    document.body._bkSchedDraftHooked = true;
    var schedChecks = document.querySelectorAll('.sched-day');
    for (var sc = 0; sc < schedChecks.length; sc++) {
      schedChecks[sc].addEventListener('change', function () {
        bkWizardUpdateFooter();
        schedulePlanFormDraftSave();
      });
    }
    ['schedInterval', 'schedStart', 'schedEnd'].forEach(function (sid) {
      var el = document.getElementById(sid);
      if (el && !el._bkSchedDf) {
        el._bkSchedDf = true;
        el.addEventListener('change', function () {
          bkWizardUpdateFooter();
          schedulePlanFormDraftSave();
        });
      }
    });
  }
}

function bkWizardUpdateCrumb() {
  var crumb = document.getElementById('bkCrumb');
  if (!crumb) return;
  var esc = function (s) { return String(s).replace(/"/g, '&quot;'); };
  var link = function (step, label) {
    return '<a href="#" class="bc-link" onclick="bkWizardShowStep(' + step + ');return false">' + esc(label) + '</a>';
  };
  var sep = '<span class="bc-sep">&#8250;</span>';
  var cur = function (t) { return '<span class="bc-current">' + esc(t) + '</span>'; };
  if (bkWizardStep === 0) {
    crumb.innerHTML = cur('Start');
    return;
  }
  var parts = [link(0, 'Start')];
  parts.push(sep);
  parts.push(bkWizardStep === 1 ? cur('Where') : link(1, 'Where'));
  parts.push(sep);
  parts.push(bkWizardStep === 2 ? cur('What') : link(2, 'What'));
  parts.push(sep);
  parts.push(bkWizardStep === 3 ? cur('When') : link(3, 'When'));
  parts.push(sep);
  parts.push(bkWizardStep === 4 ? cur('Plans') : link(4, 'Plans'));
  crumb.innerHTML = parts.join('');
}

function bkWizardCanAdvanceDestination() {
  var name = (document.getElementById('destAddName') && document.getElementById('destAddName').value || '').trim();
  var repo = (document.getElementById('destAddRepo') && document.getElementById('destAddRepo').value || '').trim();
  if (name && repo) return true;
  return !!(cachedDestinations && cachedDestinations.length);
}

function bkWizardPlanRepoTrimmed() {
  var sel = document.getElementById('planDest');
  return (sel && sel.value || '').trim();
}

function bkWizardCanAdvancePlanWhat() {
  if (!bkWizardPlanRepoTrimmed()) return false;
  return !planBackupSourcesValidationMessage();
}

function bkWizardCanSavePlanForm() {
  var repo = bkWizardPlanRepoTrimmed();
  if (!repo) return false;
  if (planBackupSourcesValidationMessage()) return false;
  var enc = document.getElementById('planEncrypt');
  var encrypt = enc && enc.checked;
  var encPw = (document.getElementById('planEncryptPw') && document.getElementById('planEncryptPw').value || '').trim();
  if (encrypt && encPw.length > 0 && encPw.length < 8) return false;
  return true;
}

function bkWizardUpdateFooter() {
  var backBtn = document.getElementById('bkWizardBackBtn');
  var nextBtn = document.getElementById('bkWizardNextBtn');
  if (!backBtn || !nextBtn) return;
  backBtn.disabled = bkWizardStep === 0;
  if (bkWizardStep === 0) {
    nextBtn.textContent = 'Next';
    nextBtn.disabled = false;
  } else if (bkWizardStep === 1) {
    nextBtn.textContent = 'Next';
    nextBtn.disabled = !bkWizardCanAdvanceDestination();
  } else if (bkWizardStep === 2) {
    nextBtn.textContent = 'Next';
    nextBtn.disabled = !bkWizardCanAdvancePlanWhat();
  } else if (bkWizardStep === 3) {
    nextBtn.textContent = 'Save plan';
    nextBtn.disabled = !bkWizardCanSavePlanForm();
  } else if (bkWizardStep === 4) {
    nextBtn.textContent = 'Refresh';
    nextBtn.disabled = false;
  } else {
    nextBtn.textContent = 'Next';
    nextBtn.disabled = true;
  }
}

async function bkWizardTryAdvanceDestination() {
  var name = (document.getElementById('destAddName') && document.getElementById('destAddName').value || '').trim();
  var repo = (document.getElementById('destAddRepo') && document.getElementById('destAddRepo').value || '').trim();
  if (name && repo) {
    await saveDestination();
    await refreshDestinationsCacheQuiet();
    if (!cachedDestinations.length) {
      showToast('Fix location errors or save the location before continuing.', 'error');
      return false;
    }
    return true;
  }
  await refreshDestinationsCacheQuiet();
  if (!cachedDestinations.length) {
    showToast('Add and save at least one backup location before continuing.', 'info');
    return false;
  }
  return true;
}

async function bkWizardNext() {
  switch (bkWizardStep) {
    case 0:
      bkWizardShowStep(1);
      loadRemoteDestinations();
      return;
    case 1:
      if (!(await bkWizardTryAdvanceDestination())) return;
      editingPlanName = '';
      pendingPlanEditRepo = '';
      resetPlanForm();
      bkWizardShowStep(2);
      return;
    case 2:
      {
        var pv = planBackupSourcesValidationMessage();
        if (pv) {
          showToast(pv, 'error');
          return;
        }
      }
      savePlanFormDraft();
      bkWizardShowStep(3);
      return;
    case 3: {
      var ok = await savePlan();
      if (!ok) return;
      bkWizardShowStep(4);
      return;
    }
    case 4:
      await loadRemotePlans();
      return;
    default:
      return;
  }
}

function bkWizardBack() {
  switch (bkWizardStep) {
    case 0:
      return;
    case 1:
      bkWizardShowStep(0);
      return;
    case 2:
      savePlanFormDraft();
      bkWizardShowStep(1);
      return;
    case 3:
      savePlanFormDraft();
      bkWizardShowStep(2);
      return;
    case 4:
      bkWizardShowStep(0);
      return;
    default:
      return;
  }
}

function bkNewPlan() {
  editingPlanName = '';
  pendingPlanEditRepo = '';
  resetPlanForm();
  bkWizardShowStep(2);
}

function resetPlanForm() {
  planVolumes = [];
  var setVal = function (id, val) { var el = document.getElementById(id); if (el) el.value = val; };
  setVal('planName', 'default');
  setVal('planType', 'incremental');
  setVal('planKeepDays', '7');
  setVal('schedInterval', 'daily');
  setVal('schedStart', '02:00');
  setVal('schedEnd', '06:00');
  var enc = document.getElementById('planEncrypt');
  if (enc) enc.checked = true;
  var encRow = document.getElementById('planEncryptPwRow');
  if (encRow) encRow.style.display = '';
  setVal('planEncryptPw', '');
  var trans = document.getElementById('planTransient');
  if (trans) trans.checked = false;
  var checks = document.querySelectorAll('.sched-day');
  for (var i = 0; i < checks.length; i++) checks[i].checked = false;
  renderPlanVolumes();
  var msgEl = document.getElementById('planFormMsg');
  if (msgEl) msgEl.innerHTML = '';
  pendingPlanEditRepo = '';
}

function bkShowView(view) {
  if (view === 'home') bkWizardShowStep(0);
  else if (view === 'dest') {
    bkWizardShowStep(1);
    loadRemoteDestinations();
  } else if (view === 'planList') {
    bkWizardShowStep(4);
  } else if (view === 'planForm') {
    bkWizardShowStep(2);
  }
}

function schedSelectAll() {
  var checks = document.querySelectorAll('.sched-day');
  for (var i = 0; i < checks.length; i++) checks[i].checked = true;
}

// ---------------------------------------------------------------------------
// Remote operations: Backup tab - Locations (IPC: list_destinations, etc.)
// ---------------------------------------------------------------------------
/** Refresh cachedDestinations from the agent without writing Backup > Locations DOM (e.g. plan list, recover). */
async function refreshDestinationsCacheQuiet() {
  var r = await agentIpc('list_destinations');
  if (!ipcOk(r)) return { ok: false, error: ipcErrMsg(r) };
  cachedDestinations = ipcDataArray(r);
  recoverPopulateDestDropdown();
  return { ok: true };
}

async function loadRemoteDestinations() {
  var el = document.getElementById('remoteDestContent');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading locations...</span>';
  var r = await agentIpc('list_destinations');
  if (!r.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(r.error || 'Failed to load locations') + '</div>'; return; }
  var parsed = ipcDataArray(r);
  cachedDestinations = parsed;
  recoverPopulateDestDropdown();
  bkWizardUpdateFooter();
  if (!parsed.length) {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">No locations configured.</span>';
    return;
  }
  var h = '<table><thead><tr><th>Name</th><th>Path</th><th>Actions</th></tr></thead><tbody>';
  for (var i = 0; i < parsed.length; i++) {
    var d = parsed[i];
    var n = d.name || d.Name || '';
    var p = d.repo || d.Repo || d.path || d.Path || '';
    var nSafe = jsAttrString(n);
    var pSafe = jsAttrString(p);
    h += '<tr><td style="font-weight:600">' + escHtml(n) + '</td>';
    h += '<td style="word-break:break-all">' + escHtml(p) + '</td>';
    h += '<td><button class="btn btn-ghost btn-sm" onclick="editDest(\'' + nSafe + '\',\'' + pSafe + '\')">Edit</button> ';
    h += '<button class="btn btn-danger btn-sm" onclick="deleteDest(\'' + nSafe + '\')">Delete</button></td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
  recoverPopulateDestDropdown();
}

function recoverPopulateDestDropdown() {
  var sel = document.getElementById('recoverBrowseDestSelect');
  if (!sel) return;
  var prev = sel.value;
  sel.innerHTML = '<option value="">Default repo path</option>';
  for (var i = 0; i < cachedDestinations.length; i++) {
    var d = cachedDestinations[i];
    var n = d.name || d.Name || '';
    if (!n) continue;
    var opt = document.createElement('option');
    opt.value = n;
    var rp = d.repo || d.Repo || d.path || d.Path || '';
    opt.textContent = rp ? (n + ' - ' + rp) : n;
    sel.appendChild(opt);
  }
  if (prev) {
    for (var j = 0; j < sel.options.length; j++) {
      if (sel.options[j].value === prev) { sel.value = prev; break; }
    }
  }
}

function editDest(name, path) {
  document.getElementById('destAddName').value = name;
  document.getElementById('destAddRepo').value = path;
  document.getElementById('destFormTitle').textContent = 'Edit Location: ' + name;
}

function clearDestForm() {
  document.getElementById('destAddName').value = '';
  document.getElementById('destAddRepo').value = '';
  var userEl = document.getElementById('destAddUser'); if (userEl) userEl.value = '';
  var passEl = document.getElementById('destAddPass'); if (passEl) passEl.value = '';
  document.getElementById('destFormTitle').textContent = 'Add Location';
  var msgEl = document.getElementById('destMsg'); if (msgEl) msgEl.innerHTML = '';
}

/** Add or update a saved path on the agent; optional UNC credentials. */
async function persistAgentLocation(name, repo, user, pass) {
  var r = await agentIpc('add_destination', { name: name, repo: repo });
  if (!r.ok) return { ok: false, credsOk: true, addResult: r };
  if ((user || '').trim()) {
    var cr = await agentIpc('set_destination_credentials', { name: name, user: user.trim(), password: pass || '' });
    if (!cr.ok) return { ok: false, credsOk: false, addResult: r, credsResult: cr };
  }
  return { ok: true, credsOk: true, addResult: r };
}

async function saveDestination() {
  var name = (document.getElementById('destAddName').value || '').trim();
  var repo = (document.getElementById('destAddRepo').value || '').trim();
  var user = (document.getElementById('destAddUser') || {}).value || '';
  var pass = (document.getElementById('destAddPass') || {}).value || '';
  var msgEl = document.getElementById('destMsg');
  if (!name || !repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Name and path are required.</div>'; return; }
  if (msgEl) msgEl.innerHTML = '';
  var pr = await persistAgentLocation(name, repo, user, pass);
  if (!pr.ok) {
    if (!pr.credsOk && msgEl) {
      msgEl.innerHTML = '<div class="msg-err">Location saved but credentials failed: ' + escHtml((pr.credsResult && (pr.credsResult.error || pr.credsResult.message)) || '') + '</div>';
      loadRemoteDestinations();
      return;
    }
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml((pr.addResult && (pr.addResult.error || pr.addResult.message)) || 'Failed') + '</div>';
    return;
  }
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Location saved.</div>';
  clearDestForm();
  loadRemoteDestinations();
}

// ---------------------------------------------------------------------------
// Destinations sub-tab (first-class, with service-account access test)
// ---------------------------------------------------------------------------
async function loadDestTab() {
  var el = document.getElementById('destTabList');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading destinations...</span>';
  var r = await agentIpc('list_destinations');
  if (!r.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed to load destinations') + '</div>'; return; }
  var parsed = ipcDataArray(r);
  cachedDestinations = parsed;
  if (!parsed.length) {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">No destinations yet. Add one below.</span>';
    return;
  }
  var h = '<table><thead><tr><th>Name</th><th>Path</th><th>Actions</th></tr></thead><tbody>';
  for (var i = 0; i < parsed.length; i++) {
    var d = parsed[i];
    var n = d.name || d.Name || '';
    var p = d.repo || d.Repo || d.path || d.Path || '';
    var nSafe = jsAttrString(n);
    var pSafe = jsAttrString(p);
    h += '<tr><td style="font-weight:600;cursor:pointer" title="Click to edit" onclick="editDestTab(\'' + nSafe + '\',\'' + pSafe + '\')">' + escHtml(n) + '</td>';
    h += '<td style="word-break:break-all;cursor:pointer" title="Click to edit" onclick="editDestTab(\'' + nSafe + '\',\'' + pSafe + '\')">' + escHtml(p) + '</td>';
    h += '<td><button class="btn btn-ghost btn-sm" onclick="testDestTabByPath(\'' + pSafe + '\')">Test</button> ';
    h += '<button class="btn btn-ghost btn-sm" onclick="editDestTab(\'' + nSafe + '\',\'' + pSafe + '\')">Edit</button> ';
    h += '<button class="btn btn-danger btn-sm" onclick="deleteDestTab(\'' + nSafe + '\')">Delete</button></td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

async function editDestTab(name, path) {
  var setVal = function (id, v) { var e = document.getElementById(id); if (e) e.value = v; };
  setVal('destTabName', name);
  setVal('destTabRepo', path);
  setVal('destTabUser', '');
  setVal('destTabPass', '');
  setVal('destTabEncrypt', '');
  var t = document.getElementById('destTabFormTitle');
  if (t) t.textContent = 'Edit destination: ' + name;
  var m = document.getElementById('destTabMsg');
  if (m) m.innerHTML = '<div class="detail" style="color:var(--muted)">Editing "' + escHtml(name) + '". Leave password blank to keep the stored one.</div>';
  // Prefill the stored UNC username (passwords are never read back).
  try {
    var r = await agentIpc('get_destination_credentials_user', { name: name });
    if (r.ok) { var u = (ipcFields(r).user) || ''; if (u) setVal('destTabUser', u); }
  } catch (e) { /* best-effort prefill */ }
}

function clearDestTabForm() {
  var ids = ['destTabName', 'destTabRepo', 'destTabUser', 'destTabPass', 'destTabEncrypt'];
  for (var i = 0; i < ids.length; i++) { var e = document.getElementById(ids[i]); if (e) e.value = ''; }
  var t = document.getElementById('destTabFormTitle'); if (t) t.textContent = 'Add or edit a destination';
  var m = document.getElementById('destTabMsg'); if (m) m.innerHTML = '';
}

async function saveDestTab() {
  var name = (document.getElementById('destTabName').value || '').trim();
  var repo = (document.getElementById('destTabRepo').value || '').trim();
  var user = (document.getElementById('destTabUser') || {}).value || '';
  var pass = (document.getElementById('destTabPass') || {}).value || '';
  var msgEl = document.getElementById('destTabMsg');
  if (!name || !repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Name and path are required.</div>'; return; }
  if (msgEl) msgEl.innerHTML = '';
  var pr = await persistAgentLocation(name, repo, user, pass);
  if (!pr.ok) {
    if (!pr.credsOk && msgEl) {
      msgEl.innerHTML = '<div class="msg-err">Saved but credentials failed: ' + escHtml((pr.credsResult && (pr.credsResult.error || pr.credsResult.message)) || '') + '</div>';
      loadDestTab();
      return;
    }
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml((pr.addResult && (pr.addResult.error || pr.addResult.message)) || 'Failed') + '</div>';
    return;
  }
  // Optionally store the encryption password for this repo.
  var enc = (document.getElementById('destTabEncrypt') || {}).value || '';
  if (enc) {
    var er = await agentIpc('set_repo_encrypt_password', { repo: repo, password: enc });
    if (msgEl) msgEl.innerHTML = er.ok
      ? '<div class="msg-ok">Destination and encryption password saved.</div>'
      : '<div class="msg-err">Destination saved, but encryption password failed: ' + escHtml(er.error || er.message || '') + '</div>';
  } else if (msgEl) {
    msgEl.innerHTML = '<div class="msg-ok">Destination saved.</div>';
  }
  loadDestTab();
}

async function saveDestTabEncrypt() {
  var repo = (document.getElementById('destTabRepo').value || '').trim();
  var enc = (document.getElementById('destTabEncrypt') || {}).value || '';
  var msgEl = document.getElementById('destTabMsg');
  if (!repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Enter the destination path first.</div>'; return; }
  if (!enc) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Enter an encryption password to store.</div>'; return; }
  var er = await agentIpc('set_repo_encrypt_password', { repo: repo, password: enc });
  if (msgEl) msgEl.innerHTML = er.ok
    ? '<div class="msg-ok">Encryption password stored for this location.</div>'
    : '<div class="msg-err">' + escHtml(er.error || er.message || 'Failed') + '</div>';
}

async function deleteDestTab(name) {
  if (!name) return;
  var r = await agentIpc('delete_destination', { name: name });
  var msgEl = document.getElementById('destTabMsg');
  if (msgEl) msgEl.innerHTML = r.ok
    ? '<div class="msg-ok">Destination deleted.</div>'
    : '<div class="msg-err">' + escHtml(r.error || r.message || 'Delete failed') + '</div>';
  loadDestTab();
}

async function testDestTab() {
  var repo = (document.getElementById('destTabRepo').value || '').trim();
  var user = ((document.getElementById('destTabUser') || {}).value || '').trim();
  var pass = (document.getElementById('destTabPass') || {}).value || '';
  await runDestTabTest(repo, user, pass);
}

async function testDestTabByPath(path) {
  await runDestTabTest(path, '', '');
}

async function runDestTabTest(repo, user, pass) {
  var msgEl = document.getElementById('destTabMsg');
  if (!repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Enter a path first.</div>'; return; }
  if (msgEl) msgEl.innerHTML = '<span style="color:var(--muted)">Testing access on the agent...</span>';
  var fields = { repo: repo };
  if (user && /^\\\\/.test(repo)) { fields.unc_user = user; if (pass) fields.unc_password = pass; }
  var r = await agentIpc('test_destination', fields);
  var f = ipcFields(r);
  function mark(v) { return (v === '1' || v === 1 || v === true) ? '\u2713' : '\u2717'; }
  var existing = f.existing === '1';
  var encrypted = f.encrypted === '1';
  var lines = [];
  lines.push(mark(f.reachable) + ' Reachable by the backup service');
  lines.push(mark(f.writable) + ' Writable (create / write / delete)');
  if (existing) {
    if (encrypted) {
      lines.push('\u2713 Encrypted repository');
      lines.push(mark(f.hasPassword) + ' Encryption password stored on the agent');
      if (f.hasPassword === '1') lines.push(mark(f.unlockOk) + ' Stored password unlocks the repository');
    } else {
      lines.push('\u2022 Existing repository (not encrypted)');
    }
  } else {
    lines.push('\u2022 No repository here yet (created on first backup)');
  }
  var cls = r.ok ? 'msg-ok' : 'msg-err';
  var summary = r.message || f.message || '';
  var html = '<div class="' + cls + '" style="white-space:pre-line">' + escHtml(lines.join('\n'));
  if (summary) html += '\n\n' + escHtml(summary);
  html += '</div>';
  if (msgEl) msgEl.innerHTML = html;
}

function toggleRecoverAddLocation() {
  var p = document.getElementById('recoverAddLocPanel');
  var b = document.getElementById('recoverAddLocToggleBtn');
  if (!p || !b) return;
  var opening = p.style.display === 'none' || !p.style.display;
  p.style.display = opening ? 'block' : 'none';
  b.textContent = opening ? 'Hide advanced' : 'Advanced: backup locations';
}

function recoverClearAddLocationForm() {
  var ids = ['recoverAddLocName', 'recoverAddLocRepo', 'recoverAddLocUser', 'recoverAddLocPass'];
  for (var i = 0; i < ids.length; i++) {
    var el = document.getElementById(ids[i]);
    if (el) el.value = '';
  }
  var m = document.getElementById('recoverAddLocMsg');
  if (m) m.innerHTML = '';
}

async function recoverSaveAddLocation() {
  var name = (document.getElementById('recoverAddLocName') && document.getElementById('recoverAddLocName').value || '').trim();
  var repo = (document.getElementById('recoverAddLocRepo') && document.getElementById('recoverAddLocRepo').value || '').trim();
  var user = (document.getElementById('recoverAddLocUser') && document.getElementById('recoverAddLocUser').value || '').trim();
  var pass = (document.getElementById('recoverAddLocPass') && document.getElementById('recoverAddLocPass').value || '');
  var msgEl = document.getElementById('recoverAddLocMsg');
  if (!name || !repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Name and path are required.</div>'; return; }
  if (msgEl) msgEl.innerHTML = '';
  var pr = await persistAgentLocation(name, repo, user, pass);
  if (!pr.ok) {
    if (!pr.credsOk && msgEl) {
      msgEl.innerHTML = '<div class="msg-err">Location saved but credentials failed: ' + escHtml((pr.credsResult && (pr.credsResult.error || pr.credsResult.message)) || '') + '</div>';
      await loadRemoteDestinations();
      loadRemoteSnapshots();
      return;
    }
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml((pr.addResult && (pr.addResult.error || pr.addResult.message)) || 'Failed') + '</div>';
    return;
  }
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Location saved.</div>';
  recoverClearAddLocationForm();
  await loadRemoteDestinations();
  loadRemoteSnapshots();
}

async function deleteDest(name) {
  if (!confirm('Delete location "' + name + '"?')) return;
  var msgEl = document.getElementById('destMsg');
  var r = await agentIpc('delete_destination', { name: name });
  if (!r.ok) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>'; return; }
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Location deleted.</div>';
  loadRemoteDestinations();
}

/**
 * Default backup repo for plan_list and for plan_run / plan_delete when the UI does not already know which repo row to use.
 * Uses agent registration repo when set; otherwise the first saved backup location (same source as New Plan).
 * Not used for license status (machine license is registry-only).
 */
async function getEffectiveBackupRepo() {
  var ag = agents.find(function (a) { return a.machine === selMachine; });
  var repo = (ag && ag.repo) ? String(ag.repo).trim() : '';
  if (repo) return { repo: repo };
  var rr = await refreshDestinationsCacheQuiet();
  if (!rr.ok) return { repo: '', listError: rr.error };
  for (var i = 0; i < cachedDestinations.length; i++) {
    var d = cachedDestinations[i];
    var p = (d && (d.repo || d.Repo || d.path || d.Path)) ? String(d.repo || d.Repo || d.path || d.Path).trim() : '';
    if (p) return { repo: p };
  }
  return { repo: '' };
}

/** All distinct repo roots to query for plans: registration repo plus every saved location (deduped). */
async function collectDistinctBackupRepos() {
  var out = [];
  var seen = Object.create(null);
  var add = function (p) {
    var k = String(p || '').trim();
    if (!k) return;
    var norm = k.toLowerCase();
    if (seen[norm]) return;
    seen[norm] = true;
    out.push(k);
  };
  var ag = agents.find(function (a) { return a.machine === selMachine; });
  if (ag && ag.repo) add(ag.repo);
  var rr = await refreshDestinationsCacheQuiet();
  if (!rr.ok) return { repos: [], listError: rr.error };
  for (var i = 0; i < cachedDestinations.length; i++) {
    var d = cachedDestinations[i];
    add(d.repo || d.Repo || d.path || d.Path || '');
  }
  return { repos: out, listError: '' };
}

// ---------------------------------------------------------------------------
// Remote operations: Backup tab - Plans
// ---------------------------------------------------------------------------
async function loadRemotePlans() {
  var el = document.getElementById('remotePlansContent');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading plans...</span>';
  var coll = await collectDistinctBackupRepos();
  if (coll.listError) {
    el.innerHTML = '<div class="msg-err">' + escHtml(coll.listError) + '</div>';
    return;
  }
  if (!coll.repos.length) {
    el.innerHTML = '<div class="msg-err">' + escHtml('No backup repository path for this agent. Add a location under Backup, or set the default repo when registering the agent.') + '</div>';
    return;
  }
  var merged = [];
  var errLines = [];
  var anyOk = false;
  var lastOutput = '';
  var lastFields = null;
  for (var ri = 0; ri < coll.repos.length; ri++) {
    var repoPath = coll.repos[ri];
    var r = await agentIpc('plan_list', { repo: repoPath });
    if (!ipcOk(r)) {
      errLines.push(repoPath + ': ' + (r.error || r.message || 'Failed'));
      continue;
    }
    anyOk = true;
    lastOutput = r.output || lastOutput;
    if (r.fields) lastFields = r.fields;
    var data = r.data;
    var plans = null;
    if (data) {
      try { plans = typeof data === 'string' ? JSON.parse(data) : data; } catch (_) {}
    }
    if (Array.isArray(plans)) {
      for (var j = 0; j < plans.length; j++) {
        var p = plans[j];
        if (!p || typeof p !== 'object') continue;
        p._queriedRepo = repoPath;
        merged.push(p);
      }
    }
  }
  if (!anyOk) {
    el.innerHTML = '<div class="msg-err">' + (errLines.length ? errLines.map(function (e) { return escHtml(e); }).join('<br>') : escHtml('Failed to load plans')) + '</div>';
    return;
  }
  if (merged.length > 0) {
    var multiRepo = coll.repos.length > 1;
    var h = '<table><thead><tr>';
    if (multiRepo) h += '<th>Location</th>';
    h += '<th>Name</th><th>Type</th><th>Retention</th><th>Schedule</th><th>Actions</th></tr></thead><tbody>';
    for (var i = 0; i < merged.length; i++) {
      var p = merged[i];
      var pn = p.name || p.planName || p.plan_name || 'default';
      var pnSafe = jsAttrString(pn);
      var rowRepo = String(p._queriedRepo || p.repo || '').trim();
      var rowRepoSafe = jsAttrString(rowRepo);
      h += '<tr>';
      if (multiRepo) {
        h += '<td style="font-size:.78rem;word-break:break-all;max-width:14rem">' + escHtml(rowRepo) + '</td>';
      }
      h += '<td style="font-weight:600">' + escHtml(pn) + '</td>';
      h += '<td>' + escHtml(p.type || 'incremental') + '</td>';
      h += '<td>' + escHtml(p.keepDays || p.keep_days || '?') + ' days</td>';
      h += '<td style="font-size:.82rem">' + escHtml(p.schedule || p.scheduleTimeUtc || p.time || '-') + '</td>';
      h += '<td>';
      h += '<button class="btn btn-primary btn-sm" onclick="runPlanByName(\'' + pnSafe + '\',\'' + rowRepoSafe + '\')">Run</button> ';
      h += '<button class="btn btn-ghost btn-sm" onclick="editPlanByName(\'' + pnSafe + '\',\'' + rowRepoSafe + '\')">Edit</button> ';
      h += '<button class="btn btn-danger btn-sm" onclick="deletePlanByName(\'' + pnSafe + '\',\'' + rowRepoSafe + '\')">Delete</button>';
      h += '</td></tr>';
    }
    h += '</tbody></table>';
    if (errLines.length) {
      h += '<div class="msg-err" style="margin-top:.75rem">Some locations could not be read:<br>' + errLines.map(function (e) { return escHtml(e); }).join('<br>') + '</div>';
    }
    el.innerHTML = h;
    return;
  }
  if (lastOutput && String(lastOutput).trim()) {
    el.innerHTML = '<pre style="white-space:pre-wrap;font-size:.8rem;color:var(--text);max-height:400px;overflow:auto">' + escHtml(lastOutput) + '</pre>';
    return;
  }
  if (lastFields && Object.keys(lastFields).length) {
    el.innerHTML = ipcKvHtml(lastFields);
    return;
  }
  el.innerHTML = '<span class="detail" style="color:var(--muted)">No plans found.</span>';
  if (errLines.length) {
    el.innerHTML += '<div class="msg-err" style="margin-top:.75rem">' + errLines.map(function (e) { return escHtml(e); }).join('<br>') + '</div>';
  }
}

async function runPlanByName(name, repoOpt) {
  var repo = String(repoOpt || '').trim();
  if (!repo) {
    var eff = await getEffectiveBackupRepo();
    if (eff.listError || !eff.repo) {
      showToast(eff.listError || 'No backup repository path for plans. Add a location under Backup or set the agent default repo.', 'error');
      return;
    }
    repo = eff.repo;
  }
  var r = await agentIpc('plan_run', { repo: repo, name: name });
  showToast(r.ok ? 'Plan "' + name + '" started.' : ('Failed: ' + (r.error || r.message || '')), r.ok ? 'success' : 'error');
}

function editPlanByName(name, repoForPlan) {
  editingPlanName = name;
  pendingPlanEditRepo = String(repoForPlan || '').trim();
  document.getElementById('planName').value = name;
  bkShowView('planForm');
}

async function deletePlanByName(name, repoOpt) {
  if (!confirm('Delete plan "' + name + '"?')) return;
  var repo = String(repoOpt || '').trim();
  if (!repo) {
    var eff = await getEffectiveBackupRepo();
    if (eff.listError || !eff.repo) {
      showToast(eff.listError || 'No backup repository path for plans. Add a location under Backup or set the agent default repo.', 'error');
      return;
    }
    repo = eff.repo;
  }
  var r = await agentIpc('plan_delete', { repo: repo, name: name });
  showToast(r.ok ? 'Plan deleted.' : ('Failed: ' + (r.error || r.message || '')), r.ok ? 'success' : 'error');
  if (r.ok) loadRemotePlans();
}

async function populatePlanDestDropdown() {
  var sel = document.getElementById('planDest');
  if (!sel) return;
  if (!cachedDestinations.length) {
    sel.innerHTML = '<option value="">Loading locations...</option>';
    await loadRemoteDestinations();
  }
  sel.innerHTML = '';
  for (var i = 0; i < cachedDestinations.length; i++) {
    var d = cachedDestinations[i];
    var opt = document.createElement('option');
    opt.value = d.repo || d.Repo || d.path || d.Path || '';
    opt.textContent = (d.name || d.Name || '') + ' (' + opt.value + ')';
    sel.appendChild(opt);
  }
  if (!cachedDestinations.length) {
    var opt = document.createElement('option');
    opt.value = '';
    opt.textContent = '(no locations configured)';
    sel.appendChild(opt);
  }
}

// Volume management for plan form (agent: list_disk_volumes -> JSON drives + physical disks)
var agentDiskVolCache = Object.create(null);
var agentDiskVolInflight = Object.create(null);

function diskVolumesItemsFromResult(r) {
  if (!ipcOk(r)) {
    return { ok: false, items: [], err: r.message || r.error || 'Failed to load volumes' };
  }
  var items = ipcDataArray(r);
  if (!items.length && r.output) {
    try {
      var parsed = JSON.parse(r.output);
      if (Array.isArray(parsed)) items = parsed;
    } catch (_) {
      var lines = String(r.output).split('\n');
      for (var i = 0; i < lines.length; i++) {
        var l = lines[i].trim();
        if (l) items.push({ label: l, value: l });
      }
    }
  }
  return { ok: true, items: items, err: '' };
}

function fillPlanVolumeSelectOptions(sel, items, includeBlank, blankLabel) {
  if (!sel) return;
  sel.innerHTML = '';
  if (includeBlank) {
    var blankOpt = document.createElement('option');
    blankOpt.value = '';
    blankOpt.textContent = blankLabel || '(optional)';
    sel.appendChild(blankOpt);
  }
  for (var i = 0; i < (items || []).length; i++) {
    var it = items[i];
    var opt = document.createElement('option');
    opt.value = it.value || it.path || it.letter || it.label || it;
    opt.textContent = it.label || it.name || opt.value;
    sel.appendChild(opt);
  }
}

function getDiskVolumesForMachine(machine, forceRefresh) {
  var m = String(machine || '').trim();
  if (!m) return Promise.resolve({ ok: false, items: [], err: 'No machine', at: 0 });
  if (!forceRefresh && agentDiskVolCache[m] && agentDiskVolCache[m].ok &&
      (Date.now() - agentDiskVolCache[m].at < 120000)) {
    return Promise.resolve(agentDiskVolCache[m]);
  }
  if (!forceRefresh && agentDiskVolInflight[m]) return agentDiskVolInflight[m];
  var p = (async function () {
    var r = await agentIpc('list_disk_volumes', {}, m);
    var parsed = diskVolumesItemsFromResult(r);
    var entry = { ok: parsed.ok, items: parsed.items, err: parsed.err, at: Date.now() };
    if (parsed.ok) agentDiskVolCache[m] = entry;
    return entry;
  })();
  agentDiskVolInflight[m] = p;
  p.finally(function () { delete agentDiskVolInflight[m]; });
  return p;
}

function prefetchAgentDiskVolumes(machine) {
  var m = String(machine || '').trim();
  if (!m || !canOperateAgents()) return;
  getDiskVolumesForMachine(m, false).catch(function () {});
}

async function populateVolumeSelectFromAgent(target, options) {
  options = options || {};
  var sel = typeof target === 'string' ? document.getElementById(target) : target;
  if (!sel) return;
  var includeBlank = !!options.includeBlank;
  var blankLabel = options.blankLabel || '(optional)';
  var showToastOnError = options.showToastOnError !== false;
  var showToastIfEmpty = options.showToastIfEmpty === true;
  var forceRefresh = !!options.forceRefresh;

  ensureMachineContext();
  var m = String(selMachine || '').trim();
  if (!m) {
    sel.innerHTML = '';
    var needM = document.createElement('option');
    needM.value = '';
    needM.textContent = 'Select a machine first';
    sel.appendChild(needM);
    return;
  }

  var cached = !forceRefresh && agentDiskVolCache[m];
  if (cached && cached.ok && cached.items && cached.items.length) {
    fillPlanVolumeSelectOptions(sel, cached.items, includeBlank, blankLabel);
  } else {
    sel.innerHTML = '<option value="">Loading...</option>';
  }

  var entry = await getDiskVolumesForMachine(m, forceRefresh);
  sel.innerHTML = '';
  if (!entry.ok) {
    var errOpt = document.createElement('option');
    errOpt.value = '';
    errOpt.textContent = entry.err || 'Failed to load';
    sel.appendChild(errOpt);
    if (showToastOnError) showToast(entry.err || 'Failed to load', 'error');
    return;
  }
  if (includeBlank) {
    var blankOpt = document.createElement('option');
    blankOpt.value = '';
    blankOpt.textContent = blankLabel;
    sel.appendChild(blankOpt);
  }
  if (!entry.items || !entry.items.length) {
    var emptyOpt = document.createElement('option');
    emptyOpt.value = '';
    emptyOpt.textContent = 'No volumes reported';
    sel.appendChild(emptyOpt);
    if (showToastIfEmpty) showToast('No volumes reported from agent.', 'info');
    return;
  }
  fillPlanVolumeSelectOptions(sel, entry.items, includeBlank, blankLabel);
}

async function loadPlanDiskVolumes() {
  await populateVolumeSelectFromAgent('planVolumeSelect', {
    includeBlank: false,
    showToastOnError: true,
    showToastIfEmpty: true,
    forceRefresh: true
  });
}

function planAddVolume() {
  var sel = document.getElementById('planVolumeSelect');
  if (!sel || !sel.value) return;
  var val = String(sel.value).trim();
  if (!val) return;
  var typeEl = document.getElementById('planType');
  if (/^disk:\d+$/i.test(val)) {
    if (typeEl && typeEl.value !== 'bare_metal') {
      typeEl.value = 'bare_metal';
      showToast('Plan type set to Bare Metal for physical disk backup.', 'info');
    }
  } else if (typeEl && typeEl.value === 'bare_metal') {
    showToast('Bare metal plans use physical disks (disk:0, disk:1, …). Switch to Incremental to add drive letters.', 'info');
    return;
  }
  if (planVolumes.indexOf(val) < 0) planVolumes.push(val);
  else {
    showToast(val + ' is already in the list.', 'info');
    return;
  }
  renderPlanVolumes();
  bkWizardUpdateFooter();
  schedulePlanFormDraftSave();
}

function planRemoveVolume() {
  var list = document.getElementById('planVolumeList');
  if (!list) return;
  var selected = list.querySelector('.plan-vol-item.selected');
  if (!selected) { showToast('Select a volume to remove', 'info'); return; }
  planVolumes = planVolumes.filter(function (v) { return v !== selected.dataset.vol; });
  renderPlanVolumes();
  bkWizardUpdateFooter();
  schedulePlanFormDraftSave();
}

function renderPlanVolumes() {
  var el = document.getElementById('planVolumeList');
  if (!el) return;
  if (!planVolumes.length) { el.innerHTML = '<span class="detail" style="color:var(--muted)">No volumes selected</span>'; return; }
  el.innerHTML = planVolumes.map(function (v) {
    return '<span class="plan-vol-item" data-vol="' + escHtml(v) + '" onclick="this.classList.toggle(\'selected\')" style="display:inline-block;padding:.2rem .6rem;margin:.15rem;border:1px solid var(--border);border-radius:4px;cursor:pointer;font-size:.82rem">' + escHtml(v) + '</span>';
  }).join('');
}

function getScheduleString() {
  var days = [];
  var checks = document.querySelectorAll('.sched-day:checked');
  for (var i = 0; i < checks.length; i++) days.push(checks[i].value);
  if (!days.length) return '';
  var interval = document.getElementById('schedInterval').value || 'daily';
  var start = document.getElementById('schedStart').value || '02:00';
  var end = document.getElementById('schedEnd').value || '06:00';
  // Match Agent and scheduler: custom mode with 24h = once per day on selected days; window must be HH:MM-HH:MM.
  if (interval === 'daily') return days.join(',') + '@24h@' + start + '-' + end;
  return days.join(',') + '@' + interval + '@' + start + '-' + end;
}

function showSavePlanProgress(name, repo, isUpdate) {
  var modal = document.getElementById('savePlanModal');
  if (!modal) return;
  var titleEl = document.getElementById('savePlanModalTitle');
  var msgEl = document.getElementById('savePlanModalMsg');
  var destEl = document.getElementById('savePlanModalDest');
  if (titleEl) titleEl.textContent = isUpdate ? 'Updating plan' : 'Saving plan';
  if (msgEl) msgEl.textContent = (isUpdate ? 'Updating plan "' : 'Saving plan "') + (name || 'default') + '" to destination...';
  if (destEl) destEl.textContent = repo || '';
  modal.classList.add('show');
  modal.setAttribute('aria-hidden', 'false');
}

function hideSavePlanProgress() {
  var modal = document.getElementById('savePlanModal');
  if (!modal) return;
  modal.classList.remove('show');
  modal.setAttribute('aria-hidden', 'true');
}

async function savePlan() {
  var msgEl = document.getElementById('planFormMsg');
  var repo = (document.getElementById('planDest').value || '').trim();
  var name = (document.getElementById('planName').value || 'default').trim();
  var type = document.getElementById('planType').value || 'incremental';
  var keepDays = (document.getElementById('planKeepDays').value || '7').trim();
  var encrypt = document.getElementById('planEncrypt').checked ? '1' : '0';
  var encPw = (document.getElementById('planEncryptPw').value || '').trim();
  var transient = document.getElementById('planTransient').checked ? '1' : '0';
  var schedule = getScheduleString();
  var volume = planVolumes.join(',');

  if (!repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Select a location.</div>'; return false; }
  var srcErr = planBackupSourcesValidationMessage();
  if (srcErr) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(srcErr) + '</div>'; return false; }
  if (encrypt === '1' && encPw.length > 0 && encPw.length < 8) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Encryption password must be at least 8 characters.</div>'; return false; }
  if (encrypt === '1' && !encPw) {
    var hp = await agentIpc('has_repo_encrypt_password', { repo: repo });
    if (!ipcOk(hp) || String(ipcFields(hp).has || '') !== '1') {
      if (msgEl)
        msgEl.innerHTML =
          '<div class="msg-err">Encryption is on: enter the repository password (at least 8 characters) so this agent can store it. Required when creating a new encrypted repository or when no password is stored yet.</div>';
      return false;
    }
  }

  var isUpdate = !!editingPlanName;
  var verb = isUpdate ? 'plan_update' : 'plan_add';
  var fields = { repo: repo, name: name, type: type, keepDays: keepDays, volume: volume, includeTransient: transient };
  if (schedule) fields.scheduleTimeUtc = schedule;
  if (encrypt === '1') { fields.encrypt = '1'; fields.password = encPw; }

  showSavePlanProgress(name, repo, isUpdate);
  var r;
  try {
    r = await agentIpc(verb, fields);
  } finally {
    hideSavePlanProgress();
  }
  if (!r.ok) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>'; return false; }
  editingPlanName = '';
  clearPlanFormDraft();
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Plan saved.</div>';
  showToast('Plan "' + name + '" saved.', 'success');
  return true;
}

async function runPlanFromForm() {
  var repo = (document.getElementById('planDest').value || '').trim();
  var name = (document.getElementById('planName').value || 'default').trim();
  var msgEl = document.getElementById('planFormMsg');
  if (!repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Select a location.</div>'; return; }
  var encPw = (document.getElementById('planEncryptPw').value || '').trim();
  var fields = { repo: repo, name: name };
  if (encPw) fields.password = encPw;
  var r = await agentIpc('plan_run', fields);
  if (!r.ok) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>'; return; }
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Backup started on the agent (saved plan found).</div>';
}

async function loadRemoteScheduler() {
  var el = document.getElementById('remoteSchedulerContent');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading scheduler...</span>';
  var r = await agentIpc('scheduler_status');
  if (!r.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(r.error || 'Failed') + '</div>'; return; }
  var out = r.output || '';
  if (out) {
    el.innerHTML = '<pre style="white-space:pre-wrap;font-size:.8rem;color:var(--text);max-height:300px;overflow:auto">' + escHtml(out) + '</pre>';
  } else {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">No scheduler data.</span>';
  }
}

async function pauseRemoteBackup() {
  var r = await agentIpc('backup_pause');
  var el = document.getElementById('backupMsg');
  if (!el) return;
  el.innerHTML = r.ok ? '<div class="msg-ok">Pause requested.</div>' : '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>';
}

async function resumeRemoteBackup() {
  var r = await agentIpc('backup_resume');
  var el = document.getElementById('backupMsg');
  if (!el) return;
  el.innerHTML = r.ok ? '<div class="msg-ok">Resume requested.</div>' : '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>';
}

async function cancelRemoteBackup() {
  if (!confirm('Cancel the running backup on this agent?')) return;
  var r = await agentIpc('backup_cancel');
  var el = document.getElementById('backupMsg');
  if (!el) return;
  el.innerHTML = r.ok ? '<div class="msg-ok">Cancel requested.</div>' : '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>';
}

// ---------------------------------------------------------------------------
// Remote filesystem browser (agent IPC browse_filesystem over WS; canonical + rate-limited on agent)
// ---------------------------------------------------------------------------
var remoteFsTargetInputId = '';
var remoteFsPickMode = 'any';
var remoteFsCurrentPath = '';
var remoteFsSelected = null;
var remoteFsLoading = false;
var remoteFsTableDelegated = false;
var remoteFsEscapeHandler = null;
/** When set, Apply uses this instead of writing to an input (see openRemoteFsBrowser opts.onApply). */
var remoteFsApplyHook = null;
/** Optional element ids for UNC SMB creds (e.g. Add Location form); sent as unc_user / unc_password on browse IPC. */
var remoteFsUncUserId = '';
var remoteFsUncPassId = '';

function joinAgentFsPath(base, name) {
  var b = String(base || '').trim().replace(/\//g, '\\');
  var n = String(name || '').trim().replace(/^\\+/, '');
  if (!b) return n;
  if (b.slice(-1) !== '\\') b += '\\';
  return b + n;
}

function agentFsBaseName(p) {
  var s = String(p || '').replace(/\//g, '\\').replace(/\\+$/, '');
  if (!s) return '';
  var idx = s.lastIndexOf('\\');
  if (idx < 0) return s;
  return s.substring(idx + 1);
}

function parentAgentFsPath(p) {
  var s = String(p || '').replace(/\//g, '\\').replace(/\\+$/, '');
  if (!s) return '';
  if (/^[A-Za-z]:$/i.test(s)) return '';
  if (s.startsWith('\\\\')) {
    var tail = s.slice(2);
    var parts = tail.split('\\').filter(Boolean);
    if (parts.length <= 2) return s;
    return '\\\\' + parts[0] + '\\' + parts.slice(1, -1).join('\\');
  }
  var idx = s.lastIndexOf('\\');
  if (idx < 0) return '';
  if (idx === 2 && s[1] === ':') return s.substring(0, 3);
  return s.substring(0, idx) || '';
}

/** Path under repo root for browse_repo, or null if fullPath is not under repoRoot (case-insensitive). */
function repoSubpathFromAgentFullPath(repoRoot, fullPath) {
  var r = String(repoRoot || '').trim().replace(/\\/g, '/').replace(/\/+$/, '');
  var f = String(fullPath || '').trim().replace(/\\/g, '/').replace(/\/+$/, '');
  if (!r || !f) return null;
  var rl = r.toLowerCase();
  var fl = f.toLowerCase();
  if (fl === rl) return '';
  if (!fl.startsWith(rl + '/')) return null;
  return f.substring(r.length + 1);
}

function remoteFsIpcBrowseFields() {
  var f = { path: remoteFsCurrentPath };
  var uEl = remoteFsUncUserId ? document.getElementById(remoteFsUncUserId) : null;
  var pEl = remoteFsUncPassId ? document.getElementById(remoteFsUncPassId) : null;
  var u = uEl ? String(uEl.value || '').trim() : '';
  var pw = pEl ? String(pEl.value || '') : '';
  if (u) {
    f.unc_user = u;
    recoverSessionUncUser = u;
  }
  if (pw) {
    f.unc_password = pw;
    recoverSessionUncPass = pw;
  }
  return f;
}

function openRemoteRepoSubpathBrowser() {
  var repo = recoverEffectiveRepo();
  if (!repo) {
    recoverBrowsePickRepository();
    return;
  }
  var subEl = document.getElementById('repoBrowsePath');
  var sub = subEl ? String(subEl.value || '').trim().replace(/\//g, '\\') : '';
  var seed = sub ? joinAgentFsPath(repo, sub) : repo;
  if (/^[A-Za-z]:$/i.test(seed)) seed += '\\';
  openRemoteFsBrowser('', {
    pick: 'folder',
    seedPath: seed,
    onApply: function (fullPath, isDir) {
      if (!isDir) return;
      var rel = repoSubpathFromAgentFullPath(repo, fullPath);
      if (rel == null) {
        showToast('Pick a folder inside the agent default backup repository, or fix the registered repo path.', 'error');
        return;
      }
      var inp = document.getElementById('repoBrowsePath');
      if (inp) inp.value = rel.replace(/\//g, '\\');
      browseRepo();
      showToast('Repository subpath updated.', 'success');
    }
  });
}

function openRemoteFsBrowser(inputId, opts) {
  opts = opts || {};
  if (!ensureMachineContext()) { showToast('Select a machine first.', 'error'); return; }
  remoteFsTargetInputId = inputId || '';
  remoteFsPickMode = opts.pick || 'any';
  remoteFsApplyHook = typeof opts.onApply === 'function' ? opts.onApply : null;
  if (opts.uncUserInputId) {
    remoteFsUncUserId = String(opts.uncUserInputId);
    remoteFsUncPassId = opts.uncPassInputId ? String(opts.uncPassInputId) : '';
  } else {
    remoteFsUncUserId = 'remoteFsUncUser';
    remoteFsUncPassId = 'remoteFsUncPass';
  }
  var titleEl = document.getElementById('remoteFsModalTitle');
  if (titleEl) titleEl.textContent = opts.modalTitle || 'Browse agent computer';
  var inp = inputId ? document.getElementById(inputId) : null;
  var seedFromOpt = opts.seedPath != null ? String(opts.seedPath).trim() : '';
  var seed = seedFromOpt || ((inp && String(inp.value || '').trim()) || '');
  if (seed) {
    remoteFsCurrentPath = normalizeRecoverRepoPath(seed) || seed.replace(/\//g, '\\');
  } else {
    remoteFsCurrentPath = '';
  }
  if (/^[A-Za-z]:$/i.test(remoteFsCurrentPath)) remoteFsCurrentPath += '\\';
  var modal = document.getElementById('remoteFsModal');
  if (modal) {
    modal.style.display = 'flex';
    modal.setAttribute('aria-hidden', 'false');
  }
  var pi = document.getElementById('remoteFsPathInput');
  if (pi) pi.value = remoteFsCurrentPath;
  remoteFsSelected = null;
  remoteFsUpdateApplyButtons();
  var msgEl = document.getElementById('remoteFsMsg');
  if (msgEl) msgEl.innerHTML = '';
  remoteFsEnsureTableDelegate();
  remoteFsRefresh();
  if (remoteFsEscapeHandler) document.removeEventListener('keydown', remoteFsEscapeHandler);
  remoteFsEscapeHandler = function (ev) {
    if (ev.key === 'Escape') {
      ev.preventDefault();
      closeRemoteFsModal();
    }
  };
  document.addEventListener('keydown', remoteFsEscapeHandler);
}

function closeRemoteFsModal() {
  if (remoteFsEscapeHandler) {
    document.removeEventListener('keydown', remoteFsEscapeHandler);
    remoteFsEscapeHandler = null;
  }
  var modal = document.getElementById('remoteFsModal');
  if (modal) {
    modal.style.display = 'none';
    modal.setAttribute('aria-hidden', 'true');
  }
  var titleEl = document.getElementById('remoteFsModalTitle');
  if (titleEl) titleEl.textContent = 'Browse agent computer';
  var uncPass = document.getElementById('remoteFsUncPass');
  if (uncPass) uncPass.value = '';
  var uncDetails = document.getElementById('remoteFsUncDetails');
  if (uncDetails) uncDetails.open = false;
  remoteFsTargetInputId = '';
  remoteFsSelected = null;
  remoteFsApplyHook = null;
  remoteFsUncUserId = '';
  remoteFsUncPassId = '';
}

function remoteFsUpdateApplyButtons() {
  var bf = document.getElementById('remoteFsApplyFileBtn');
  var folderBtn = document.getElementById('remoteFsApplyFolderBtn');
  if (folderBtn) folderBtn.style.display = remoteFsPickMode === 'file' ? 'none' : '';
  if (!bf) return;
  var show = remoteFsPickMode !== 'folder' && remoteFsSelected && remoteFsSelected.type === 'file' && (remoteFsPickMode === 'any' || remoteFsPickMode === 'file');
  bf.style.display = show ? '' : 'none';
}

function remoteFsGoUp() {
  remoteFsCurrentPath = parentAgentFsPath(remoteFsCurrentPath);
  var pi = document.getElementById('remoteFsPathInput');
  if (pi) pi.value = remoteFsCurrentPath;
  remoteFsSelected = null;
  remoteFsUpdateApplyButtons();
  remoteFsRefresh();
}

function remoteFsGoOpen() {
  var pi = document.getElementById('remoteFsPathInput');
  remoteFsCurrentPath = (pi && String(pi.value || '').trim()) || '';
  if (/^[A-Za-z]:$/i.test(remoteFsCurrentPath)) remoteFsCurrentPath += '\\';
  remoteFsSelected = null;
  remoteFsUpdateApplyButtons();
  remoteFsRefresh();
}

async function remoteFsCreateFolderHere() {
  if (remoteFsLoading) return;
  var pi = document.getElementById('remoteFsPathInput');
  remoteFsCurrentPath = (pi && String(pi.value || '').trim()) || '';
  if (/^[A-Za-z]:$/i.test(remoteFsCurrentPath)) remoteFsCurrentPath += '\\';
  if (pi) pi.value = remoteFsCurrentPath;
  if (!String(remoteFsCurrentPath || '').replace(/\\/g, '').trim()) {
    showToast('Open a folder first (not This PC).', 'info');
    return;
  }
  var name = window.prompt('New folder name (created on the agent in the current path):', '');
  if (name == null) return;
  name = String(name).trim();
  if (!name) {
    showToast('Folder name is empty.', 'info');
    return;
  }
  if (name.length > 200) {
    showToast('Folder name is too long (max 200 characters).', 'error');
    return;
  }
  if (/[\\\/:\*\?"<>\|]/.test(name) || name === '.' || name === '..') {
    showToast('Invalid folder name.', 'error');
    return;
  }
  var msgEl = document.getElementById('remoteFsMsg');
  remoteFsLoading = true;
  if (msgEl) msgEl.innerHTML = '<span class="detail" style="color:var(--muted)">Creating folder…</span>';
  var f = remoteFsIpcBrowseFields();
  f.name = name;
  var r = await agentIpc('create_directory', f);
  remoteFsLoading = false;
  if (msgEl) msgEl.innerHTML = '';
  if (!ipcOk(r)) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>';
    return;
  }
  showToast('Folder created.', 'success');
  remoteFsRefresh();
}

async function remoteFsRefresh() {
  var msgEl = document.getElementById('remoteFsMsg');
  var wrap = document.getElementById('remoteFsTableWrap');
  if (remoteFsLoading) return;
  var pi = document.getElementById('remoteFsPathInput');
  remoteFsCurrentPath = (pi && String(pi.value || '').trim()) || '';
  if (/^[A-Za-z]:$/i.test(remoteFsCurrentPath)) remoteFsCurrentPath += '\\';
  if (pi) pi.value = remoteFsCurrentPath;
  remoteFsLoading = true;
  if (wrap) wrap.innerHTML = '<span class="detail" style="color:var(--muted)">Loading...</span>';
  if (msgEl) msgEl.innerHTML = '';
  var r = await agentIpc('browse_filesystem', remoteFsIpcBrowseFields());
  remoteFsLoading = false;
  if (!ipcOk(r)) {
    if (wrap) wrap.innerHTML = '';
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>';
    return;
  }
  var resolved = ipcFields(r).resolvedPath;
  if (typeof resolved === 'string' && resolved.length) {
    remoteFsCurrentPath = resolved.replace(/\//g, '\\');
    if (/^[A-Za-z]:$/i.test(remoteFsCurrentPath)) remoteFsCurrentPath += '\\';
    if (pi) pi.value = remoteFsCurrentPath;
  }
  var items = ipcDataArray(r);
  remoteFsRenderTable(items);
}

function remoteFsRenderBstSearchResults(items) {
  var wrap = document.getElementById('remoteFsTableWrap');
  if (!wrap) return;
  if (!items.length) {
    wrap.innerHTML = '<span class="detail" style="color:var(--muted)">No bsafe.bst / bsafe.bse found under this folder.</span>';
    return;
  }
  items.sort(function (a, b) {
    return String(a.path || '').localeCompare(String(b.path || ''), undefined, { sensitivity: 'base' });
  });
  var h = '<table class="recover-file-table remote-fs-table"><thead><tr><th>File</th><th>Path</th><th>Size</th><th>Modified</th></tr></thead><tbody>';
  for (var i = 0; i < items.length; i++) {
    var it = items[i] || {};
    var full = String(it.path || '').replace(/\//g, '\\');
    if (!full) continue;
    var name = it.name || agentFsBaseName(full) || 'bsafe.bst';
    var fe = encodeURIComponent(full);
    var ne = encodeURIComponent(name);
    h += '<tr class="remote-fs-row" data-full="' + fe + '" data-name="' + ne + '" data-type="file">';
    h += '<td>&#128196; ' + escHtml(name) + '</td>';
    h += '<td style="word-break:break-all">' + escHtml(full) + '</td>';
    h += '<td>' + escHtml(fmtSize(it.size || 0)) + '</td>';
    h += '<td>' + escHtml(it.lastModified || '') + '</td></tr>';
  }
  h += '</tbody></table>';
  wrap.innerHTML = h;
}

async function remoteFsFindBst() {
  var msgEl = document.getElementById('remoteFsMsg');
  var wrap = document.getElementById('remoteFsTableWrap');
  if (remoteFsLoading) return;
  var pi = document.getElementById('remoteFsPathInput');
  var rawPath = pi && String(pi.value || '').trim();
  if (!rawPath) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">Open a drive or folder first (use This PC, then double-click a drive).</div>';
    showToast('Choose a drive or folder before Find bsafe.bst.', 'info');
    return;
  }
  remoteFsCurrentPath = rawPath;
  if (/^[A-Za-z]:$/i.test(remoteFsCurrentPath)) remoteFsCurrentPath += '\\';
  if (pi) pi.value = remoteFsCurrentPath;
  remoteFsSelected = null;
  remoteFsUpdateApplyButtons();
  remoteFsLoading = true;
  if (wrap) wrap.innerHTML = '<span class="detail" style="color:var(--muted)">Searching for bsafe.bst / bsafe.bse...</span>';
  if (msgEl) msgEl.innerHTML = '';
  var fb = remoteFsIpcBrowseFields();
  fb.maxDepth = '8';
  fb.maxResults = '200';
  var r = await agentIpc('find_bsafe_bst', fb);
  remoteFsLoading = false;
  if (!ipcOk(r)) {
    if (wrap) wrap.innerHTML = '';
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>';
    return;
  }
  var resolved = ipcFields(r).resolvedPath;
  if (typeof resolved === 'string' && resolved.length) {
    remoteFsCurrentPath = resolved.replace(/\//g, '\\');
    if (/^[A-Za-z]:$/i.test(remoteFsCurrentPath)) remoteFsCurrentPath += '\\';
    if (pi) pi.value = remoteFsCurrentPath;
  }
  var items = ipcDataArray(r);
  remoteFsRenderBstSearchResults(items);
  var underLabel = remoteFsCurrentPath || 'This PC';
  if (msgEl) msgEl.innerHTML = '<span class="detail" style="color:var(--muted)">' + items.length + ' match(es) for bsafe.bst / bsafe.bse under ' + escHtml(underLabel) + '.</span>';
}

function remoteFsRenderTable(items) {
  var wrap = document.getElementById('remoteFsTableWrap');
  if (!wrap) return;
  if (!items.length) {
    var emptyMsg = !String(remoteFsCurrentPath || '').trim()
      ? 'No drives reported by the agent (or listing failed). Check the agent service and try Refresh.'
      : 'Empty folder or nothing returned.';
    wrap.innerHTML = '<span class="detail" style="color:var(--muted)">' + emptyMsg + '</span>';
    return;
  }
  items.sort(function (a, b) {
    var da = a.type === 'dir' ? 0 : 1;
    var db = b.type === 'dir' ? 0 : 1;
    if (da !== db) return da - db;
    return String(a.name || '').localeCompare(String(b.name || ''), undefined, { sensitivity: 'base' });
  });
  var h = '<table class="recover-file-table remote-fs-table"><thead><tr><th>Name</th><th>Type</th><th>Size</th><th>Modified</th></tr></thead><tbody>';
  for (var i = 0; i < items.length; i++) {
    var it = items[i];
    if (!it) continue;
    var nmRaw = it.name != null ? String(it.name) : '';
    if (!nmRaw.trim()) continue;
    var typ = it.type === 'dir' ? 'dir' : 'file';
    var full = joinAgentFsPath(remoteFsCurrentPath, nmRaw);
    var fe = encodeURIComponent(full);
    var ne = encodeURIComponent(nmRaw);
    var te = escAttr(typ);
    h += '<tr class="remote-fs-row" data-full="' + fe + '" data-name="' + ne + '" data-type="' + te + '">';
    h += '<td>' + (typ === 'dir' ? '&#128193; ' : '&#128196; ') + escHtml(nmRaw) + '</td>';
    h += '<td>' + escHtml(typ) + '</td>';
    h += '<td>' + (typ === 'dir' ? '\u2014' : escHtml(fmtSize(it.size || 0))) + '</td>';
    h += '<td>' + escHtml(it.lastModified || '') + '</td></tr>';
  }
  h += '</tbody></table>';
  wrap.innerHTML = h;
}

function remoteFsEnsureTableDelegate() {
  var wrap = document.getElementById('remoteFsTableWrap');
  if (!wrap || remoteFsTableDelegated) return;
  remoteFsTableDelegated = true;
  wrap.addEventListener('click', function (ev) {
    var tr = ev.target.closest('tr.remote-fs-row');
    if (!tr) return;
    var typ = tr.getAttribute('data-type') || 'file';
    var full = safeDecodeUri(tr.getAttribute('data-full') || '');
    var name = safeDecodeUri(tr.getAttribute('data-name') || '');
    Array.prototype.forEach.call(wrap.querySelectorAll('tr.remote-fs-row'), function (x) { x.classList.remove('recover-row-selected'); });
    tr.classList.add('recover-row-selected');
    remoteFsSelected = { type: typ, name: name, fullPath: full };
    remoteFsUpdateApplyButtons();
  });
  wrap.addEventListener('dblclick', function (ev) {
    var tr = ev.target.closest('tr.remote-fs-row');
    if (!tr) return;
    if ((tr.getAttribute('data-type') || '') !== 'dir') return;
    var full = safeDecodeUri(tr.getAttribute('data-full') || '');
    remoteFsCurrentPath = full;
    var pi = document.getElementById('remoteFsPathInput');
    if (pi) pi.value = remoteFsCurrentPath;
    remoteFsSelected = null;
    remoteFsUpdateApplyButtons();
    remoteFsRefresh();
  });
}

function remoteFsApplyCurrentFolder() {
  if (!String(remoteFsCurrentPath || '').replace(/\\/g, '').trim()) {
    showToast('Open a drive or folder first (double-click a drive from This PC).', 'info');
    return;
  }
  if (typeof remoteFsApplyHook === 'function') {
    remoteFsApplyHook(remoteFsCurrentPath, true);
    closeRemoteFsModal();
    return;
  }
  if (!remoteFsTargetInputId) {
    closeRemoteFsModal();
    return;
  }
  var inp = document.getElementById(remoteFsTargetInputId);
  if (inp) inp.value = remoteFsCurrentPath;
  closeRemoteFsModal();
  showToast('Folder path applied.', 'success');
}

function remoteFsApplySelected() {
  if (typeof remoteFsApplyHook === 'function') {
    if (!remoteFsSelected) return;
    remoteFsApplyHook(remoteFsSelected.fullPath, false);
    closeRemoteFsModal();
    return;
  }
  if (!remoteFsTargetInputId || !remoteFsSelected) return;
  var inp = document.getElementById(remoteFsTargetInputId);
  if (inp) inp.value = remoteFsSelected.fullPath;
  closeRemoteFsModal();
  showToast('Path applied.', 'success');
}

// ---------------------------------------------------------------------------
// Remote operations: Recover tab (Configurator-style: snapshots + catalog browser)
// ---------------------------------------------------------------------------
function parseSnapshotList(text) {
  var rows = [];
  var lines = String(text || '').split(/\r?\n/);
  for (var i = 0; i < lines.length; i++) {
    var line = lines[i].replace(/\r$/, '');
    if (!line.trim()) continue;
    var p = line.split('\t');
    if (p[0] === 'ENTRY' && p.length >= 8) {
      rows.push({
        kind: 'volume',
        filename: p[1],
        ts: p[2],
        machine: p[3],
        volume: p[4],
        mode: p[5],
        fs: p[6],
        sizeBytes: p[7],
        backupBytes: p.length > 8 ? p[8] : '0'
      });
    } else if (p[0] === 'DISK' && p.length >= 7) {
      rows.push({
        kind: 'disk',
        filename: p[1],
        ts: p[2],
        machine: p[3],
        volCount: p[4],
        sizeBytes: p[5],
        volumes: p[6],
        backupBytes: p.length > 7 ? p[7] : '0'
      });
    }
  }
  rows.sort(function (a, b) { return (b.ts || '').localeCompare(a.ts || ''); });
  return rows;
}

function manifestParentPath(catPath) {
  var s = String(catPath || '\\').replace(/[/\\]+$/, '');
  if (!s || s === '\\' || s === '/') return '\\';
  s = s.replace(/\//g, '\\');
  var idx = s.lastIndexOf('\\');
  if (idx <= 0) return '\\';
  return s.substring(0, idx) || '\\';
}

function syncManifestPathUi() {
  var disp = document.getElementById('manifestPathDisplay');
  var up = document.getElementById('manifestUpBtn');
  var p = recoverManifestBrowsePath || '\\';
  if (disp) disp.value = (recoverSelectedManifest && recoverSelectedSnapshotKind === 'volume') ? p : '';
  if (up) {
    up.disabled = !recoverSelectedManifest || recoverSelectedSnapshotKind !== 'volume' || p === '\\';
  }
}

function selectRecoverSnapshot(filename, kind) {
  recoverSelectedManifest = filename || '';
  recoverSelectedSnapshotKind = kind === 'disk' ? 'disk' : 'volume';
  recoverManifestBrowsePath = '\\';
  recoverBrowseSelected = null;
  recoverManifestLastItems = [];
  recoverDiskVolumes = [];
  recoverFlowStep = 'browse';
  var hint = document.getElementById('recoverSnapHint');
  if (hint) {
    hint.textContent = recoverSelectedManifest
      ? ('Selected snapshot: ' + recoverSelectedManifest + (recoverSelectedSnapshotKind === 'disk' ? ' (disk image)' : ''))
      : '';
  }
  recoverUpdateFlowUi();
  syncManifestPathUi();
  refreshManifestBrowse();
  if (recoverSelectedSnapshotKind === 'disk' && recoverSelectedManifest) {
    loadRecoverBdmDiskVolumes(recoverSelectedManifest);
  } else {
    renderDiskVolumesPicker([]);
  }
}

async function loadRecoverBdmDiskVolumes(bdmFilename) {
  var el = document.getElementById('diskVolumesContent');
  if (!el) return;
  el.innerHTML = recoverLoadingHtml('Loading disk volumes from snapshot...');
  var repo = recoverEffectiveRepo();
  if (!repo) { el.innerHTML = '<div class="msg-err">No repository path.</div>'; return; }
  var fields = { repo: repo, bdm: bdmFilename };
  recoverApplyDestCreds(fields);
  var r = await agentIpc('list_disk_volumes', fields);
  if (!ipcOk(r)) { el.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>'; return; }
  var vols = [];
  var lines = String(r.output || '').split(/\r?\n/);
  for (var i = 0; i < lines.length; i++) {
    var p = lines[i].split('\t');
    if (p[0] === 'VOL' && p.length >= 6) {
      var role = '';
      var startIdx = 4, lenIdx = 5, backupIdx = 6;
      if (p.length >= 8) {
        role = p[4];
        startIdx = 5;
        lenIdx = 6;
        backupIdx = 7;
      }
      vols.push({
        bsm: p[1],
        label: p[2],
        fs: p[3],
        role: role,
        startBytes: p[startIdx],
        lengthBytes: p[lenIdx],
        backupBytes: p.length > backupIdx ? p[backupIdx] : '0'
      });
    }
  }
  recoverDiskVolumes = vols;
  renderDiskVolumesPicker(vols);
}

function renderDiskVolumesPicker(vols) {
  var el = document.getElementById('diskVolumesContent');
  var panel = document.getElementById('diskVolumesPanel');
  if (!el) return;
  if (!vols || !vols.length) { el.innerHTML = ''; if (panel) panel.style.display = 'none'; return; }
  if (panel) panel.style.display = '';
  var h = '<table class="recover-snapshot-table"><thead><tr><th>Volume</th><th>Role</th><th>Filesystem</th><th>Source size</th><th>Backup size</th><th>Manifest</th></tr></thead><tbody>';
  for (var i = 0; i < vols.length; i++) {
    var v = vols[i];
    var sizeStr = fmtSizeBytes(v.lengthBytes || '0');
    var bb = parseInt(String(v.backupBytes || '0'), 10);
    var backupStr = (!isNaN(bb) && bb > 0) ? fmtSizeBytes(bb) : '\u2014';
    h += '<tr class="recover-snap-row" data-bsm="' + escAttr(v.bsm) + '" onclick="selectDiskVolumeBsm(this)">';
    h += '<td style="font-weight:600">' + escHtml(v.label || 'Unknown') + '</td>';
    h += '<td>' + escHtml(v.role || '') + '</td>';
    h += '<td>' + escHtml(v.fs || '') + '</td>';
    h += '<td>' + escHtml(sizeStr) + '</td>';
    h += '<td>' + escHtml(backupStr) + '</td>';
    h += '<td class="detail">' + escHtml(v.bsm) + '</td>';
    h += '</tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

function selectDiskVolumeBsm(tr) {
  if (!tr) return;
  var bsm = tr.getAttribute('data-bsm') || '';
  var rows = tr.parentElement.querySelectorAll('.recover-snap-row');
  for (var i = 0; i < rows.length; i++) rows[i].classList.remove('recover-row-selected');
  tr.classList.add('recover-row-selected');
  recoverSelectedManifest = bsm;
  recoverSelectedSnapshotKind = 'volume';
  recoverManifestBrowsePath = '\\';
  recoverBrowseSelected = null;
  recoverManifestLastItems = [];
  recoverFlowStep = 'browse';
  var hint = document.getElementById('recoverSnapHint');
  if (hint) hint.textContent = 'Selected volume from disk: ' + bsm;
  recoverUpdateFlowUi();
  syncManifestPathUi();
  refreshManifestBrowse();
}

function selectRecoverSnapshotEl(tr) {
  if (!tr) return;
  var fn = tr.getAttribute('data-filename') || '';
  var kind = tr.getAttribute('data-kind') || 'volume';
  var rows = document.querySelectorAll('.recover-snap-row');
  for (var i = 0; i < rows.length; i++) rows[i].classList.remove('recover-row-selected');
  tr.classList.add('recover-row-selected');
  selectRecoverSnapshot(fn, kind);
}

function manifestBrowseUp() {
  recoverManifestBrowsePath = manifestParentPath(recoverManifestBrowsePath);
  syncManifestPathUi();
  refreshManifestBrowse();
}

function ensureManifestBrowseDelegate() {
  var wrap = document.getElementById('manifestBrowseContent');
  if (!wrap || recoverManifestBrowseDelegated) return;
  recoverManifestBrowseDelegated = true;
  wrap.addEventListener('click', function (ev) {
    var tr = ev.target.closest('tr[data-path]');
    if (!tr || !tr.getAttribute('data-path')) return;
    var path = decodeURIComponent(tr.getAttribute('data-path'));
    var type = tr.getAttribute('data-type') || 'file';
    var name = decodeURIComponent(tr.getAttribute('data-name') || '');
    recoverBrowseSelected = { path: path, type: type, name: name };
    Array.prototype.forEach.call(wrap.querySelectorAll('tr.recover-manifest-row'), function (x) { x.classList.remove('recover-row-selected'); });
    tr.classList.add('recover-row-selected');
  });
  wrap.addEventListener('dblclick', function (ev) {
    var tr = ev.target.closest('tr[data-path]');
    if (!tr) return;
    var type = tr.getAttribute('data-type') || 'file';
    if (type !== 'dir') return;
    var path = decodeURIComponent(tr.getAttribute('data-path') || '');
    recoverManifestBrowsePath = path;
    recoverBrowseSelected = null;
    syncManifestPathUi();
    refreshManifestBrowse();
  });
}

async function refreshManifestBrowse() {
  var el = document.getElementById('manifestBrowseContent');
  var msgEl = document.getElementById('manifestBrowseMsg');
  if (msgEl) msgEl.innerHTML = '';
  if (!recoverSelectedManifest || recoverSelectedSnapshotKind !== 'volume') {
    if (el) {
      if (recoverSelectedSnapshotKind === 'disk') {
        el.innerHTML = '<div class="recover-hint">Disk images (.bdm) do not open a file catalog here. Queue <strong>Restore</strong> with this manifest name, or use the Configurator on the agent for volume pickers inside a disk backup.</div>';
      } else if (!recoverSelectedManifest) {
        el.innerHTML = '<div class="recover-hint">Select a volume snapshot row above to load the file list.</div>';
      } else {
        el.innerHTML = '';
      }
    }
    syncManifestPathUi();
    return;
  }
  if (recoverRepoMeta.encrypted && !recoverRepoMeta.unlockOk && !recoverCryptoSupplied()) {
    if (el) {
      el.innerHTML = '<div class="recover-hint">This repository is encrypted. Use <strong>Unlock &amp; continue</strong> in the panel above (repo password or recovery escrow), then click the snapshot again.</div>';
    }
    syncManifestPathUi();
    return;
  }
  if (!el) return;
  el.innerHTML = recoverLoadingHtml('Loading file list from snapshot...');
  var repo = recoverEffectiveRepo();
  if (!repo) {
    el.innerHTML = '<div class="msg-err">No repository path yet. Use <strong>Browse repository</strong>, or wait for a heartbeat that includes the repo path.</div>';
    return;
  }
  var destSel = document.getElementById('recoverBrowseDestSelect');
  var dest = destSel ? (destSel.value || '').trim() : '';
  var fields = { repo: repo, manifest: recoverSelectedManifest, path: recoverManifestBrowsePath || '\\' };
  if (dest) fields.destination = dest;
  recoverApplyDestCreds(fields);
  var r = await agentIpc('browse_manifest', fields);
  if (!ipcOk(r)) {
    el.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>';
    return;
  }
  recoverManifestLastItems = ipcDataArray(r);
  renderManifestBrowseTable();
  syncManifestPathUi();
}

function renderManifestBrowseTable() {
  var wrap = document.getElementById('manifestBrowseContent');
  if (!wrap) return;
  var filtEl = document.getElementById('manifestFilterBox');
  var filt = (filtEl && filtEl.value || '').trim().toLowerCase();
  var items = recoverManifestLastItems || [];
  var filtered = filt ? items.filter(function (x) { return String(x.name || '').toLowerCase().indexOf(filt) >= 0; }) : items;
  if (!filtered.length) {
    wrap.innerHTML = '<span class="detail" style="color:var(--muted)">' + (items.length ? 'Nothing matches the filter.' : 'This folder is empty.') + '</span>';
    return;
  }
  var h = '<table class="recover-file-table"><thead><tr><th>Name</th><th>Size</th><th>Date modified</th></tr></thead><tbody>';
  for (var i = 0; i < filtered.length; i++) {
    var it = filtered[i];
    var typ = it.type === 'dir' ? 'dir' : 'file';
    var pe = encodeURIComponent(it.path || '');
    var ne = encodeURIComponent(it.name || '');
    var sel = recoverBrowseSelected && recoverBrowseSelected.path === it.path ? ' recover-row-selected' : '';
    h += '<tr class="recover-manifest-row' + sel + '" data-path="' + pe + '" data-type="' + escAttr(typ) + '" data-name="' + ne + '">';
    h += '<td>' + (typ === 'dir' ? '&#128193; ' : '&#128196; ') + escHtml(it.name) + '</td>';
    h += '<td>' + (typ === 'dir' ? '\u2014' : escHtml(fmtSize(it.size || 0))) + '</td>';
    h += '<td>' + escHtml(it.lastModified || '') + '</td>';
    h += '</tr>';
  }
  h += '</tbody></table>';
  wrap.innerHTML = h;
}

function fillRestoreFromBrowser() {
  if (!recoverSelectedManifest) {
    showToast('Select a snapshot in the list first.', 'error');
    return;
  }
  var el = document.getElementById('restoreManifest');
  if (el) el.value = recoverSelectedManifest;
  showToast('Manifest filled for Restore.', 'success');
}

async function extractSelectedOnAgent() {
  var msgEl = document.getElementById('manifestBrowseMsg');
  if (!recoverBrowseSelected || recoverBrowseSelected.type !== 'file') {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">Select a file in the browser (single click), then extract. Folders open on double-click.</div>';
    return;
  }
  var repo = recoverEffectiveRepo();
  if (!repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">No repository path yet. Use <strong>Browse repository</strong> first.</div>'; return; }
  var outInp = document.getElementById('recoverExtractOutPath');
  var outPath = (outInp && String(outInp.value || '').trim()) || '';
  if (!outPath) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">Enter <strong>Extract to (on agent)</strong> (full path on the agent PC, e.g. C:\\\\Temp\\\\file.ext).</div>';
    return;
  }
  var password = recoverEffectiveEncryptionPw();
  var destSel = document.getElementById('recoverBrowseDestSelect');
  var dest = destSel ? (destSel.value || '').trim() : '';
  var args = '--repo "' + repo.replace(/"/g, '\\"') + '" --manifest "' + String(recoverSelectedManifest).replace(/"/g, '\\"') + '" --path "' + String(recoverBrowseSelected.path).replace(/"/g, '\\"') + '" --out "' + String(outPath).replace(/"/g, '\\"') + '"';
  if (dest) args += ' --destination "' + dest.replace(/"/g, '\\"') + '"';
  if (password) args += ' --password "' + password.replace(/"/g, '\\"') + '"';
  await queueRemoteCommand('get', args, 'manifestBrowseMsg');
}

function repoJoinSubpath(base, name) {
  var b = (base || '').replace(/\\/g, '/').replace(/\/+$/, '');
  var n = String(name || '').replace(/^\/+/, '');
  if (!b) return n;
  return b + '/' + n;
}

async function browseRepo() {
  var el = document.getElementById('repoBrowseContent');
  var upBtn = document.getElementById('repoBrowseUpBtn');
  if (!el) return;
  el.innerHTML = recoverLoadingHtml('Listing repository folder...');
  var repo = recoverEffectiveRepo();
  var subpath = (document.getElementById('repoBrowsePath').value || '').trim().replace(/\\/g, '/');
  if (!repo) { el.innerHTML = '<div class="msg-err">No repository path yet. Use <strong>Browse repository</strong> first.</div>'; if (upBtn) upBtn.disabled = !subpath; return; }
  var browseFields = { repo: repo, path: subpath };
  recoverApplyDestCreds(browseFields);
  var r = await agentIpc('browse_repo', browseFields);
  if (!ipcOk(r)) { el.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>'; if (upBtn) upBtn.disabled = !subpath; return; }
  var items = ipcDataArray(r);
  if (upBtn) upBtn.disabled = !subpath;
  if (!Array.isArray(items) || !items.length) {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">Empty folder.</span>';
    return;
  }
  var h = '<table class="recover-file-table"><thead><tr><th>Name</th><th>Type</th><th>Size</th><th>Modified</th></tr></thead><tbody>';
  for (var i = 0; i < items.length; i++) {
    var it = items[i];
    var nextPath = it.type === 'dir' ? repoJoinSubpath(subpath, it.name) : '';
    var nameClick = it.type === 'dir'
      ? ' class="recover-cd" data-subpath="' + escAttr(nextPath) + '"'
      : '';
    h += '<tr><td' + nameClick + '>' + (it.type === 'dir' ? '&#128193; ' : '&#128196; ') + escHtml(it.name) + '</td>';
    h += '<td>' + escHtml(it.type) + '</td>';
    h += '<td>' + (it.type === 'file' ? escHtml(fmtSize(it.size)) : '\u2014') + '</td>';
    h += '<td>' + escHtml(fmtTs(it.lastModified)) + '</td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
  Array.prototype.forEach.call(el.querySelectorAll('.recover-cd'), function (cell) {
    cell.style.cursor = 'pointer';
    cell.onclick = function () {
      var sp = cell.getAttribute('data-subpath') || '';
      var inp = document.getElementById('repoBrowsePath');
      if (inp) inp.value = sp.replace(/\//g, '\\');
      browseRepo();
    };
  });
}

function repoNavTo(path) {
  var el = document.getElementById('repoBrowsePath');
  if (el) el.value = path;
  browseRepo();
}

function repoBrowseUp() {
  var el = document.getElementById('repoBrowsePath');
  if (!el) return;
  var p = (el.value || '').trim().replace(/\\/g, '/').replace(/\/+$/, '');
  if (!p) return;
  var parts = p.split('/');
  parts.pop();
  el.value = parts.join('\\');
  browseRepo();
}

function recoverSnapshotsLoadingHtml() {
  return recoverLoadingHtml('Collecting snapshot list from the repository...');
}

async function loadRemoteSnapshots() {
  var el = document.getElementById('remoteSnapshotsContent');
  if (!el) return;
  var gen = ++recoverSnapshotsLoadGen;
  el.innerHTML = recoverSnapshotsLoadingHtml();
  var repo = recoverEffectiveRepo();
  if (!repo) {
    if (gen !== recoverSnapshotsLoadGen) return;
    el.innerHTML = '<div class="msg-err">No repository path yet. Click <strong>Browse repository</strong> and select the folder that contains <code>bsafe.bst</code> or <code>bsafe.bse</code> (or pick either file), or wait for a heartbeat that includes the repo path. For UNC shares, use <strong>SMB sign-in</strong> in the browse dialog.</div>';
    return;
  }
  var snapFields = { repo: repo };
  recoverApplyDestCreds(snapFields);
  var r = await agentIpc('list_snapshots', snapFields);
  if (gen !== recoverSnapshotsLoadGen) return;
  if (!ipcOk(r)) { el.innerHTML = '<div class="msg-err">' + escHtml(ipcErrMsg(r)) + '</div>'; return; }
  var out = r.output || '';
  var rows = parseSnapshotList(out);
  if (!rows.length) {
    if (gen !== recoverSnapshotsLoadGen) return;
    var emptyMsg = recoverRepoMeta.encrypted && !recoverRepoMeta.unlockOk
      ? 'No snapshots listed yet, or the path is wrong. If this is an encrypted repo, unlock it with the password panel above first.'
      : 'No snapshots in this repository.';
    el.innerHTML = '<span class="detail" style="color:var(--muted)">' + emptyMsg + '</span>';
    recoverUpdateFlowUi();
    return;
  }
  var h = '<table class="recover-snapshot-table"><thead><tr><th>Type</th><th>When (UTC)</th><th>Volume / disk</th><th>Mode</th><th>Source size</th><th>Backup size</th><th>Machine</th></tr></thead><tbody>';
  for (var j = 0; j < rows.length; j++) {
    var row = rows[j];
    var isVol = row.kind === 'volume';
    var volLabel = isVol ? (row.volume || '\u2014') : ((row.volCount || '0') + ' vols');
    var modeLabel = isVol ? (row.mode || 'incremental') : 'disk';
    var typeBadge = isVol
      ? '<span class="badge badge-neutral" style="font-size:.7rem">VOL</span>'
      : '<span class="badge badge-warning" style="font-size:.7rem">DISK</span>';
    var bb = parseInt(String(row.backupBytes || '0'), 10);
    var backupFmt = (!isNaN(bb) && bb > 0) ? fmtSizeBytes(bb) : '\u2014';
    h += '<tr class="recover-snap-row" data-filename="' + escAttr(row.filename) + '" data-kind="' + escAttr(row.kind) + '" onclick="selectRecoverSnapshotEl(this)">';
    h += '<td>' + typeBadge + '</td>';
    h += '<td>' + escHtml(row.ts || '\u2014') + '</td>';
    h += '<td style="font-weight:600">' + escHtml(volLabel) + '</td>';
    h += '<td>' + escHtml(modeLabel) + '</td>';
    h += '<td>' + escHtml(fmtSizeBytes(row.sizeBytes)) + '</td>';
    h += '<td>' + escHtml(backupFmt) + '</td>';
    h += '<td>' + escHtml(row.machine || '\u2014') + '</td>';
    h += '</tr>';
  }
  h += '</tbody></table>';
  if (gen !== recoverSnapshotsLoadGen) return;
  el.innerHTML = h;
  recoverUpdateFlowUi();
}

async function runRemoteRestore() {
  var manifest = (document.getElementById('restoreManifest').value || '').trim();
  var to = (document.getElementById('restoreTo').value || '').trim();
  var msgEl = document.getElementById('restoreMsg');
  var repo = recoverEffectiveRepo();
  if (!manifest) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Manifest name is required (e.g. snapshot.bsm).</div>'; return; }
  if (!repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">No repository path yet. Use <strong>Browse repository</strong> first.</div>'; return; }
  var args = '--repo "' + repo.replace(/"/g, '\\"') + '" --manifest "' + manifest.replace(/"/g, '\\"') + '"';
  if (to) args += ' --to "' + to.replace(/"/g, '\\"') + '"';
  var pw = recoverEffectiveEncryptionPw();
  if (pw) args += ' --password "' + pw.replace(/"/g, '\\"') + '"';
  await queueRemoteCommand('restore', args, 'restoreMsg');
}

async function runRemoteVerify() {
  var repo = recoverEffectiveRepo();
  var msgEl = document.getElementById('verifyMsg');
  if (!repo) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">No repository path yet. Use <strong>Browse repository</strong> first.</div>';
    return;
  }
  var args = '--repo "' + repo.replace(/"/g, '\\"') + '" --latest';
  var pw = recoverEffectiveEncryptionPw();
  if (pw) args += ' --password "' + pw.replace(/"/g, '\\"') + '"';
  await queueRemoteCommand('verify', args, 'verifyMsg');
}

// ---------------------------------------------------------------------------
// Remote operations: Reports tab (email config via IPC)
// ---------------------------------------------------------------------------

function toggleOAuthFields() {
  var auth = document.getElementById('reportSmtpAuth');
  var oauthSec = document.getElementById('oauthFieldsSection');
  var passRow = document.getElementById('reportSmtpPassRow');
  var isOAuth = auth && auth.value === 'oauth2';
  if (oauthSec) oauthSec.style.display = isOAuth ? '' : 'none';
  if (passRow) passRow.style.display = isOAuth ? 'none' : '';
}

async function loadRemoteEmailConfig() {
  var msgEl = document.getElementById('reportEmailMsg');
  if (msgEl) msgEl.innerHTML = '<span style="color:var(--muted)">Loading email config...</span>';
  var r = await agentIpc('report_email_get');
  if (!r.ok) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(r.error || 'Failed') + '</div>'; return; }
  var f = r.fields || {};
  var setVal = function (id, val) { var el = document.getElementById(id); if (el) el.value = val || ''; };
  setVal('reportEmailTo', f.to);
  setVal('reportEmailFrom', f.from);
  setVal('reportSmtpHost', f.smtpHost);
  setVal('reportSmtpPort', f.smtpPort || '587');
  setVal('reportSmtpUser', f.smtpUser);
  setVal('reportSmtpPass', f.smtpPassword);
  var tlsEl = document.getElementById('reportSmtpUseTls');
  if (tlsEl) tlsEl.checked = (f.useTls === '1' || f.useTls === 'true');
  var authEl = document.getElementById('reportSmtpAuth');
  if (authEl) authEl.value = f.smtpAuth === 'oauth2' ? 'oauth2' : 'password';
  setVal('reportOAuthProvider', f.oauthProvider || 'microsoft');
  setVal('reportOAuthClientId', f.oauthClientId);
  setVal('reportOAuthClientSecret', f.oauthClientSecret);
  setVal('reportOAuthTenantId', f.oauthTenantId);
  toggleOAuthFields();
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Config loaded from agent.</div>';
}

async function saveRemoteEmailConfig() {
  var to = (document.getElementById('reportEmailTo').value || '').trim();
  var host = (document.getElementById('reportSmtpHost').value || '').trim();
  var msgEl = document.getElementById('reportEmailMsg');
  if (!to || !host) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Email To and SMTP host are required.</div>'; return; }
  var authEl = document.getElementById('reportSmtpAuth');
  var authMethod = authEl ? authEl.value : 'password';
  var payload = {
    to: to,
    smtpHost: host,
    smtpPort: (document.getElementById('reportSmtpPort').value || '587').trim(),
    useTls: document.getElementById('reportSmtpUseTls') && document.getElementById('reportSmtpUseTls').checked ? '1' : '0',
    smtpUser: (document.getElementById('reportSmtpUser').value || '').trim(),
    from: (document.getElementById('reportEmailFrom').value || '').trim(),
    smtpAuth: authMethod
  };
  if (authMethod === 'oauth2') {
    var provEl = document.getElementById('reportOAuthProvider');
    payload.oauthProvider = provEl ? provEl.value : 'microsoft';
    payload.oauthClientId = (document.getElementById('reportOAuthClientId').value || '').trim();
    payload.oauthClientSecret = (document.getElementById('reportOAuthClientSecret').value || '').trim();
    payload.oauthTenantId = (document.getElementById('reportOAuthTenantId').value || '').trim();
  } else {
    payload.smtpPassword = (document.getElementById('reportSmtpPass').value || '').trim();
  }
  var r = await agentIpc('report_email_set', payload);
  if (msgEl) msgEl.innerHTML = r.ok ? '<div class="msg-ok">Email config saved to agent.</div>' : '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>';
}

async function testRemoteEmail() {
  var msgEl = document.getElementById('reportEmailMsg');
  if (msgEl) msgEl.innerHTML = '<span style="color:var(--muted)">Sending test...</span>';
  var r = await agentIpc('report_email_test');
  if (msgEl) msgEl.innerHTML = r.ok ? '<div class="msg-ok">Test email sent.</div>' : '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>';
}

async function clearRemoteEmailConfig() {
  if (!confirm('Clear report email config on this agent?')) return;
  var msgEl = document.getElementById('reportEmailMsg');
  var r = await agentIpc('report_email_clear');
  if (r.ok) {
    var setVal = function (id, val) { var el = document.getElementById(id); if (el) el.value = val || ''; };
    setVal('reportEmailTo', ''); setVal('reportEmailFrom', ''); setVal('reportSmtpHost', '');
    setVal('reportSmtpPort', '587'); setVal('reportSmtpUser', ''); setVal('reportSmtpPass', '');
    setVal('reportOAuthClientId', ''); setVal('reportOAuthClientSecret', ''); setVal('reportOAuthTenantId', '');
    var authEl = document.getElementById('reportSmtpAuth'); if (authEl) authEl.value = 'password';
    var provEl = document.getElementById('reportOAuthProvider'); if (provEl) provEl.value = 'microsoft';
    var tlsEl = document.getElementById('reportSmtpUseTls'); if (tlsEl) tlsEl.checked = true;
    toggleOAuthFields();
  }
  if (msgEl) msgEl.innerHTML = r.ok ? '<div class="msg-ok">Email config cleared on agent.</div>' : '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>';
}

async function loadRemoteCatchup() {
  var msgEl = document.getElementById('catchupMsg');
  if (msgEl) msgEl.innerHTML = '<span style="color:var(--muted)">Loading...</span>';
  var r = await agentIpc('scheduler_catchup_get');
  if (!r.ok) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(r.error || 'Failed') + '</div>'; return; }
  var f = r.fields || {};
  var el = document.getElementById('catchupMinutes');
  if (el) el.value = f.minutes || '';
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Loaded. Range: ' + escHtml(String(f.min != null ? f.min : '?')) + ' - ' + escHtml(String(f.max != null ? f.max : '?')) + ' min (default: ' + escHtml(String(f.default != null ? f.default : '?')) + ')</div>';
}

async function saveRemoteCatchup() {
  var min = (document.getElementById('catchupMinutes').value || '').trim();
  var msgEl = document.getElementById('catchupMsg');
  if (!min) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Minutes value required.</div>'; return; }
  var r = await agentIpc('scheduler_catchup_set', { minutes: min });
  if (msgEl) msgEl.innerHTML = r.ok ? '<div class="msg-ok">Catch-up window saved.</div>' : '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>';
}

// ---------------------------------------------------------------------------
// Remote operations: License tab
// ---------------------------------------------------------------------------
async function loadRemoteLicenseStatus() {
  var el = document.getElementById('remoteLicenseContent');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading license status...</span>';
  // Machine entitlement is cached in HKLM; repo path is not required to read status.
  var r = await agentIpc('license_status', { repo: '' });
  if (!r.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed to load license status') + '</div>'; return; }
  var f = r.fields || {};
  var allFields = Object.assign({}, f);
  if (r.message) allFields.message = r.message;
  el.innerHTML = ipcKvHtml(allFields);
}

// ---------------------------------------------------------------------------
// Render: machine detail panel
// ---------------------------------------------------------------------------
function renderMachinePanel() {
  var m = selMachine;
  if (!m) return;
  var pRaw = selPlan || '';
  var p = normalizePlanName(pRaw);
  var agForTitle = agents.find(function (a) { return String(a.machine || '').toLowerCase() === String(m || '').toLowerCase(); });
  var displayName = (agForTitle && agForTitle.label) ? agForTitle.label : m;
  document.getElementById('machTitle').textContent = pRaw ? (displayName + ' / ' + p) : displayName;

  var run = runForM(m, pRaw);
  var lb = lastBackupOutcome(m, pRaw);
  var mLc = String(m || '').toLowerCase();
  var ag = agents.find(function (a) {
    return String(a.machine || '').toLowerCase() === mLc && (!pRaw || normalizePlanName(a.plan_name) === p);
  });

  document.getElementById('machStatusBadge').innerHTML = run
    ? '<span class="badge badge-warning" style="font-size:.85rem">RUNNING: ' + escHtml(run.operation) + '</span>'
    : (lb ? badge(lb.result) : '<span class="badge badge-neutral">Idle</span>');

  var info = '';
  if (ag) {
    var machineLicenseState = agentLicenseState(ag);
    var machineLicenseLabel = machineLicenseState === 'active'
      ? ('ACTIVE' + (ag.license_plan_id ? (' (' + ag.license_plan_id + ')') : ''))
      : machineLicenseState.toUpperCase();
    info += overviewMetricCard('OS', '<div class="value" style="font-size:1rem">' + escHtml(ag.os || '-') + '</div>', null)
      + overviewMetricCard('Plan', '<div class="value" style="font-size:1rem">' + escHtml(normalizePlanName(ag.plan_name)) + ' (' + escHtml(ag.plan_type || 'incremental') + ')</div>', 'backup')
      + overviewMetricCard('License', '<div class="value" style="font-size:1rem">' + escHtml(machineLicenseLabel) + '</div>', 'license')
      + overviewMetricCard('BSAFE Version', '<div class="value" style="font-size:1rem">' + escHtml(ag.version || '-') + '</div>', null)
      + overviewMetricCard('Repo', '<div class="value" style="font-size:1rem;word-break:break-all">' + escHtml(ag.repo || '-') + '</div>', 'backup')
      + overviewMetricCard('Registered', '<div class="value" style="font-size:1rem">' + fmtTs(ag.registered) + '</div>', null)
      + overviewMetricCard('Last Heartbeat', '<div class="value" style="font-size:1rem">' + (ag.last_seen ? fmtTs(ag.last_seen) : 'never') + '</div>', 'logs')
      + overviewMetricCard('Live channel', '<div class="value" style="font-size:1rem">' + (agentWsConnected(ag)
        ? '<span style="color:var(--green)">WebSocket OK</span>'
        : (agentOnline(ag) ? '<span style="color:var(--warning, #ca8a04)">HTTP only (no /ws/agent)</span>' : '<span style="color:var(--muted)">Offline</span>'))
      + '</div><div class="sub" style="font-size:.75rem;color:var(--muted);margin-top:4px">Backup and Recover tabs need the WebSocket when using live controls.</div>', 'backup');
  }
  var lbCardBody;
  if (run && String(run.operation || '').toLowerCase() === 'backup') {
    lbCardBody = '<div class="value" style="font-size:1.1rem"><span class="badge badge-warning">Running now</span></div>';
  } else if (lb) {
    lbCardBody = '<div class="value" style="font-size:1.1rem">' + badge(lb.result) + '</div>'
      + '<div class="sub">' + fmtTs(lb.when) + (lb.volume ? (' · ' + escHtml(lb.volume)) : '') + '</div>';
    if (lb.error) lbCardBody += '<div class="sub" style="color:var(--red);margin-top:4px">' + escHtml(lb.error) + '</div>';
  } else {
    lbCardBody = '<div class="value" style="font-size:1rem;color:var(--muted)">Unknown</div>'
      + '<div class="sub">Outcome arrives when the agent posts a backup report after each run.</div>';
  }
  info += overviewMetricCard('Last backup', lbCardBody, null);
  document.getElementById('machInfoCards').innerHTML = info;

  // Live activity section
  var live = '';
  var acts = actForM(m, pRaw).slice().sort(function (a, b) { return new Date(b.timestamp || 0) - new Date(a.timestamp || 0); });
  if (run) {
    live = '<div style="padding:12px;background:rgba(34,197,94,.06);border:1px solid var(--green);border-radius:8px">'
      + '<div style="font-weight:600;color:var(--green);font-size:.9rem">' + escHtml(String(run.operation || '').toUpperCase()) + ' in progress</div>'
      + (run.volume ? '<div class="detail">Volume: ' + escHtml(run.volume) + '</div>' : '')
      + (run.phase ? '<div class="detail">Phase: ' + escHtml(phaseLabel(run.phase)) + '</div>' : '')
      + (run.bytes_processed ? '<div class="detail">Processed: ' + fmtSize(run.bytes_processed) + '</div>' : '')
      + (run.avg_bps ? '<div class="detail">Avg speed: ' + fmtSize(run.avg_bps) + '/s</div>' : '')
      + (run.win_bps ? '<div class="detail">Current speed: ' + fmtSize(run.win_bps) + '/s</div>' : '')
      + (fmtEta(run.eta_sec, run.phase) ? '<div class="detail">ETA: ' + escHtml(fmtEta(run.eta_sec, run.phase)) + '</div>' : '')
      + (run.elapsed_sec ? '<div class="detail">Elapsed: ' + fmtDur(run.elapsed_sec) + '</div>' : '')
      + '<div class="detail">Started: ' + fmtTs(run.timestamp) + '</div>';
    if (run.progress_pct >= 0) {
      var rp = safeProgressWidthPct(run.progress_pct);
      live += '<div class="progress-bar" style="margin-top:6px"><div class="progress-fill" style="width:' + rp + '%;background:var(--green)"></div></div>'
        + '<div class="detail" style="margin-top:2px">' + rp + '%</div>';
    }
    live += '</div>';
  }
  if (acts.length) {
    live += '<div style="margin-top:.75rem;border:1px solid var(--border);border-radius:8px;padding:.6rem .75rem;background:var(--surface)">'
      + '<div style="font-weight:600;font-size:.8rem;color:var(--muted);text-transform:uppercase;letter-spacing:.04em;margin-bottom:.4rem">Live operation timeline</div>';
    for (var i = 0; i < Math.min(acts.length, 8); i++) {
      var a = acts[i];
      var col = a.status === 'running' ? 'var(--green)' : a.status === 'success' ? 'var(--green)' : a.status === 'failure' ? 'var(--red)' : 'var(--muted)';
      var stats = ((a.win_bps || 0) > 0 || (a.avg_bps || 0) > 0) ? (' speed ' + fmtSize(a.win_bps || a.avg_bps) + '/s') : '';
      var etaStr = fmtEta(a.eta_sec, a.phase);
      var eta = etaStr ? (' eta ' + etaStr) : '';
      live += '<div class="detail" style="margin:.2rem 0"><span style="color:' + col + ';font-weight:600">' + escHtml(a.operation || 'op') + ' ' + escHtml(a.status || '') + '</span>'
        + (a.phase ? (' - ' + escHtml(phaseLabel(a.phase))) : '')
        + (a.volume ? (' [' + escHtml(a.volume) + ']') : '')
        + escHtml(stats) + escHtml(eta) + ' <span style="color:var(--muted)">(' + fmtTs(a.timestamp) + ')</span></div>';
    }
    live += '</div>';
  } else if (!run) {
    live = '<div class="panel-card" style="margin-bottom:0"><div class="detail" style="margin:0;color:var(--muted)">No live activity for this machine yet.</div></div>';
  }
  document.getElementById('machLiveActivity').innerHTML = live;

  // Agent actions (disconnect)
  var actionsEl = document.getElementById('machAgentActions');
  if (canOperateAgents() && ag) {
    actionsEl.className = 'panel-card';
    var b = '<div class="actions-row"><button class="btn btn-outline-danger" onclick="disconnectMachine(\'machine\',false)">Disconnect Machine</button>';
    if (pRaw) b += '<button class="btn btn-outline-danger" onclick="disconnectMachine(\'plan\',false)">Disconnect Plan</button>';
    b += '<button class="btn btn-outline-danger" onclick="disconnectMachine(\'' + (pRaw ? 'plan' : 'machine') + '\',true)">Disconnect + Purge Reports</button>';
    b += '<span class="detail">Supports plan-only, machine-wide, and optional report purge modes.</span></div>';
    actionsEl.innerHTML = b;
  } else {
    actionsEl.className = '';
    actionsEl.innerHTML = '';
  }

  document.getElementById('machAgentMsg').innerHTML = '';

  if (!canOperateAgents()) {
    var hideSections = ['machCmdSection', 'machLicSection', 'machReportEmailSection'];
    for (var hi = 0; hi < hideSections.length; hi++) {
      var he = document.getElementById(hideSections[hi]);
      if (he) he.style.display = 'none';
    }
  } else {
    var showSections = ['machCmdSection', 'machLicSection', 'machReportEmailSection'];
    for (var si = 0; si < showSections.length; si++) {
      var se = document.getElementById(showSections[si]);
      if (se) se.style.display = '';
    }
  }

  // Machine-specific backup history (Reports sub-tab only; overview uses Last backup card).
  var mr = reports.filter(function (r) {
    return r.machine === m && (!pRaw || (normalizePlanName(r.plan_name) === p));
  });
  mr.sort(function (a, b) { return String(b.finished || '').localeCompare(String(a.finished || '')); });
  var rh = '';
  if (!mr.length) {
    rh = '<div class="empty">No backup reports for this machine yet.</div>';
  } else {
    rh = '<table><thead><tr><th>Time</th><th>Result</th><th>Volume</th><th>Duration</th><th>Bytes</th></tr></thead><tbody>';
    for (var i = 0; i < Math.min(mr.length, 30); i++) {
      var r = mr[i];
      if (String(r.operation || '').toLowerCase() !== 'backup') continue;
      rh += '<tr><td>' + fmtTs(r.finished) + '</td><td>' + badge(r.result) + '</td><td>' + escHtml(r.volume || '') + '</td><td>' + fmtDur(r.duration_seconds) + '</td><td>' + fmtSize(r.bytes_processed) + '</td></tr>';
      if (r.error) rh += '<tr><td colspan="5" style="color:var(--red);font-size:.8rem;padding-left:2rem">' + escHtml(r.error) + '</td></tr>';
    }
    rh += '</tbody></table>';
  }
  document.getElementById('machReportTable').innerHTML = rh;
  renderMachineLogs();
  if (currentMachineTab === 'backup' || currentMachineTab === 'recover') updateLiveChannelBanners();
}

// ---------------------------------------------------------------------------
// Load machine commands
// ---------------------------------------------------------------------------
function formatCmdDeliveryMeta(c) {
  var a = Number((c && c.ack_count) || 0);
  var r = Number((c && c.result_count) || 0);
  var da = Number((c && c.dup_ack_count) || 0);
  var dr = Number((c && c.dup_result_count) || 0);
  var s = 'Delivery ack ' + a + ' / result ' + r;
  if (da || dr) s += ' | dup ack ' + da + ' / dup result ' + dr;
  return s;
}

function cmdQueueStatusBadge(c) {
  var st = String(c.status || '');
  var pretty = st ? st.charAt(0).toUpperCase() + st.slice(1) : 'Unknown';
  return statusDisplayBadge(st, pretty);
}

function cmdQueueRowHtml(c) {
  var id = String(c.id || '');
  var idSafe = jsAttrString(id);
  var whenHtml = '<div class="cmd-when-block">';
  if (c.schedule_utc) {
    whenHtml += '<div><span class="cmd-k">Scheduled</span> ' + escHtml(fmtTs(c.schedule_utc)) + '</div>';
  }
  whenHtml += '<div><span class="cmd-k">Queued</span> ' + escHtml(fmtTs(c.created)) + '</div></div>';
  var args = (c.args || '').trim();
  var argsHtml = args
    ? detailCell(domSafeId(id) + '-args', args)
    : '<span class="cmd-meta-muted">No arguments</span>';
  var metaBits = [];
  if (c.createdBy) metaBits.push('By ' + escHtml(c.createdBy));
  if (c.correlation_id) {
    var cid = String(c.correlation_id);
    metaBits.push('Correlation ' + escHtml(cid.length > 22 ? cid.slice(0, 22) + '\u2026' : cid));
  }
  metaBits.push(escHtml(formatCmdDeliveryMeta(c)));
  var metaHtml = '<div class="cmd-meta-sub">' + metaBits.join(' | ') + '</div>';
  var resRaw = (c.result || '').trim();
  var resHtml = detailCell(domSafeId(id) + '-res', resRaw || '-');
  var actions = '';
  if (c.status === 'pending' || c.status === 'completed' || c.status === 'failed' || c.status === 'expired') {
    actions = '<button type="button" class="btn btn-ghost btn-sm" onclick="delCmd(\'' + idSafe + '\')" title="Remove this queue entry">Remove</button>';
  }
  return '<tr>'
    + '<td class="td-status">' + cmdQueueStatusBadge(c) + '</td>'
    + '<td class="td-cmd"><span class="cmd-name">' + escHtml(c.command || '') + '</span></td>'
    + '<td class="td-request">' + whenHtml + '<div class="cmd-args-block">' + argsHtml + '</div>' + metaHtml + '</td>'
    + '<td class="td-result">' + resHtml + '</td>'
    + '<td class="td-actions">' + actions + '</td>'
    + '</tr>';
}

function clearCmdQueueFilter() {
  var finp = document.getElementById('cmdQueueFilter');
  if (finp) finp.value = '';
  renderCmdQueueTable();
}

function onCmdQueueFilterInput() {
  renderCmdQueueTable();
}

function renderCmdQueueTable() {
  var el = document.getElementById('machCmdTable');
  if (!el) return;
  var finp = document.getElementById('cmdQueueFilter');
  var filterRaw = finp ? (finp.value || '') : '';
  var ft = filterRaw.toLowerCase().trim();
  var cmds = machineCommands;
  if (ft) {
    cmds = cmds.filter(function (c) {
      var blob = [c.command, c.args, c.status, c.createdBy, c.correlation_id, c.result, c.schedule_utc, c.created].map(function (x) {
        return String(x || '').toLowerCase();
      }).join(' ');
      return blob.indexOf(ft) >= 0;
    });
  }
  if (!machineCommands.length) {
    el.innerHTML = '<div class="empty">No commands queued for this machine.</div>';
    return;
  }
  if (!cmds.length) {
    el.innerHTML = '<div class="empty">No commands match this filter. <button type="button" class="btn btn-ghost btn-sm" onclick="clearCmdQueueFilter()">Clear filter</button></div>';
    return;
  }
  var h = '<table class="cmd-queue-table"><thead><tr>'
    + '<th>Status</th><th>Command</th><th>Request</th><th>Result</th><th></th>'
    + '</tr></thead><tbody>';
  for (var i = 0; i < cmds.length; i++) h += cmdQueueRowHtml(cmds[i]);
  h += '</tbody></table>';
  el.innerHTML = h;
}

async function loadMachineCommands() {
  var url = API + '/commands?machine=' + encodeURIComponent(selMachine);
  if (selPlan) url += '&plan=' + encodeURIComponent(selPlan);
  var res = await api('GET', url);
  if (!res.ok) return;
  var cmds = res.data || [];
  machineCommands = cmds;
  var clrBtn = document.getElementById('clearCmdsBtn');
  if (clrBtn) clrBtn.style.display = cmds.length ? '' : 'none';
  renderCmdQueueTable();
  renderMachineLogs();
}

function resetCmdForm() {
  var op = document.getElementById('cmdOp');
  var args = document.getElementById('cmdArgs');
  var sched = document.getElementById('cmdScheduleLocal');
  var msg = document.getElementById('cmdMsg');
  if (op) op.value = 'backup';
  if (args) args.value = '';
  if (sched) sched.value = '';
  if (msg) msg.innerHTML = '';
  updateCmdArgsHint();
}

// ---------------------------------------------------------------------------
// Tab / navigation (sidebar)
// ---------------------------------------------------------------------------
/** Restore selMachine/selPlan when re-opening the machine panel from the sidebar after Dashboard (showTab clears them). */
function ensureMachineContext() {
  if (selMachine) return true;
  var nm = document.getElementById('navMachine');
  if (!nm) return false;
  var dn = nm.getAttribute('data-machine');
  if (!dn) return false;
  selMachine = dn;
  selPlan = nm.getAttribute('data-plan') || '';
  return true;
}

function showTab(name, navEl, navOpts) {
  navOpts = navOpts || {};
  closeSidebar();
  var panels = document.querySelectorAll('.panel');
  for (var i = 0; i < panels.length; i++) panels[i].classList.remove('active');
  var target = document.getElementById('panel' + name.charAt(0).toUpperCase() + name.slice(1));
  if (target) target.classList.add('active');

  var links = document.querySelectorAll('.sidebar-nav a');
  for (var i = 0; i < links.length; i++) links[i].classList.remove('active');
  if (navEl) {
    navEl.classList.add('active');
  } else {
    var found = document.querySelector('.sidebar-nav a[data-panel="' + name + '"]');
    if (found) found.classList.add('active');
  }

  var titleMap = {
    dashboard: 'Dashboard', agents: 'Agents', reports: 'Reports', commands: 'Commands',
    groups: 'Sites', settings: 'Settings', portal: 'Licensing portal', audit: 'Audit Log', users: 'Users', machine: 'Machine Detail',
    alerts: 'Agent Alerts'
  };
  var titleEl = document.getElementById('topbarTitle');
  if (titleEl) titleEl.textContent = titleMap[name] || name;

  if (name === 'reports') {
    if (navEl) {
      reportResultFilter = '';
    } else {
      var prf = navOpts.reportResultFilter || '';
      reportResultFilter = (prf && DASHBOARD_METRIC_REPORT_FILTERS[prf]) ? prf : '';
    }
    renderTable();
  }

  if (name === 'users') { loadUsers(); loadGroups(); }
  if (name === 'commands') { loadScheduledJobs(); }
  if (name === 'groups') {
    var saf = document.getElementById('sitesAdminForms');
    if (saf) saf.style.display = canManageSites() ? '' : 'none';
    loadGroups();
  }
  if (name === 'settings') { loadSettings(); }
  if (name === 'portal') { loadPortalPanel(); }
  if (name === 'audit') { loadAuditLog(); }
  if (name === 'dashboard') { selMachine = ''; selPlan = ''; }
  if (name === 'machine') {
    ensureMachineContext();
    if (selMachine) {
      prefetchAgentDiskVolumes(selMachine);
      renderMachinePanel();
      loadMachineCommands();
    }
  }
}

function openMachine(name, plan) {
  plan = plan || '';
  selMachine = name;
  selPlan = plan;
  prefetchAgentDiskVolumes(name);
  recoverSelectedManifest = '';
  recoverSelectedSnapshotKind = '';
  recoverManifestBrowsePath = '\\';
  recoverManifestLastItems = [];
  recoverBrowseSelected = null;
  var navM = document.getElementById('navMachine');
  var navLabel = document.getElementById('navMachineLabel');
  if (navM) {
    navM.style.display = '';
    navM.setAttribute('data-machine', name);
    navM.setAttribute('data-plan', plan || '');
  }
  var agNav = agents.find(function (a) { return String(a.machine || '').toLowerCase() === String(name || '').toLowerCase(); });
  var navDisplayName = (agNav && agNav.label) ? agNav.label : name;
  if (navLabel) navLabel.textContent = selPlan ? (navDisplayName + ' / ' + selPlan) : navDisplayName;
  showMachineTab('overview');
  showTab('machine', navM);
  // Subscribe to this machine's events via dashboard WebSocket
  if (dashWs && dashWsReady) {
    dashWs.send(JSON.stringify({ type: 'subscribe', machine: name }));
  }
}

// ---------------------------------------------------------------------------
// Command queue functions
// ---------------------------------------------------------------------------
async function pollForCommandResult(cmdId, msgElId, op) {
  var msgEl = document.getElementById(msgElId || 'cmdMsg');
  if (!msgEl) return;
  function done(c) {
    if (!commandPollHandle) return;
    clearInterval(commandPollHandle);
    commandPollHandle = null;
    var st = c.status || '';
    var res = (c.result || '').trim();
    if (st === 'completed') {
      msgEl.innerHTML = '<div class="msg-ok">Command completed. ' + (res ? 'Result: ' + escHtml(res.substring(0, 200)) : '') + '</div>';
    } else if (st === 'failed') {
      msgEl.innerHTML = '<div class="msg-err">Command failed. ' + (res ? ' ' + escHtml(res.substring(0, 200)) : '') + '</div>';
    } else {
      msgEl.innerHTML = '<div class="msg-ok">Command ' + st + '. ' + (res ? ' ' + escHtml(res.substring(0, 200)) : '') + '</div>';
    }
  }
  var elapsed = 0;
  commandPollHandle = setInterval(async function () {
    elapsed += 2;
    if (elapsed > 60) { clearInterval(commandPollHandle); commandPollHandle = null; return; }
    await loadMachineCommands();
    var c = machineCommands.find(function (x) { return x.id === cmdId; });
    if (c && ['completed', 'failed', 'expired'].indexOf(c.status || '') >= 0) { done(c); }
  }, 2000);
}

async function queueRemoteCommand(op, args, msgElId, scheduleUtc) {
  var msgEl = document.getElementById(msgElId || 'cmdMsg');
  ensureMachineContext();
  if (!selMachine) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">No machine selected.</div>'; return false; }
  if (queueCommandInFlight) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Another command request is already in flight.</div>'; return false; }
  queueCommandInFlight = true;
  var reqId = mkReqId();
  try {
    var res = await api('POST', API + '/commands', {
      machine: selMachine,
      plan_name: (selPlan || 'default'),
      command: op,
      args: (args || ''),
      schedule_utc: (scheduleUtc || '')
    });
    if (!res.ok) {
      if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + (res.error || 'Failed') + ' (req ' + reqId + ')</div>';
      return false;
    }
    if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Command queued (' + op + '). Polling for result...</div>';
    await loadMachineCommands();
    if (res.data && res.data.id) pollForCommandResult(res.data.id, msgElId, op);
    return true;
  } catch (e) {
    if (msgEl) msgEl.innerHTML = '<div class="msg-err">Error</div>';
    return false;
  } finally {
    queueCommandInFlight = false;
  }
}

async function sendCmd() {
  var op = document.getElementById('cmdOp').value;
  var args = document.getElementById('cmdArgs').value.trim();
  var scheduleUtc = toUtcIsoFromLocalInput((document.getElementById('cmdScheduleLocal').value || '').trim());
  ensureMachineContext();
  if (!selMachine) { document.getElementById('cmdMsg').innerHTML = '<div class="msg-err">No machine selected.</div>'; return; }
  if (op === 'license-activate') {
    if (args.indexOf('--license-key') < 0) {
      document.getElementById('cmdMsg').innerHTML = '<div class="msg-err">license-activate requires --license-key in Extra args.</div>';
      return;
    }
  }
  var ok = await queueRemoteCommand(op, args.trim(), 'cmdMsg', scheduleUtc);
  if (ok) {
    document.getElementById('cmdArgs').value = '';
    document.getElementById('cmdScheduleLocal').value = '';
  }
}

// ---------------------------------------------------------------------------
// License commands
// ---------------------------------------------------------------------------
function applyLicenseDontVerifyVisibilityFromSettings() {
  var row = document.getElementById('licDontVerifyRow');
  var cb = document.getElementById('licDontVerify');
  if (row) row.style.display = showLicenseDontVerifyUi ? '' : 'none';
  if (cb && !showLicenseDontVerifyUi) cb.checked = false;
  updateCmdArgsHint();
}

function buildLicCommonArgs() {
  var a = ['--license-server "' + String(effectiveLicenseServerUrl || LIC_SERVER_URL).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"'];
  var cb = document.getElementById('licDontVerify');
  if (showLicenseDontVerifyUi && cb && cb.checked) a.push('--dont-verify-cert');
  return a;
}

async function queueLicenseActivate() {
  var key = (document.getElementById('licKey').value || '').trim();
  if (!key) {
    document.getElementById('licMsg').innerHTML = '<div class="msg-err">License key is required for activate.</div>';
    return;
  }
  var args = buildLicCommonArgs();
  args.push('--license-key "' + String(key).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"');
  await queueRemoteCommand('license-activate', args.join(' '), 'licMsg');
}

async function queueLicenseRefresh() {
  var args = buildLicCommonArgs();
  await queueRemoteCommand('license-refresh', args.join(' '), 'licMsg');
}

async function queueLicenseStatus() {
  await queueRemoteCommand('license-status', '', 'licMsg');
}

async function queueLicenseClearCache() {
  await queueRemoteCommand('license-clear-cache', '', 'licMsg');
}

// ---------------------------------------------------------------------------
// Report email commands
// ---------------------------------------------------------------------------
function reportEmailMsg(elId, html) {
  var el = document.getElementById(elId || 'reportEmailMsg');
  if (el) el.innerHTML = html;
}

function queueReportEmailGet() {
  queueRemoteCommand('report-email-get', '--telemetry', 'reportEmailMsg').then(function (ok) {
    if (ok) reportEmailMsg('reportEmailMsg', '<div class="msg-ok">Get config queued. Check Command Queue for result; refresh to see output.</div>');
  });
}

function queueReportEmailSave() {
  var to = (document.getElementById('reportEmailTo').value || '').trim();
  var host = (document.getElementById('reportSmtpHost').value || '').trim();
  if (!to || !host) { reportEmailMsg('reportEmailMsg', '<div class="msg-err">Email To and SMTP host are required.</div>'); return; }
  var esc = function(s) { return String(s).replace(/\\/g, '\\\\').replace(/"/g, '\\"'); };
  var from = (document.getElementById('reportEmailFrom').value || '').trim();
  var port = (document.getElementById('reportSmtpPort').value || '587').trim() || '587';
  var useTls = document.getElementById('reportSmtpUseTls') && document.getElementById('reportSmtpUseTls').checked;
  var user = (document.getElementById('reportSmtpUser').value || '').trim();
  var authEl = document.getElementById('reportSmtpAuth');
  var authMethod = authEl ? authEl.value : 'password';
  var args = [
    '--report-email-to "' + esc(to) + '"',
    '--report-smtp-host "' + esc(host) + '"'
  ];
  if (from) args.push('--report-email-from "' + esc(from) + '"');
  args.push('--report-smtp-port ' + port);
  args.push(useTls ? '--report-smtp-use-tls' : '--report-smtp-no-tls');
  if (user) args.push('--report-smtp-user "' + esc(user) + '"');
  args.push('--report-smtp-auth ' + authMethod);
  if (authMethod === 'oauth2') {
    var provEl = document.getElementById('reportOAuthProvider');
    var prov = provEl ? provEl.value : 'microsoft';
    args.push('--report-smtp-oauth-provider ' + prov);
    var cid = (document.getElementById('reportOAuthClientId').value || '').trim();
    var csec = (document.getElementById('reportOAuthClientSecret').value || '').trim();
    var tid = (document.getElementById('reportOAuthTenantId').value || '').trim();
    if (cid) args.push('--report-smtp-oauth-client-id "' + esc(cid) + '"');
    if (csec) args.push('--report-smtp-oauth-client-secret "' + esc(csec) + '"');
    if (tid) args.push('--report-smtp-oauth-tenant-id "' + esc(tid) + '"');
  } else {
    var pass = (document.getElementById('reportSmtpPass').value || '').trim();
    if (pass) args.push('--report-smtp-password "' + esc(pass) + '"');
  }
  queueRemoteCommand('report-email-set', args.join(' '), 'reportEmailMsg').then(function (ok) {
    if (ok) reportEmailMsg('reportEmailMsg', '<div class="msg-ok">Save queued. Test to validate delivery.</div>');
  });
}

function queueReportEmailTest() {
  queueRemoteCommand('report-email-test', '', 'reportEmailMsg').then(function (ok) {
    if (ok) reportEmailMsg('reportEmailMsg', '<div class="msg-ok">Test queued. Check Command Queue for result (test email sent or failed).</div>');
  });
}

function queueReportEmailClear() {
  if (!confirm('Clear report email config for this machine?')) return;
  queueRemoteCommand('report-email-clear', '', 'reportEmailMsg').then(function (ok) {
    if (ok) {
      reportEmailMsg('reportEmailMsg', '<div class="msg-ok">Clear queued.</div>');
      var setVal = function (id, val) { var el = document.getElementById(id); if (el) el.value = val || ''; };
      setVal('reportEmailTo', ''); setVal('reportEmailFrom', ''); setVal('reportSmtpHost', '');
      setVal('reportSmtpPort', '587'); setVal('reportSmtpUser', ''); setVal('reportSmtpPass', '');
      setVal('reportOAuthClientId', ''); setVal('reportOAuthClientSecret', ''); setVal('reportOAuthTenantId', '');
      var authEl = document.getElementById('reportSmtpAuth'); if (authEl) authEl.value = 'password';
      var provEl = document.getElementById('reportOAuthProvider'); if (provEl) provEl.value = 'microsoft';
      var tlsEl = document.getElementById('reportSmtpUseTls'); if (tlsEl) tlsEl.checked = true;
      toggleOAuthFields();
    }
  });
}

// ---------------------------------------------------------------------------
// Delete / clear commands
// ---------------------------------------------------------------------------
async function delCmd(id) {
  if (!confirm('Delete this command?')) return;
  var res = await api('DELETE', API + '/commands/' + id);
  if (res.ok) loadMachineCommands();
}

async function clearAllCommands() {
  if (!machineCommands.length) return;
  if (!confirm('Delete all ' + machineCommands.length + ' commands for this machine?')) return;
  var btn = document.getElementById('clearCmdsBtn');
  if (btn) { btn.disabled = true; btn.textContent = 'Clearing...'; }
  for (var i = 0; i < machineCommands.length; i++) {
    await api('DELETE', API + '/commands/' + machineCommands[i].id);
  }
  if (btn) { btn.disabled = false; btn.textContent = 'Clear All'; }
  loadMachineCommands();
}

// ---------------------------------------------------------------------------
// Disconnect machine
// ---------------------------------------------------------------------------
async function disconnectMachine(scope, purgeReports) {
  if (!selMachine) return;
  if (disconnectInFlight) {
    var busyEl = document.getElementById('machAgentMsg');
    if (busyEl) busyEl.innerHTML = '<div class="msg-err">Disconnect already in progress.</div>';
    return;
  }
  var machineToRemove = selMachine;
  var planToRemove = selPlan || '';
  var mode = (scope === 'plan' && planToRemove) ? 'plan' : 'machine';
  var target = (mode === 'plan') ? (machineToRemove + ' / ' + planToRemove) : machineToRemove;
  var purge = !!purgeReports;
  var warn = purge ? ' This also removes historical reports for target.' : '';
  if (!confirm('Disconnect "' + target + '" in ' + mode + ' mode?' + warn)) return;
  var msgEl = document.getElementById('machAgentMsg');
  msgEl.innerHTML = '';
  disconnectInFlight = true;
  var reqId = mkReqId();
  try {
    var url = API + '/agents/' + encodeURIComponent(machineToRemove);
    var qs = [];
    qs.push('scope=' + encodeURIComponent(mode));
    if (mode === 'plan') qs.push('plan=' + encodeURIComponent(planToRemove));
    if (purge) qs.push('purgeReports=1');
    if (qs.length) url += '?' + qs.join('&');
    var hdrs = { 'X-Request-Id': reqId };
    if (csrfToken) hdrs['X-CSRF-Token'] = csrfToken;
    var r = await fetch(url, { method: 'DELETE', headers: hdrs });
    var j = await r.json().catch(function () { return {}; });
    if (!r.ok) {
      msgEl.innerHTML = '<div class="msg-err">' + (j.error || 'Disconnect failed.') + ' (req ' + reqId + ')</div>';
      return;
    }
    var planMatches = function (v) { return mode !== 'plan' || (normalizePlanName(v) === normalizePlanName(planToRemove)); };
    agents = agents.filter(function (a) { return !(a.machine === machineToRemove && planMatches(a.plan_name)); });
    reports = reports.filter(function (rep) { return !(rep.machine === machineToRemove && planMatches(rep.plan_name)); });
    activities = activities.filter(function (a) { return !(a.machine === machineToRemove && planMatches(a.plan_name)); });
    renderSummary(); renderActivity(); renderAgents(); renderMachines(); renderTable();
    selMachine = ''; selPlan = '';
    showTab('dashboard');
    var navM = document.getElementById('navMachine');
    if (navM) {
      navM.style.display = 'none';
      navM.removeAttribute('data-machine');
      navM.removeAttribute('data-plan');
    }
    var rem = j.removed || {};
    document.getElementById('refreshInfo').textContent = 'Disconnected ' + target + ' (agent=' + (rem.agentFileRemoved ? 'yes' : 'no') + ', reports=' + (rem.reports || 0) + ', activities=' + (rem.activities || 0) + ', commands=' + (rem.commands || 0) + ')';
    msgEl.innerHTML = '<div class="msg-ok">Disconnect completed. Request ' + (j.requestId || reqId) + '.</div>';
    showToast('Disconnected ' + target, 'success');
    refresh();
  } catch (e) {
    msgEl.innerHTML = '<div class="msg-err">Error disconnecting client.</div>';
  } finally {
    disconnectInFlight = false;
  }
}

// ---------------------------------------------------------------------------
// Scheduled jobs
// ---------------------------------------------------------------------------
async function loadScheduledJobs() {
  var res = await api('GET', API + '/commands');
  if (!res.ok) return;
  scheduledCommands = res.data || [];
  renderScheduledJobs();
}

function renderScheduledJobs() {
  var machineFilter = (document.getElementById('schedFilterMachine').value || '').trim().toLowerCase();
  var statusFilter = (document.getElementById('schedFilterStatus').value || '').trim().toLowerCase();
  var rows = (scheduledCommands || []).slice();
  rows = rows.filter(function (c) { return !!c.schedule_utc; });
  if (machineFilter) rows = rows.filter(function (c) { return String(c.machine || '').toLowerCase().indexOf(machineFilter) >= 0; });
  if (statusFilter) rows = rows.filter(function (c) { return String(c.status || '').toLowerCase() === statusFilter; });
  rows.sort(function (a, b) { return String(a.schedule_utc || '').localeCompare(String(b.schedule_utc || '')); });
  var el = document.getElementById('scheduledJobsTable');
  if (!el) return;
  if (!rows.length) { el.innerHTML = '<div class="empty">No scheduled jobs found.</div>'; return; }
  var h = '<table><thead><tr><th>Schedule</th><th>Machine</th><th>Plan</th><th>Command</th><th>Args</th><th>Status</th><th>Created</th><th>By</th><th>Delivery</th><th>Correlation</th><th>Actions</th></tr></thead><tbody>';
  for (var i = 0; i < rows.length; i++) {
    var c = rows[i];
    var act = '-';
    if ((c.status || '') === 'pending') {
      var id = encodeURIComponent(c.id || '');
      var sch = encodeURIComponent(c.schedule_utc || '');
      act = '<button class="btn btn-ghost btn-sm" onclick="schedRunNowByEnc(\'' + id + '\')">Run now</button> '
        + '<button class="btn btn-ghost btn-sm" onclick="schedSkipOnceByEnc(\'' + id + '\')">Skip once</button> '
        + '<button class="btn btn-primary btn-sm" onclick="schedOpenEditModalByEnc(\'' + id + '\',\'' + sch + '\')">Edit schedule</button>';
    }
    h += '<tr><td>' + fmtTs(c.schedule_utc) + '</td><td>' + escHtml(c.machine || '') + '</td><td>' + escHtml(c.plan_name || 'default') + '</td><td style="font-weight:600">' + escHtml(c.command || '') + '</td>'
      + '<td style="max-width:320px">' + detailCell(domSafeId(c.id) + '-sched-args', c.args || '') + '</td>'
      + '<td>' + badge(c.status === 'completed' ? 'success' : c.status === 'pending' ? 'warning' : c.status === 'running' ? 'warning' : c.status || 'pending') + '</td>'
      + '<td>' + fmtTs(c.created) + '</td><td>' + escHtml(c.createdBy || '-') + '</td>'
      + '<td style="font-size:.78rem">' + deliveryCell(c) + '</td>'
      + '<td style="font-size:.78rem;max-width:180px">' + detailCell(domSafeId(c.id) + '-sched-corr', c.correlation_id || '-') + '</td>'
      + '<td>' + act + '</td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

async function schedRunNow(id) {
  if (!id) return;
  var res = await api('POST', API + '/commands/' + encodeURIComponent(id) + '/run-now');
  if (!res.ok) { showToast(res.error || 'Run now failed', 'error'); return; }
  await loadScheduledJobs();
  if (selMachine) loadMachineCommands();
}

async function schedSkipOnce(id) {
  if (!id) return;
  var res = await api('POST', API + '/commands/' + encodeURIComponent(id) + '/skip-once');
  if (!res.ok) { showToast(res.error || 'Skip once failed', 'error'); return; }
  await loadScheduledJobs();
  if (selMachine) loadMachineCommands();
}

function schedRunNowByEnc(idEnc) { return schedRunNow(decodeURIComponent(idEnc || '')); }
function schedSkipOnceByEnc(idEnc) { return schedSkipOnce(decodeURIComponent(idEnc || '')); }

// Schedule modal helpers
function utcIsoToLocalInputValue(iso) {
  if (!iso) return '';
  var d = new Date(iso);
  if (isNaN(d)) return '';
  var pad = function (n) { return String(n).padStart(2, '0'); };
  return d.getFullYear() + '-' + pad(d.getMonth() + 1) + '-' + pad(d.getDate()) + 'T' + pad(d.getHours()) + ':' + pad(d.getMinutes());
}

function toUtcIsoFromLocalInput(v) {
  if (!v) return '';
  var d = new Date(v);
  if (isNaN(d)) return '';
  return d.toISOString().replace(/\.\d{3}Z$/, 'Z');
}

function schedOpenEditModal(id, currentUtc) {
  if (!id) return;
  schedEditCommandId = id;
  document.getElementById('schedEditMsg').innerHTML = '';
  document.getElementById('schedEditWhen').value = utcIsoToLocalInputValue(currentUtc || '');
  document.getElementById('schedEditModal').classList.add('show');
}

function closeSchedEditModal() {
  document.getElementById('schedEditModal').classList.remove('show');
  schedEditCommandId = '';
}

async function saveSchedEditModal() {
  if (!schedEditCommandId) return;
  var localVal = (document.getElementById('schedEditWhen').value || '').trim();
  var utcVal = toUtcIsoFromLocalInput(localVal);
  if (!utcVal) {
    document.getElementById('schedEditMsg').innerHTML = '<div class="msg-err">Pick a valid date and time.</div>';
    return;
  }
  if (Date.parse(utcVal) <= Date.now()) {
    document.getElementById('schedEditMsg').innerHTML = '<div class="msg-err">Schedule must be in the future.</div>';
    return;
  }
  var res = await api('POST', API + '/commands/' + encodeURIComponent(schedEditCommandId) + '/reschedule', { schedule_utc: utcVal });
  if (!res.ok) {
    document.getElementById('schedEditMsg').innerHTML = '<div class="msg-err">' + (res.error || 'Edit schedule failed') + '</div>';
    return;
  }
  closeSchedEditModal();
  await loadScheduledJobs();
  if (selMachine) loadMachineCommands();
}

function schedOpenEditModalByEnc(idEnc, utcEnc) {
  return schedOpenEditModal(decodeURIComponent(idEnc || ''), decodeURIComponent(utcEnc || ''));
}

// ---------------------------------------------------------------------------
// Command args hint
// ---------------------------------------------------------------------------
function updateCmdArgsHint() {
  var op = document.getElementById('cmdOp').value;
  var args = document.getElementById('cmdArgs');
  var hint = document.getElementById('cmdArgsHint');
  if (!args || !hint) return;
  if (op === 'backup') {
    args.placeholder = 'e.g. --volume C: --no-transient';
    hint.textContent = 'Backup example: --volume C: --no-transient';
  } else if (op === 'restore') {
    args.placeholder = 'e.g. --manifest <path.bmf> --to C:\\RestoreTarget';
    hint.textContent = 'Restore example: --manifest <file> --to <path> (adjust for your workflow).';
  } else if (op === 'license-activate') {
    args.placeholder = showLicenseDontVerifyUi
      ? 'e.g. --license-key BSAFE-XXXX --dont-verify-cert'
      : 'e.g. --license-key BSAFE-XXXX';
    hint.textContent = 'Required: --license-key (server auto-set to ' + (effectiveLicenseServerUrl || LIC_SERVER_URL) + '). Optional --repo only if you want legacy license XML stripped from that repo after activate.'
      + (showLicenseDontVerifyUi ? ' Or use the License tab checkbox for --dont-verify-cert (dev).' : '');
  } else if (op === 'license-refresh') {
    args.placeholder = showLicenseDontVerifyUi ? 'e.g. --dont-verify-cert' : '(optional args)';
    hint.textContent = 'Server auto-set to ' + (effectiveLicenseServerUrl || LIC_SERVER_URL) + '. No --repo required.'
      + (showLicenseDontVerifyUi ? ' Optional --dont-verify-cert for dev TLS.' : '');
  } else if (op === 'license-status') {
    args.placeholder = 'No extra args required';
    hint.textContent = 'Reads machine license cache (registry). No --repo needed.';
  } else if (op === 'license-clear-cache') {
    args.placeholder = 'No extra args required';
    hint.textContent = 'Clears local machine license cache (HKLM).';
  } else if (op === 'diag') {
    args.placeholder = 'e.g. vss --volume C:';
    hint.textContent = 'Use subcommand in args, for example: vss --volume C:';
  } else if (op === 'put-details') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo';
    hint.textContent = 'Refresh machine identity details in repo database.';
  } else if (op === 'get-details') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo';
    hint.textContent = 'Read repo details (includes stored BitLocker keys if present).';
  } else if (op === 'store-bitlocker') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo';
    hint.textContent = 'Collect BitLocker recovery keys from local drives and store in repo database.';
  } else if (op === 'plan-add') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo --name nightly --plan-type incremental --schedule-mode daily --schedule-time 02:00';
    hint.textContent = 'Create scheduled plan on agent (UTC schedule).';
  } else if (op === 'plan-update') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo --name nightly --schedule-mode weekly --schedule-time sun@02:00';
    hint.textContent = 'Update plan schedule or settings on agent.';
  } else if (op === 'plan-delete') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo --name nightly';
    hint.textContent = 'Delete plan from agent repo.';
  } else if (op === 'plan-list') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo';
    hint.textContent = 'List plans and schedules on agent.';
  } else if (op === 'plan-run') {
    args.placeholder = 'e.g. --repo D:\\BSAFERepo --name nightly';
    hint.textContent = 'Run one plan immediately.';
  } else if (op === 'report-email-get') {
    args.placeholder = 'e.g. --telemetry';
    hint.textContent = 'Use --telemetry for parseable output. Or use Report email section below.';
  } else if (op === 'report-email-set') {
    args.placeholder = 'e.g. --report-email-to admin@example.com --report-smtp-host smtp.office365.com --report-smtp-port 587 --report-smtp-use-tls';
    hint.textContent = 'Required: --report-email-to, --report-smtp-host. Optional: --report-email-from, --report-smtp-port, --report-smtp-use-tls/--report-smtp-no-tls, --report-smtp-user, --report-smtp-password, --report-smtp-auth [password|oauth2], --report-smtp-oauth-provider [microsoft|google], --report-smtp-oauth-client-id, --report-smtp-oauth-client-secret, --report-smtp-oauth-tenant-id.';
  } else if (op === 'report-email-clear') {
    args.placeholder = 'No args';
    hint.textContent = 'Removes report email config from registry.';
  } else if (op === 'report-email-test') {
    args.placeholder = 'No args';
    hint.textContent = 'Sends test email using saved settings. Check Command Queue for result.';
  } else {
    args.placeholder = 'e.g. --latest';
    hint.textContent = '';
  }
}

// ---------------------------------------------------------------------------
// User management
// ---------------------------------------------------------------------------
async function loadUsers() {
  var res = await api('GET', '/auth/users');
  if (!res.ok) return;
  var users = res.data || [];
  var h = '<table><thead><tr><th>Username</th><th>Role</th><th>Machine Scope</th><th>Group Scope</th><th>Created</th><th>Last Login</th><th>Actions</th></tr></thead><tbody>';
  for (var i = 0; i < users.length; i++) {
    var u = users[i];
    var unameSafe = jsAttrString(u.username);
    h += '<tr><td>' + escHtml(u.username) + '</td><td>' + escHtml(u.role) + '</td><td>' + escHtml(u.scopeMachines || '-') + '</td><td>' + escHtml(u.scopeGroups || '-') + '</td><td>' + fmtTs(u.created) + '</td><td>' + fmtTs(u.lastLogin) + '</td><td>';
    if (u.username !== 'admin' || users.filter(function (x) { return x.role === 'admin'; }).length > 1)
      h += '<button class="btn btn-danger btn-sm" onclick="delUser(\'' + unameSafe + '\')">Delete</button> ';
    h += '<button class="btn btn-ghost btn-sm" onclick="resetPw(\'' + unameSafe + '\')">Reset PW</button>';
    h += '</td></tr>';
  }
  h += '</tbody></table>';
  document.getElementById('userTableWrap').innerHTML = h;
}

async function addUser() {
  var u = document.getElementById('newUser').value.trim();
  var p = document.getElementById('newUserPw').value;
  var r = document.getElementById('newUserRole').value;
  var sm = document.getElementById('newUserScopeMachines').value.trim();
  var sg = document.getElementById('newUserScopeGroups').value.trim();
  if (!u || !p) { umsg('Username and password required.', 'err'); return; }
  if (p.length < 8) { umsg('Password must be at least 8 characters.', 'err'); return; }
  var res = await api('POST', '/auth/users', { username: u, password: p, role: r, scopeMachines: sm, scopeGroups: sg });
  if (!res.ok) { umsg(res.error || 'Failed.', 'err'); return; }
  umsg('User added.', 'ok');
  document.getElementById('newUser').value = '';
  document.getElementById('newUserPw').value = '';
  document.getElementById('newUserScopeMachines').value = '';
  document.getElementById('newUserScopeGroups').value = '';
  loadUsers();
}

async function delUser(name) {
  if (!confirm('Delete user "' + name + '"?')) return;
  var reqId = mkReqId();
  var res = await api('DELETE', '/auth/users/' + encodeURIComponent(name));
  if (!res.ok) { umsg((res.error || 'Failed.') + ' (req ' + reqId + ')', 'err'); return; }
  umsg('Deleted (req ' + ((res.data && res.data.requestId) || reqId) + ').', 'ok');
  loadUsers();
}

async function resetPw(name) {
  var np = prompt('New password for ' + name + ':');
  if (!np) return;
  var reqId = mkReqId();
  var res = await api('POST', '/auth/users/' + encodeURIComponent(name) + '/reset-password', { newPassword: np });
  if (!res.ok) { umsg((res.error || 'Failed.') + ' (req ' + reqId + ')', 'err'); return; }
  umsg('Password reset (req ' + ((res.data && res.data.requestId) || reqId) + ').', 'ok');
}

function umsg(m, t) {
  document.getElementById('userMsg').innerHTML = '<div class="msg-' + (t === 'ok' ? 'ok' : 'err') + '">' + escHtml(String(m == null ? '' : m)) + '</div>';
}

async function changeMyPw() {
  var cur = document.getElementById('cpCur').value;
  var np = document.getElementById('cpNew').value;
  var nc = document.getElementById('cpConf').value;
  if (!cur || !np) { document.getElementById('cpMsg').innerHTML = '<div class="msg-err">Fill all fields.</div>'; return; }
  if (np !== nc) { document.getElementById('cpMsg').innerHTML = '<div class="msg-err">Passwords do not match.</div>'; return; }
  if (np.length < 8) { document.getElementById('cpMsg').innerHTML = '<div class="msg-err">Min 8 characters.</div>'; return; }
  var res = await api('POST', '/auth/change-password', { currentPassword: cur, newPassword: np });
  if (!res.ok) { document.getElementById('cpMsg').innerHTML = '<div class="msg-err">' + (res.error || 'Failed.') + '</div>'; return; }
  document.getElementById('cpMsg').innerHTML = '<div class="msg-ok">Password changed.</div>';
  document.getElementById('cpCur').value = '';
  document.getElementById('cpNew').value = '';
  document.getElementById('cpConf').value = '';
}

// ---------------------------------------------------------------------------
// Group management (manager-only sites; reserved name "default")
// ---------------------------------------------------------------------------
function siteDisplayName(name) {
  var n = String(name || '');
  return n.toLowerCase() === 'default' ? 'Default' : n;
}

function isDefaultSiteName(name) {
  return String(name || '').toLowerCase() === 'default';
}

async function loadGroups() {
  var res = await api('GET', API + '/groups');
  if (!res.ok) {
    groups = [];
    var wrap = document.getElementById('groupTableWrap');
    if (wrap) wrap.innerHTML = '<div class="empty" style="padding:1rem">' + escHtml(res.error || 'Could not load sites.') + '</div>';
    return;
  }
  groups = res.data || [];
  var canEdit = canManageSites();
  var h = '';
  if (!groups.length) {
    h = '<div class="empty" style="padding:1rem">No sites visible (or none defined).</div>';
  } else {
    h = '<table><thead><tr><th>Site</th><th>Description</th><th>Servers</th>' + (canEdit ? '<th>Actions</th>' : '') + '</tr></thead><tbody>';
    for (var i = 0; i < groups.length; i++) {
      var g = groups[i];
      var machines = g.machines || [];
      var mHtml = '-';
      if (machines.length) {
        mHtml = machines.map(function (m) {
          var mEnc = encodeURIComponent(m), gEnc = encodeURIComponent(g.name);
          var rm = !canEdit || isDefaultSiteName(g.name)
            ? ''
            : (' <button class="btn btn-danger btn-sm" onclick="delGroupMemberByEnc(\'' + gEnc + '\',\'' + mEnc + '\')">x</button>');
          return '<span style="display:inline-flex;align-items:center;gap:.35rem;margin-right:.4rem">' + escHtml(m) + rm + '</span>';
        }).join('');
      }
      var gEnc = encodeURIComponent(g.name);
      var delCell = '';
      if (canEdit) {
        delCell = isDefaultSiteName(g.name)
          ? '<span class="detail" style="font-size:.85rem">Built-in</span>'
          : ('<button class="btn btn-danger btn-sm" onclick="delGroupByEnc(\'' + gEnc + '\')">Delete Site</button>');
      }
      h += '<tr><td>' + escHtml(siteDisplayName(g.name)) + '</td><td>' + escHtml(g.description || '') + '</td><td>' + mHtml + '</td>'
        + (canEdit ? '<td>' + delCell + '</td>' : '') + '</tr>';
    }
    h += '</tbody></table>';
  }
  document.getElementById('groupTableWrap').innerHTML = h;
}

async function addGroup() {
  var name = document.getElementById('newGroupName').value.trim();
  var description = document.getElementById('newGroupDesc').value.trim();
  if (!name) { umsg('Site name required.', 'err'); return; }
  if (name.toLowerCase() === 'default') { umsg('The name "default" is reserved for the built-in site.', 'err'); return; }
  var res = await api('POST', API + '/groups', { name: name, description: description });
  if (!res.ok) { umsg(res.error || 'Site update failed.', 'err'); return; }
  umsg('Site saved.', 'ok');
  loadGroups();
}

async function addGroupMember() {
  var group = document.getElementById('newGroupMemberGroup').value.trim();
  var machine = document.getElementById('newGroupMemberMachine').value.trim();
  if (!group || !machine) { umsg('Site and machine name are required.', 'err'); return; }
  var res = await api('POST', API + '/groups/memberships', { group: group, machine: machine });
  if (!res.ok) { umsg(res.error || 'Could not move server to that site.', 'err'); return; }
  umsg(isDefaultSiteName(group) ? 'Server moved back to Default.' : 'Server moved to site.', 'ok');
  loadGroups();
}

async function delGroup(name) {
  if (isDefaultSiteName(name)) { umsg('The default site cannot be deleted.', 'err'); return; }
  if (!confirm('Delete site "' + siteDisplayName(name) + '" and remove all server assignments to it?')) return;
  var res = await api('DELETE', API + '/groups?name=' + encodeURIComponent(name));
  if (!res.ok) { umsg(res.error || 'Delete failed.', 'err'); return; }
  umsg('Site deleted.', 'ok');
  loadGroups();
}
function delGroupByEnc(nameEnc) { return delGroup(decodeURIComponent(nameEnc || '')); }

async function delGroupMember(group, machine) {
  if (!group || !machine) return;
  if (isDefaultSiteName(group)) {
    umsg('Move the server to another site instead of removing it from Default.', 'err');
    return;
  }
  if (!confirm('Remove "' + machine + '" from site "' + siteDisplayName(group) + '"? It will return to Default.')) return;
  var res = await api('DELETE', API + '/groups/memberships?group=' + encodeURIComponent(group) + '&machine=' + encodeURIComponent(machine));
  if (!res.ok) { umsg(res.error || 'Update failed.', 'err'); return; }
  umsg('Server returned to Default.', 'ok');
  loadGroups();
}
function delGroupMemberByEnc(groupEnc, machineEnc) {
  return delGroupMember(decodeURIComponent(groupEnc || ''), decodeURIComponent(machineEnc || ''));
}

// ---------------------------------------------------------------------------
// Bulk actions
// ---------------------------------------------------------------------------
function toggleAgentSelect(machine, plan) {
  var key = machine + '||' + (plan || 'default');
  if (selectedAgents.has(key)) {
    selectedAgents.delete(key);
  } else {
    selectedAgents.add(key);
  }
  updateBulkBar();
  renderAgents();
}

function clearBulk() {
  selectedAgents.clear();
  updateBulkBar();
  renderAgents();
}

function updateBulkBar() {
  var bar = document.getElementById('bulkBar');
  var countEl = document.getElementById('bulkCount');
  if (!bar) return;
  if (selectedAgents.size === 0) {
    bar.style.display = 'none';
  } else {
    bar.style.display = '';
    if (countEl) countEl.textContent = selectedAgents.size + ' selected';
  }
}

async function bulkCommand(op) {
  if (selectedAgents.size === 0) return;
  if (!confirm('Send "' + op + '" to ' + selectedAgents.size + ' agents?')) return;
  var sent = 0, failed = 0;
  var entries = Array.from(selectedAgents);
  for (var i = 0; i < entries.length; i++) {
    var parts = entries[i].split('||');
    var machine = parts[0];
    var plan = parts[1] || 'default';
    var res = await api('POST', API + '/commands', { machine: machine, plan_name: plan, command: op, args: '', schedule_utc: '' });
    if (res.ok) sent++; else failed++;
  }
  showToast('Bulk ' + op + ': ' + sent + ' queued, ' + failed + ' failed', failed ? 'warning' : 'success');
  clearBulk();
  refresh();
}

// ---------------------------------------------------------------------------
// Settings / licensing portal panel
// ---------------------------------------------------------------------------
async function loadPortalPanel() {
  await loadSettings();
}

function goToPortalTab(ev) {
  if (ev) ev.preventDefault();
  var nav = document.querySelector('.sidebar-nav a[data-panel="portal"]');
  showTab('portal', nav || null);
}

function updatePortalTopbarIndicator() {
  var el = document.getElementById('topbarPortalChip');
  if (!el) return;
  if (portalJwtConfigured) {
    el.classList.remove('topbar-portal-off');
    el.classList.add('topbar-portal-on');
    el.setAttribute('aria-label', 'Licensing portal: connected. Click to open.');
    var dot = el.querySelector('.topbar-portal-dot');
    var lab = el.querySelector('.topbar-portal-label');
    if (dot) dot.classList.remove('off');
    if (lab) lab.textContent = 'Licensing linked';
  } else {
    el.classList.remove('topbar-portal-on');
    el.classList.add('topbar-portal-off');
    el.setAttribute('aria-label', 'Licensing portal: not connected. Click to connect.');
    var dot2 = el.querySelector('.topbar-portal-dot');
    var lab2 = el.querySelector('.topbar-portal-label');
    if (dot2) dot2.classList.add('off');
    if (lab2) lab2.textContent = 'Licensing not linked';
  }
}

function initDisplayLocaleControl() {
  var sel = document.getElementById('settingsDisplayLocale');
  if (!sel) return;
  try {
    sel.value = localStorage.getItem('bsafe-display-locale') || '';
  } catch (_) {
    sel.value = '';
  }
  sel.addEventListener('change', function () {
    try {
      var v = (sel.value || '').trim();
      if (!v) localStorage.removeItem('bsafe-display-locale');
      else localStorage.setItem('bsafe-display-locale', v);
    } catch (_) {}
    refresh();
    showToast('Date and time format updated', 'success');
  });
}

async function loadSettings() {
  var res = await api('GET', API + '/settings');
  if (res.ok && res.data) {
    var s = res.data;
    var apiKeyEl = document.getElementById('settingsApiKey');
    var joinCmdEl = document.getElementById('settingsJoinCmd');
    var versionEl = document.getElementById('settingsVersion');
    var dataDirEl = document.getElementById('settingsDataDir');
    var tlsEl = document.getElementById('settingsTls');
    var agentCountEl = document.getElementById('settingsAgentCount');
    var displayedKey = (managerCfg && managerCfg.apiKey)
      ? managerCfg.apiKey
      : (s.apiKeyMasked || s.apiKey || '');
    if (apiKeyEl) apiKeyEl.value = displayedKey;
    var proto = s.tls ? 'https' : 'http';
    var joinKey = (managerCfg && managerCfg.apiKey)
      ? managerCfg.apiKey
      : '<api-key>';
    if (joinCmdEl) joinCmdEl.value = 'bsafe set-server --server-url ' + proto + '://<host>:' + (s.port || '') + ' --api-key ' + joinKey;
    if (versionEl) versionEl.value = s.version || '-';
    if (dataDirEl) dataDirEl.value = s.dataDir || '-';
    if (tlsEl) tlsEl.value = s.tls ? 'Enabled' : 'Disabled';
    if (agentCountEl) agentCountEl.value = String(s.agentCount || 0);
    var localeEl = document.getElementById('settingsDisplayLocale');
    if (localeEl) {
      try {
        localeEl.value = localStorage.getItem('bsafe-display-locale') || '';
      } catch (_) {
        localeEl.value = '';
      }
    }
    if (!managerCfg) {
      managerCfg = { apiKeyMasked: s.apiKeyMasked || '', apiKeyLength: s.apiKeyLength || 0 };
    } else if (!managerCfg.apiKeyMasked && s.apiKeyMasked) {
      managerCfg.apiKeyMasked = s.apiKeyMasked;
      managerCfg.apiKeyLength = s.apiKeyLength || managerCfg.apiKeyLength || 0;
    }
    var sidebarVer = document.getElementById('sidebarVer');
    if (sidebarVer && s.version) sidebarVer.textContent = 'v' + s.version;

    var pBase = document.getElementById('settingsPortalBaseUrl');
    var pApp = document.getElementById('settingsManagerAppId');
    var pKey = document.getElementById('settingsManagerKey');
    var linkAcct = document.getElementById('linkPortalAccount');
    if (pBase) pBase.value = (s.portalBaseUrl || '').trim() || LIC_SERVER_URL;
    if (pApp) pApp.value = (s.managerAppId || '').trim();
    if (pKey) pKey.value = '';
    if (linkAcct) {
      var accountUrl = safePortalAccountUrl(s.portalBaseUrl, LIC_SERVER_URL);
      if (accountUrl) linkAcct.href = accountUrl;
      else linkAcct.removeAttribute('href');
    }
    effectiveLicenseServerUrl = safePortalBaseUrl(s.portalBaseUrl, LIC_SERVER_URL) || LIC_SERVER_URL;
    portalJwtConfigured = !!s.portalJwtConfigured;
    showLicenseDontVerifyUi = !!s.showLicenseDontVerifyCert;
    applyLicenseDontVerifyVisibilityFromSettings();
    updateLicServerUrlDisplay();
    updatePortalTopbarIndicator();
    if (!portalJwtConfigured) {
      portalAccountLicenses = [];
    }
    var ov = document.getElementById('portalOverviewBox');
    if (ov && !ov.dataset.sticky) ov.innerHTML = '';
    if (s.portalJwtConfigured) await refreshPortalOverview();
    else rebuildLicKeyPortalSelect();
  }
}

function portalOverviewHtml(data) {
  if (!data || typeof data !== 'object') return '<div class="empty">No data.</div>';
  var prof = data.profile || {};
  var email = escHtml(prof.email || '');
  var fullName = escHtml(prof.full_name || prof.fullName || '');
  var company = escHtml(prof.company_name || prof.companyName || '');
  var licenses = data.licenses || [];
  var licKeyById = {};
  for (var lix = 0; lix < licenses.length; lix++) {
    var L0 = licenses[lix];
    if (L0 && L0.id) licKeyById[L0.id] = String(L0.licenseKey || '').trim();
  }
  var machines = data.machines || [];
  var h = '<div style="margin-bottom:.5rem"><strong>Account</strong> ';
  if (fullName) h += fullName + ' | ';
  h += email;
  if (company) h += ' | ' + company;
  h += '</div>';
  h += '<div style="margin-bottom:.35rem"><strong>Licenses</strong> (' + licenses.length + ')</div>';
  if (!licenses.length) h += '<div class="empty" style="margin:.25rem 0">None</div>';
  else {
    h += '<table><thead><tr><th>Plan</th><th>Seats</th><th>Status</th><th>Expires</th></tr></thead><tbody>';
    for (var i = 0; i < licenses.length; i++) {
      var L = licenses[i];
      h += '<tr><td>' + escHtml(L.planName || L.planId || '') + '</td><td>' + escHtml(String(L.seatLimit != null ? L.seatLimit : '')) + '</td><td>' + escHtml(L.status || '') + '</td><td>' + escHtml(L.expiresAt || '') + '</td></tr>';
    }
    h += '</tbody></table>';
  }
  h += '<div style="margin:.5rem 0 .35rem"><strong>Activations</strong> (' + machines.length + ')</div>';
  if (!machines.length) h += '<div class="empty" style="margin:.25rem 0">None</div>';
  else {
    h += '<table><thead><tr><th>Machine</th><th>Machine ID</th><th>License</th><th>Last seen</th><th></th></tr></thead><tbody>';
    for (var j = 0; j < machines.length; j++) {
      var M = machines[j];
      var lk = String(M.licenseKey || licKeyById[M.licenseId] || '').trim();
      var planForMachine = '';
      for (var px = 0; px < licenses.length; px++) {
        if ((licenses[px].id || '') === (M.licenseId || '')) {
          planForMachine = licenses[px].planName || licenses[px].planId || '';
          break;
        }
      }
      var seen = M.lastSeenAt ? fmtTs(M.lastSeenAt) : '';
      h += '<tr><td>' + escHtml(M.machineName || M.machineId || '') + '</td>';
      h += '<td><code style="font-size:.78rem">' + escHtml(M.machineId || '') + '</code></td>';
      h += '<td>' + escHtml(planForMachine) + '</td><td>' + escHtml(seen) + '</td><td>';
      if (lk) {
        h += '<button type="button" class="btn btn-outline-danger btn-sm" onclick="portalRevokeMachine(this)" data-lk="' + escHtml(lk) + '" data-mid="' + escHtml(M.machineId || '') + '">Revoke</button>';
      } else {
        h += '<span class="detail"> - </span>';
      }
      h += '</td></tr>';
    }
    h += '</tbody></table>';
  }
  h += '<p class="detail" style="margin:.65rem 0 0">Agents: <strong>License</strong> tab → pick a portal license, or enter a key manually if the site is unreachable. Recovery and restore do not require a separate token; use the BSAFE Recovery build or read-only commands against an existing repo.</p>';
  return h;
}

async function savePortalSettings() {
  var pBase = document.getElementById('settingsPortalBaseUrl');
  var pApp = document.getElementById('settingsManagerAppId');
  var pKey = document.getElementById('settingsManagerKey');
  var base = (pBase && pBase.value) ? pBase.value.trim() : '';
  var appId = (pApp && pApp.value) ? pApp.value.trim() : '';
  var key = (pKey && pKey.value) ? pKey.value.trim() : '';
  if (!base) { showToast('Licensing site URL is required', 'error'); return; }
  if (key.indexOf('bsm_') === 0 && !appId) {
    showToast('Paste the manager app ID (bsapp_...) as well as the manager key.', 'error');
    return;
  }
  var body = { portalBaseUrl: base };
  if (appId) body.managerAppId = appId;
  if (key) body.managerKey = key;
  var res = await api('POST', API + '/settings', body);
  if (!res.ok) { showToast(res.error || 'Save failed', 'error'); return; }
  if (res.data && res.data.portalLabelSyncError) {
    showToast('Saved; note: ' + res.data.portalLabelSyncError, 'warning');
  } else {
    showToast('Licensing connection saved', 'success');
  }
  if (pKey) pKey.value = '';
  var ov = document.getElementById('portalOverviewBox');
  if (ov) ov.dataset.sticky = '';
  await loadSettings();
}

async function disconnectPortal() {
  var res = await api('POST', API + '/settings', { clearPortalJwt: true });
  if (!res.ok) { showToast(res.error || 'Disconnect failed', 'error'); return; }
  showToast('Licensing connection removed from server', 'success');
  portalAccountLicenses = [];
  var ov = document.getElementById('portalOverviewBox');
  if (ov) { ov.innerHTML = ''; ov.dataset.sticky = ''; }
  await loadSettings();
}

async function portalRevokeMachine(btn) {
  if (!btn) return;
  var lk = String(btn.getAttribute('data-lk') || '').trim();
  var mid = String(btn.getAttribute('data-mid') || '').trim();
  if (!lk || !mid) return;
  if (!confirm('Revoke this activation on the licensing server for machine ID ' + mid + '? The agent must activate again to use that license.')) return;
  btn.disabled = true;
  var opts = { method: 'POST', headers: { 'Content-Type': 'application/json' } };
  if (csrfToken) opts.headers['X-CSRF-Token'] = csrfToken;
  opts.body = JSON.stringify({ licenseKey: lk, machineId: mid });
  try {
    var r = await fetch(API + '/licensing/portal-revoke-activation', opts);
    if (r.status === 401) {
      window.location.href = '/login';
      return;
    }
    if (!r.ok) {
      var msg = 'Revoke failed';
      try {
        var j = await r.json();
        if (j && j.error) msg = j.error;
      } catch (_) {
        msg = 'HTTP ' + r.status;
      }
      showToast(msg, 'error');
      return;
    }
    showToast('Activation revoked on licensing server', 'success');
    await refreshPortalOverview();
  } catch (e) {
    showToast(e.message || 'Revoke failed', 'error');
  } finally {
    btn.disabled = false;
  }
}

function updateLicServerUrlDisplay() {
  var el = document.getElementById('licServerUrlDisplay');
  if (el) el.textContent = effectiveLicenseServerUrl || LIC_SERVER_URL;
}

function rebuildLicKeyPortalSelect() {
  var row = document.getElementById('licKeyPortalRow');
  var sel = document.getElementById('licKeyPortalSelect');
  if (!sel) return;
  if (!portalJwtConfigured) {
    if (row) row.style.display = 'none';
    return;
  }
  if (row) row.style.display = '';
  var prev = String(sel.value || '').trim();
  sel.innerHTML = '';
  var placeholder = document.createElement('option');
  placeholder.value = '';
  placeholder.textContent = 'Select a license from your account...';
  sel.appendChild(placeholder);
  var list = portalAccountLicenses || [];
  for (var i = 0; i < list.length; i++) {
    var L = list[i];
    if ((L.status || '') !== 'active') continue;
    var ak = String(L.licenseKey || '').trim();
    if (!ak) continue;
    var opt = document.createElement('option');
    opt.value = ak;
    opt.textContent = (L.planName || L.planId || 'License') + ' | ' + ak.slice(0, 14) + '...';
    sel.appendChild(opt);
  }
  if (sel.options.length === 1) {
    placeholder.textContent = 'No licenses loaded - open Settings and click Refresh overview (or type the key below)';
  }
  if (prev) {
    for (var j = 0; j < sel.options.length; j++) {
      if (sel.options[j].value === prev) {
        sel.selectedIndex = j;
        break;
      }
    }
  }
  if (sel.dataset.bound !== '1') {
    sel.dataset.bound = '1';
    sel.addEventListener('change', function () {
      var v = String(sel.value || '').trim();
      var inp = document.getElementById('licKey');
      if (v && inp) inp.value = v;
    });
  }
}

async function refreshPortalOverview() {
  var ov = document.getElementById('portalOverviewBox');
  if (!ov) return;
  ov.innerHTML = '<div class="empty">Loading...</div>';
  var res = await api('GET', API + '/licensing/portal-overview');
  if (!res.ok) {
    ov.innerHTML = '<div class="empty">' + escHtml(res.error || 'Could not load overview') + '</div>';
    ov.dataset.sticky = '1';
    rebuildLicKeyPortalSelect();
    return;
  }
  portalAccountLicenses = (res.data && res.data.licenses && Array.isArray(res.data.licenses)) ? res.data.licenses : [];
  ov.innerHTML = portalOverviewHtml(res.data);
  ov.dataset.sticky = '1';
  rebuildLicKeyPortalSelect();
  updateLicServerUrlDisplay();
}

// ---------------------------------------------------------------------------
// Audit log
// ---------------------------------------------------------------------------
async function loadAuditLog() {
  var res = await api('GET', API + '/audit');
  var el = document.getElementById('auditTable');
  if (!el) return;
  if (!res.ok) { el.innerHTML = '<div class="empty">Unable to load audit log.</div>'; return; }
  var entries = res.data || [];
  if (!entries.length) { el.innerHTML = '<div class="empty">No audit entries.</div>'; return; }
  entries.reverse();
  var h = '<table><thead><tr><th>Time</th><th>User</th><th>Action</th><th>Target</th><th>Outcome</th><th>Request</th><th>Details</th></tr></thead><tbody>';
  for (var i = 0; i < entries.length; i++) {
    var e = entries[i];
    h += '<tr><td>' + fmtTs(e.ts || '') + '</td><td>' + escHtml(e.actor || '') + '</td><td>' + escHtml(e.action || '') + '</td><td>' + escHtml(e.target || '') + '</td><td>' + auditOutcomeBadge(e.outcome || 'info') + '</td><td style="font-size:.76rem">' + escHtml(e.request_id || '') + '</td><td style="font-size:.78rem;max-width:320px">' + detailCell('audit-' + i, e.detail || '') + '</td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

// ---------------------------------------------------------------------------
// Export reports to CSV
// ---------------------------------------------------------------------------
function exportReports() {
  if (!reports.length) { showToast('No reports to export', 'info'); return; }
  var list = reportsMatchingTableFilter();
  if (!list.length) {
    showToast(reportResultFilter ? 'No reports match the current filter; nothing to export' : 'No reports to export', 'info');
    return;
  }
  var headers = ['finished', 'operation', 'result', 'machine', 'volume', 'duration_seconds', 'bytes_processed', 'manifest', 'error'];
  var csvRows = [headers.join(',')];
  for (var i = 0; i < list.length; i++) {
    var r = list[i];
    var row = headers.map(function (h) {
      var v = String(r[h] == null ? '' : r[h]);
      if (v.indexOf(',') >= 0 || v.indexOf('"') >= 0 || v.indexOf('\n') >= 0) {
        return '"' + v.replace(/"/g, '""') + '"';
      }
      return v;
    });
    csvRows.push(row.join(','));
  }
  var blob = new Blob([csvRows.join('\n')], { type: 'text/csv' });
  var url = URL.createObjectURL(blob);
  var a = document.createElement('a');
  a.href = url;
  var day = new Date().toISOString().slice(0, 10);
  a.download = 'bsafe-reports' + (reportResultFilter ? '-' + reportResultFilter : '') + '-' + day + '.csv';
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
  URL.revokeObjectURL(url);
  showToast('Exported ' + list.length + ' report' + (list.length === 1 ? '' : 's') + (reportResultFilter ? ' (filtered)' : ''), 'success');
}

// ---------------------------------------------------------------------------
// Search helpers
// ---------------------------------------------------------------------------
function clearAgentSearch() {
  agentSearchTerm = '';
  var el = document.getElementById('agentSearch');
  if (el) el.value = '';
  renderAgents();
}
function clearMachineSearch() {
  machineSearchTerm = '';
  var el = document.getElementById('machineSearch');
  if (el) el.value = '';
  renderMachines();
}

// ---------------------------------------------------------------------------
// Manager config loader
// ---------------------------------------------------------------------------
async function loadManagerConfig() {
  if (!canOperateAgents()) return;
  var res = await api('GET', API + '/manager/config');
  if (!res.ok) return;
  managerCfg = res.data;
  renderManagerSetup();
}

// ---------------------------------------------------------------------------
// Session, refresh, init
// ---------------------------------------------------------------------------
async function checkSession() {
  try {
    var r = await fetch('/auth/me');
    if (!r.ok) { window.location.href = '/login'; return; }
    var j = await r.json();
    currentUser = j.username;
    currentRole = j.role;
    if (j.csrfToken) csrfToken = j.csrfToken;
    document.getElementById('userInfo').textContent = j.username + ' (' + j.role + ')';
    if (canManageUsers()) {
      var navUsers = document.getElementById('navUsers');
      if (navUsers) navUsers.style.display = '';
    }
    var navAudit = document.getElementById('navAudit');
    if (navAudit && (canManageUsers() || currentRole === 'auditor')) navAudit.style.display = '';
    var navPortal = document.querySelector('.sidebar-nav a[data-panel="portal"]');
    if (navPortal) navPortal.style.display = canOperateAgents() ? '' : 'none';
    var portalChip = document.getElementById('topbarPortalChip');
    if (portalChip) portalChip.style.display = canOperateAgents() ? '' : 'none';
    if (canOperateAgents()) loadManagerConfig();
  } catch (e) {
    window.location.href = '/login';
  }
}

function doLogout() {
  var hdrs = {};
  if (csrfToken) hdrs['X-CSRF-Token'] = csrfToken;
  fetch('/auth/logout', { method: 'POST', headers: hdrs }).finally(function () { window.location.href = '/login'; });
}

var _refreshTimer = null;
function debouncedRefresh() {
  if (_refreshTimer) clearTimeout(_refreshTimer);
  _refreshTimer = setTimeout(function () { _refreshTimer = null; refresh(); }, 500);
}

async function refresh() {
  try {
    var info = document.getElementById('refreshInfo');
    if (info) info.textContent = 'Refreshing...';
    if (canOperateAgents() && !managerCfg) loadManagerConfig();
    var results = await Promise.all([
      api('GET', API + '/reports'),
      api('GET', API + '/agents'),
      api('GET', API + '/activity'),
      api('GET', API + '/agent_logs')
    ]);
    if (results[0].ok) reports = results[0].data || [];
    if (results[1].ok) agents = results[1].data || [];
    if (results[2].ok) activities = results[2].data || [];
    if (results[3].ok) agentLogs = Array.isArray(results[3].data) ? results[3].data : [];
    if (results[1].ok && canOperateAgents() && agents.length) {
      var prefetchCap = 32;
      for (var agi = 0; agi < agents.length && agi < prefetchCap; agi++) {
        prefetchAgentDiskVolumes(agents[agi].machine);
      }
    }
    renderSummary();
    renderActivity();
    renderAgents();
    renderMachines();
    renderTable();
    if (selMachine) { renderMachinePanel(); loadMachineCommands(); }
    var cmdPanel = document.getElementById('panelCommands');
    if (cmdPanel && cmdPanel.classList.contains('active')) loadScheduledJobs();
    if (info) {
      if (dashWsReady) {
        info.textContent = 'Synced ' + fmtNowTime() + ' - live WebSocket (activity & reports push)';
      } else {
        info.textContent = 'Updated ' + fmtNowTime() + ' (polling - WebSocket offline)';
      }
    }
  } catch (e) {
    var info = document.getElementById('refreshInfo');
    if (info) info.textContent = 'Error: ' + (e.message || e);
  }
}

/** Ask every registered agent to push heartbeat, activity, and last backup status. */
async function probeFleetStatus() {
  if (!canOperateAgents()) return;
  var info = document.getElementById('refreshInfo');
  if (info) info.textContent = 'Probing agents for latest status...';
  try {
    var r = await api('POST', API + '/fleet/probe', {});
    if (r.ok && info) {
      var d = r.data || {};
      var ws = d.ws_pushed != null ? d.ws_pushed : 0;
      var http = d.http_flagged != null ? d.http_flagged : 0;
      info.textContent = 'Probing ' + (d.machines || agents.length) + ' agent(s) (' + ws + ' live, ' + http + ' on next heartbeat)';
    }
  } catch (e) {
    if (info) info.textContent = 'Probe failed: ' + (e.message || e);
  }
}

// ---------------------------------------------------------------------------
// Password toggle init
// ---------------------------------------------------------------------------
function initPwToggles() {
  var eyeOn = '<svg class="pw-icon-on" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>';
  var eyeOff = '<svg class="pw-icon-off" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0112 20c-7 0-11-8-11-8a18.45 18.45 0 015.06-5.94M9.9 4.24A9.12 9.12 0 0112 4c7 0 11 8 11 8a18.5 18.5 0 01-2.16 3.19m-6.72-1.07a3 3 0 11-4.24-4.24"/><line x1="1" y1="1" x2="23" y2="23"/></svg>';
  document.querySelectorAll('.pw-wrap').forEach(function (w) {
    if (w.querySelector('.pw-toggle-btn')) return;
    var inp = w.querySelector('input[type="password"]');
    if (!inp) return;
    var b = document.createElement('button');
    b.type = 'button';
    b.className = 'pw-toggle-btn';
    b.setAttribute('aria-label', 'Show password');
    b.setAttribute('title', 'Show password');
    b.innerHTML = eyeOn + eyeOff;
    b.onclick = function () {
      var vis = inp.type === 'text';
      inp.type = vis ? 'password' : 'text';
      w.classList.toggle('pw-visible', !vis);
      b.setAttribute('aria-label', vis ? 'Show password' : 'Hide password');
      b.setAttribute('title', vis ? 'Show password' : 'Hide password');
    };
    w.appendChild(b);
  });
}

// ---------------------------------------------------------------------------
// Global search
// ---------------------------------------------------------------------------
function setupMachineOverviewCardNav() {
  var mic = document.getElementById('machInfoCards');
  if (!mic || mic.dataset.overviewNavBound) return;
  mic.dataset.overviewNavBound = '1';
  mic.addEventListener('click', function (e) {
    var c = e.target && e.target.closest && e.target.closest('.card-metric-link');
    if (!c || !mic.contains(c)) return;
    var t = c.getAttribute('data-mtab-goto');
    if (t) showMachineTabFromOverview(t);
  });
  mic.addEventListener('keydown', function (e) {
    if (e.key !== 'Enter' && e.key !== ' ') return;
    var c = e.target && e.target.closest && e.target.closest('.card-metric-link');
    if (!c || !mic.contains(c)) return;
    e.preventDefault();
    var t = c.getAttribute('data-mtab-goto');
    if (t) showMachineTabFromOverview(t);
  });
}

function setupGlobalSearch() {
  var gs = document.getElementById('globalSearch');
  if (!gs) return;
  gs.addEventListener('input', function () {
    var v = gs.value.trim();
    agentSearchTerm = v;
    machineSearchTerm = v;
    var agentEl = document.getElementById('agentSearch');
    var machineEl = document.getElementById('machineSearch');
    if (agentEl) agentEl.value = v;
    if (machineEl) machineEl.value = v;
    renderAgents();
    renderMachines();
  });
}

// ---------------------------------------------------------------------------
// Init
// ---------------------------------------------------------------------------
(async function init() {
  var agentSearchEl = document.getElementById('agentSearch');
  if (agentSearchEl) agentSearchEl.addEventListener('input', function () { agentSearchTerm = agentSearchEl.value || ''; renderAgents(); });
  var machineSearchEl = document.getElementById('machineSearch');
  if (machineSearchEl) machineSearchEl.addEventListener('input', function () { machineSearchTerm = machineSearchEl.value || ''; renderMachines(); });

  setupGlobalSearch();
  setupDashboardMetricNav();
  setupMachineOverviewCardNav();
  updateCmdArgsHint();
  initPwToggles();
  initDisplayLocaleControl();
  await checkSession();
  if (canOperateAgents()) loadSettings();
  await refresh();
  if (canOperateAgents()) probeFleetStatus();
  // HTTP fallback only when dashboard WebSocket is down; live updates use WS push from the Manager process.
  setInterval(function () {
    if (dashWsReady) return;
    refresh();
  }, 10000);
  // Occasional full reconcile while connected (missed frames, new browser tab, etc.)
  setInterval(function () {
    if (!dashWsReady) return;
    refresh();
  }, 120000);

  dashWsConnect();
})();
