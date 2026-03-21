/* BSAFE Manager Dashboard - main application logic */
'use strict';

const API = '/api';
const LIC_SERVER_URL = 'https://www.bsafesoft.com';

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
      showToast('Permission denied', 'error');
      return { ok: false, data: data, status: 403, error: 'Forbidden' };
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
let managerCfg = null, currentUser = '', currentRole = '', selMachine = '', selPlan = '';
let agentSearchTerm = '', machineSearchTerm = '';
let selectedAgents = new Set();

let queueCommandInFlight = false;
let disconnectInFlight = false;
let commandPollHandle = null;
let schedEditCommandId = '';

// ---------------------------------------------------------------------------
// Helpers - identity / permissions
// ---------------------------------------------------------------------------
function mkReqId() {
  return 'req-' + Date.now().toString(36) + '-' + Math.random().toString(36).slice(2, 10);
}
function canManageUsers() { return currentRole === 'admin' || currentRole === 'superadmin'; }
function canOperateAgents() { return currentRole === 'admin' || currentRole === 'superadmin' || currentRole === 'operator'; }

// ---------------------------------------------------------------------------
// Helpers - formatting
// ---------------------------------------------------------------------------
function fmtTs(s) {
  if (!s) return '-';
  const iso = s.replace(/(\d{4}-\d{2}-\d{2})T(\d{2})-(\d{2})-(\d{2})Z/, '$1T$2:$3:$4Z');
  const d = new Date(iso);
  if (isNaN(d)) return s;
  return d.toLocaleString();
}
function fmtSize(b) {
  if (!b) return '-';
  const u = ['B', 'KB', 'MB', 'GB', 'TB'];
  let i = 0, v = b;
  while (v >= 1024 && i < 4) { v /= 1024; i++; }
  return i === 0 ? v + ' B' : v.toFixed(1) + ' ' + u[i];
}
function fmtDur(s) {
  if (!s) return '-';
  if (s < 60) return s + 's';
  if (s < 3600) return Math.floor(s / 60) + 'm ' + (s % 60) + 's';
  return Math.floor(s / 3600) + 'h ' + Math.floor((s % 3600) / 60) + 'm';
}

// ---------------------------------------------------------------------------
// Helpers - encoding / DOM
// ---------------------------------------------------------------------------
function escHtml(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) {
    return ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c];
  });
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
  var c = r === 'success' ? 'success' : r === 'warning' ? 'warning' : (r === 'cancelled' || r === 'expired') ? 'cancelled' : r === 'idle' || r === 'unknown' ? 'neutral' : 'failure';
  return '<span class="badge badge-' + c + '">' + r + '</span>';
}
function dot(r) {
  return r === 'success' ? 'dot-green' : r === 'warning' ? 'dot-yellow' : r === 'failure' ? 'dot-red' : r === 'cancelled' ? 'dot-yellow' : 'dot-gray';
}

function actForM(m, p) {
  p = p || '';
  var pn = normalizePlanName(p);
  return activities.filter(function (a) { return a.machine === m && (!p || normalizePlanName(a.plan_name) === pn); });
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
  var acts = actForM(m, p).filter(function (x) { return x.status !== 'running'; });
  if (acts.length) {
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
    var t = '<div class="status-line" style="color:var(--green)">' + run.operation.toUpperCase() + ' running';
    if (run.phase) t += ' (' + run.phase + ')';
    if (run.bytes_processed) t += ' - ' + fmtSize(run.bytes_processed);
    t += '</div>';
    if (run.progress_pct >= 0) t += '<div class="progress-bar" style="margin-top:4px"><div class="progress-fill" style="width:' + run.progress_pct + '%"></div></div>';
    return t;
  }
  var acts = actForM(m, p).filter(function (x) { return x.status !== 'running'; });
  if (acts.length) {
    var a = acts[0];
    var col = a.status === 'success' ? 'var(--green)' : a.status === 'failure' ? 'var(--red)' : 'var(--muted)';
    return '<div class="status-line" style="color:' + col + '">' + a.operation + ' ' + a.status + ' - ' + fmtTs(a.timestamp) + '</div>';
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
function agentOnlineBadge(a) {
  var st = agentHeartbeatState(a);
  if (st === 'online') return '<span class="badge badge-success" style="font-size:.65rem">online</span>';
  if (st === 'stale') return '<span class="badge badge-warning" style="font-size:.65rem">stale</span>';
  if (st === 'never') return '<span class="badge badge-neutral" style="font-size:.65rem">never seen</span>';
  return '<span class="badge badge-neutral" style="font-size:.65rem">offline - ' + fmtTs(a.last_seen) + '</span>';
}
function agentLicenseState(a) {
  var raw = String(a.license_state || '').toLowerCase();
  if (raw === 'active' || raw === 'inactive' || raw === 'expired' || raw === 'revoked') return raw;
  if (a.licensed === true) return 'active';
  if (a.licensed === false) return 'inactive';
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
// Render: summary cards
// ---------------------------------------------------------------------------
function renderSummary() {
  var el = document.getElementById('summaryCards');
  if (!el) return;
  var t = reports.length;
  var ok = reports.filter(function (r) { return r.result === 'success'; }).length;
  var warn = reports.filter(function (r) { return r.result === 'warning'; }).length;
  var fail = reports.filter(function (r) { return r.result === 'failure'; }).length;
  var mc = new Set(reports.map(function (r) { return r.machine; })).size;
  var run = activities.filter(function (a) { return a.status === 'running'; }).length;
  var onlineN = agents.filter(agentOnline).length;
  var rc = '';
  if (run > 0) rc = '<div class="card" style="border-color:var(--green)"><h3>Active Operations</h3><div class="value" style="color:var(--green)">' + run + '</div><div class="sub">Currently running</div></div>';
  var onSub = onlineN > 0 ? '<span style="color:var(--green)">' + onlineN + ' online</span>' : '<span style="color:var(--muted)">0 online</span>';
  el.innerHTML =
    '<div class="card"><h3>Registered Agents</h3><div class="value">' + agents.length + '</div><div class="sub">' + onSub + '</div></div>' + rc
    + '<div class="card"><h3>Total Reports</h3><div class="value">' + t + '</div></div>'
    + '<div class="card"><h3>Successful</h3><div class="value status-ok">' + ok + '</div></div>'
    + '<div class="card"><h3>Warnings</h3><div class="value status-warn">' + warn + '</div></div>'
    + '<div class="card"><h3>Failures</h3><div class="value status-fail">' + fail + '</div></div>'
    + '<div class="card"><h3>Reporting Machines</h3><div class="value">' + mc + '</div></div>';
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
    var blob = [a.machine, normalizePlanName(a.plan_name), a.repo, a.os, a.version, a.plan_type, a.license_state, (a.licensed === true ? 'licensed' : 'not licensed')].map(function (x) { return String(x || '').toLowerCase(); }).join(' ');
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
    var lr = reports.find(function (r) { return r.machine === a.machine && (r.plan_name || 'default') === plan; });
    var hb = agentHeartbeatState(a);
    var on = hb === 'online';
    var licenseState = agentLicenseState(a);
    var licenseDetailText = licenseState === 'active'
      ? ('License: ACTIVE' + (a.license_plan_id ? (' (' + a.license_plan_id + ')') : ''))
      : ('License: ' + licenseState.toUpperCase());
    var machineSafe = jsAttrString(a.machine);
    var planSafe = jsAttrString(plan);
    var dc = run ? 'dot-pulse' : hb === 'online' ? 'dot-green' : hb === 'stale' ? 'dot-yellow' : lr ? dot(lr.result) : 'dot-gray';
    var bc = run ? 'mc-running' : on && !lr ? 'mc-idle' : cardBorder(a.machine, plan);
    var lo = lr ? ('Last: ' + lr.operation + ' ' + lr.result + ' - ' + fmtTs(lr.finished)) : 'No reports yet';
    var agKey = a.machine + '||' + plan;
    var chk = '';
    if (showCheck) {
      var isChecked = selectedAgents.has(agKey) ? ' checked' : '';
      chk = '<input type="checkbox"' + isChecked + ' onclick="event.stopPropagation();toggleAgentSelect(\'' + machineSafe + '\',\'' + planSafe + '\')">';
    }
    return '<div class="agent-card ' + bc + '" onclick="openMachine(\'' + machineSafe + '\',\'' + planSafe + '\')">'
      + chk
      + '<div class="dot ' + dc + '"></div><div class="info">'
      + '<div class="name">' + escHtml(a.machine) + ' <span class="badge badge-neutral" style="font-size:.7rem">' + escHtml(plan) + '</span> ' + agentOnlineBadge(a) + ' ' + agentLicenseBadge(a) + '</div>'
      + '<div class="detail">' + (a.repo ? ('Repo: ' + escHtml(a.repo)) : '') + '</div>'
      + '<div class="detail">' + escHtml(licenseDetailText) + '</div>'
      + '<div class="detail">' + (a.plan_type || 'incremental') + ' ' + (a.os || '') + ' ' + (a.version ? 'v' + a.version : '') + '</div>'
      + '<div class="detail">Registered: ' + fmtTs(a.registered) + '</div>'
      + '<div class="detail" style="margin-top:2px">' + lo + '</div>'
      + statusLine(a.machine, plan) + '</div></div>';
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
  if (!reports.length) { el.innerHTML = '<div class="empty">No reports received yet.</div>'; return; }
  var h = '<table><thead><tr><th>Time</th><th>Op</th><th>Result</th><th>Machine</th><th>Vol</th><th>Duration</th><th>Bytes</th><th>Manifest</th></tr></thead><tbody>';
  for (var i = 0; i < Math.min(reports.length, 100); i++) {
    var r = reports[i];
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
    var oc = 'op-' + a.status;
    var prog = '';
    if (isR && a.progress_pct >= 0) prog = '<div class="progress-bar"><div class="progress-fill" style="width:' + a.progress_pct + '%"></div></div>';
    var err = a.error ? '<div class="detail" style="color:var(--red)">' + escHtml(a.error) + '</div>' : '';
    var machineSafe = jsAttrString(a.machine);
    var planSafe = jsAttrString(a.plan_name || 'default');
    return '<div class="activity-card" style="cursor:pointer" onclick="openMachine(\'' + machineSafe + '\',\'' + planSafe + '\')"><div class="dot ' + dc + '"></div><div class="info"><div class="name">'
      + escHtml(a.machine) + ' / ' + escHtml(a.plan_name || 'default') + '<span class="op-badge ' + oc + '">' + escHtml(a.operation) + ' ' + escHtml(a.status) + '</span></div>'
      + (a.volume ? '<div class="detail">Volume: ' + escHtml(a.volume) + '</div>' : '')
      + (a.phase ? '<div class="detail">Phase: ' + escHtml(a.phase) + '</div>' : '')
      + (a.bytes_processed ? '<div class="detail">Processed: ' + fmtSize(a.bytes_processed) + '</div>' : '')
      + '<div class="detail">' + fmtTs(a.timestamp) + '</div>' + prog + err + '</div></div>';
  }).join('');
}

// ---------------------------------------------------------------------------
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
    items.push({ ts: a.timestamp || '', source: 'activity', level: (a.status || 'info'), msg: msg });
  }
  for (var i = 0; i < reports.length; i++) {
    var r = reports[i];
    if (r.machine !== m) continue;
    if (pRaw && normalizePlanName(r.plan_name) !== p) continue;
    var msg = (r.operation || 'operation') + ' ' + (r.result || '');
    if (r.volume) msg += ' volume=' + r.volume;
    if (r.error) msg += ' error=' + r.error;
    if (r.manifest) msg += ' manifest=' + r.manifest;
    items.push({ ts: r.finished || r.started || '', source: 'report', level: (r.result || 'info'), msg: msg });
  }
  for (var i = 0; i < machineCommands.length; i++) {
    var c = machineCommands[i];
    var msg = (c.command || 'command') + ' ' + (c.status || '');
    if (c.args) msg += ' args=' + c.args;
    if (c.result) msg += ' result=' + c.result;
    items.push({ ts: c.finished || c.created || '', source: 'command', level: (c.status || 'info'), msg: msg });
  }
  items.sort(function (a, b) { return String(b.ts || '').localeCompare(String(a.ts || '')); });
  return items;
}

function renderMachineLogs() {
  var el = document.getElementById('machLogsTable');
  if (!el) return;
  var logs = buildMachineLogItems();
  if (!logs.length) { el.innerHTML = '<div class="empty">No machine log events yet.</div>'; return; }
  var h = '<table><thead><tr><th>Time</th><th>Source</th><th>Level</th><th>Message</th></tr></thead><tbody>';
  for (var i = 0; i < Math.min(logs.length, 150); i++) {
    var x = logs[i];
    h += '<tr><td>' + escHtml(fmtTs(x.ts)) + '</td><td>' + escHtml(x.source) + '</td><td>' + badge(x.level) + '</td><td style="font-size:.8rem">' + escHtml(x.msg) + '</td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

// ---------------------------------------------------------------------------
// Render: manager setup box (API key)
// ---------------------------------------------------------------------------
function renderManagerSetup() {
  var el = document.getElementById('managerSetupBox');
  if (!el) return;
  if (!canOperateAgents() || !managerCfg || !managerCfg.apiKey) { el.style.display = 'none'; return; }
  el.style.display = '';
  el.innerHTML =
    '<h3>Agent Setup</h3>'
    + '<div class="detail">Use this API key when enrolling agents.</div>'
    + '<div class="setup-row"><label style="min-width:80px;color:var(--muted);font-size:.8rem">API Key</label><input readonly value="' + escHtml(managerCfg.apiKey) + '"></div>';
}

// ---------------------------------------------------------------------------
// Machine sub-tab switching
// ---------------------------------------------------------------------------
var currentMachineTab = 'overview';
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
}

// ---------------------------------------------------------------------------
// Remote IPC query helper
// ---------------------------------------------------------------------------
async function agentIpc(verb, fields) {
  if (!selMachine) return { ok: false, error: 'No machine selected' };
  var res = await api('POST', API + '/agents/' + encodeURIComponent(selMachine) + '/ipc', { verb: verb, fields: fields || {} });
  if (!res.ok) {
    var msg = (res.data && res.data.error) ? res.data.error : (res.error || 'IPC query failed');
    if (res.status === 502) msg = 'Agent is not connected via WebSocket. Ensure the BSAFE service is running and configured to connect to this Manager.';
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
// Remote operations: Backup tab
// ---------------------------------------------------------------------------
async function loadRemotePlans() {
  var el = document.getElementById('remotePlansContent');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading plans...</span>';
  var ag = agents.find(function (a) { return a.machine === selMachine; });
  var repo = (ag && ag.repo) ? ag.repo : '';
  var r = await agentIpc('plan_list', { repo: repo });
  if (!r.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(r.error || 'Failed to load plans') + '</div>'; return; }
  var data = r.data || r.output || '';
  if (r.fields && Object.keys(r.fields).length) {
    el.innerHTML = ipcKvHtml(r.fields);
    return;
  }
  if (data) {
    el.innerHTML = '<pre style="white-space:pre-wrap;font-size:.8rem;color:var(--text);max-height:400px;overflow:auto">' + escHtml(data) + '</pre>';
  } else {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">No plans found (or agent returned empty result).</span>';
  }
}

async function loadRemoteDestinations() {
  var el = document.getElementById('remoteDestContent');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading destinations...</span>';
  var r = await agentIpc('list_destinations');
  if (!r.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(r.error || 'Failed to load destinations') + '</div>'; return; }
  var data = r.data || '';
  if (data) {
    try {
      var parsed = JSON.parse(data);
      if (Array.isArray(parsed) && parsed.length > 0) {
        var h = '<table><thead><tr><th>Name</th><th>Path</th></tr></thead><tbody>';
        for (var i = 0; i < parsed.length; i++) {
          var d = parsed[i];
          h += '<tr><td style="font-weight:600">' + escHtml(d.name || d.Name || '') + '</td>';
          h += '<td style="word-break:break-all">' + escHtml(d.repo || d.Repo || d.path || d.Path || '') + '</td></tr>';
        }
        h += '</tbody></table>';
        el.innerHTML = h;
        return;
      }
    } catch (_) {}
    el.innerHTML = '<pre style="white-space:pre-wrap;font-size:.8rem;color:var(--text);max-height:300px;overflow:auto">' + escHtml(data) + '</pre>';
  } else if (r.output) {
    el.innerHTML = '<pre style="white-space:pre-wrap;font-size:.8rem;color:var(--text);max-height:300px;overflow:auto">' + escHtml(r.output) + '</pre>';
  } else {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">No destinations configured.</span>';
  }
}

async function addRemoteDestination() {
  var name = (document.getElementById('destAddName').value || '').trim();
  var repo = (document.getElementById('destAddRepo').value || '').trim();
  var msgEl = document.getElementById('destMsg');
  if (!name || !repo) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Name and path are required.</div>'; return; }
  if (msgEl) msgEl.innerHTML = '';
  var r = await agentIpc('add_destination', { name: name, repo: repo });
  if (!r.ok) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">' + escHtml(r.error || r.message || 'Failed') + '</div>'; return; }
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Destination added.</div>';
  document.getElementById('destAddName').value = '';
  document.getElementById('destAddRepo').value = '';
  loadRemoteDestinations();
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

async function runRemoteBackup() {
  var plan = (document.getElementById('backupPlanName').value || 'default').trim();
  var vol = (document.getElementById('backupVolume').value || '').trim();
  var args = '';
  if (vol) args = '--volume "' + vol.replace(/"/g, '\\"') + '"';
  await queueRemoteCommand('plan-run', '--name "' + plan.replace(/"/g, '\\"') + '" ' + args, 'backupMsg');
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
// Remote operations: Recover tab
// ---------------------------------------------------------------------------
async function loadRemoteSnapshots() {
  var el = document.getElementById('remoteSnapshotsContent');
  if (!el) return;
  el.innerHTML = '<span style="color:var(--muted)">Loading snapshots...</span>';
  var ag = agents.find(function (a) { return a.machine === selMachine; });
  var repo = (ag && ag.repo) ? ag.repo : '';
  var r = await agentIpc('list_snapshots', { repo: repo });
  if (!r.ok) { el.innerHTML = '<div class="msg-err">' + escHtml(r.error || 'Failed') + '</div>'; return; }
  var out = r.output || '';
  if (out) {
    el.innerHTML = '<pre style="white-space:pre-wrap;font-size:.8rem;color:var(--text);max-height:500px;overflow:auto">' + escHtml(out) + '</pre>';
  } else {
    el.innerHTML = '<span class="detail" style="color:var(--muted)">No snapshots found.</span>';
  }
}

async function runRemoteRestore() {
  var manifest = (document.getElementById('restoreManifest').value || '').trim();
  var to = (document.getElementById('restoreTo').value || '').trim();
  var msgEl = document.getElementById('restoreMsg');
  if (!manifest) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Manifest or snapshot ID is required.</div>'; return; }
  var args = '--manifest "' + manifest.replace(/"/g, '\\"') + '"';
  if (to) args += ' --to "' + to.replace(/"/g, '\\"') + '"';
  await queueRemoteCommand('restore', args, 'restoreMsg');
}

async function runRemoteVerify() {
  await queueRemoteCommand('verify', '--latest', 'verifyMsg');
}

// ---------------------------------------------------------------------------
// Remote operations: Reports tab (email config via IPC)
// ---------------------------------------------------------------------------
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
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Config loaded from agent.</div>';
}

async function saveRemoteEmailConfig() {
  var to = (document.getElementById('reportEmailTo').value || '').trim();
  var host = (document.getElementById('reportSmtpHost').value || '').trim();
  var msgEl = document.getElementById('reportEmailMsg');
  if (!to || !host) { if (msgEl) msgEl.innerHTML = '<div class="msg-err">Email To and SMTP host are required.</div>'; return; }
  var r = await agentIpc('report_email_set', {
    to: to,
    smtpHost: host,
    smtpPort: (document.getElementById('reportSmtpPort').value || '587').trim(),
    useTls: document.getElementById('reportSmtpUseTls') && document.getElementById('reportSmtpUseTls').checked ? '1' : '0',
    smtpUser: (document.getElementById('reportSmtpUser').value || '').trim(),
    smtpPassword: (document.getElementById('reportSmtpPass').value || '').trim(),
    from: (document.getElementById('reportEmailFrom').value || '').trim()
  });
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
  if (msgEl) msgEl.innerHTML = '<div class="msg-ok">Loaded. Range: ' + (f.min || '?') + ' - ' + (f.max || '?') + ' min (default: ' + (f.default || '?') + ')</div>';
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
  var ag = agents.find(function (a) { return a.machine === selMachine; });
  var repo = (ag && ag.repo) ? ag.repo : '';
  var r = await agentIpc('license_status', { repo: repo });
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
  document.getElementById('machTitle').textContent = pRaw ? (m + ' / ' + p) : m;

  var run = runForM(m, pRaw);
  var ag = agents.find(function (a) { return a.machine === m && (!pRaw || normalizePlanName(a.plan_name) === p); });

  document.getElementById('machStatusBadge').innerHTML = run
    ? '<span class="badge badge-warning" style="font-size:.85rem">RUNNING: ' + run.operation + '</span>'
    : (actForM(m, pRaw).length ? badge(actForM(m, pRaw)[0].status) : '<span class="badge badge-neutral">Idle</span>');

  var info = '';
  if (ag) {
    var machineLicenseState = agentLicenseState(ag);
    var machineLicenseLabel = machineLicenseState === 'active'
      ? ('ACTIVE' + (ag.license_plan_id ? (' (' + ag.license_plan_id + ')') : ''))
      : machineLicenseState.toUpperCase();
    info += '<div class="card"><h3>OS</h3><div class="value" style="font-size:1rem">' + (ag.os || '-') + '</div></div>'
      + '<div class="card"><h3>Plan</h3><div class="value" style="font-size:1rem">' + normalizePlanName(ag.plan_name) + ' (' + (ag.plan_type || 'incremental') + ')</div></div>'
      + '<div class="card"><h3>License</h3><div class="value" style="font-size:1rem">' + machineLicenseLabel + '</div></div>'
      + '<div class="card"><h3>BSAFE Version</h3><div class="value" style="font-size:1rem">' + (ag.version || '-') + '</div></div>'
      + '<div class="card"><h3>Repo</h3><div class="value" style="font-size:1rem;word-break:break-all">' + (ag.repo || '-') + '</div></div>'
      + '<div class="card"><h3>Registered</h3><div class="value" style="font-size:1rem">' + fmtTs(ag.registered) + '</div></div>'
      + '<div class="card"><h3>Last Heartbeat</h3><div class="value" style="font-size:1rem">' + (ag.last_seen ? fmtTs(ag.last_seen) : 'never') + '</div></div>';
  }
  var mr = reports.filter(function (r) { return r.machine === m && (!pRaw || (normalizePlanName(r.plan_name) === p)); });
  info += '<div class="card"><h3>Reports</h3><div class="value">' + mr.length + '</div></div>';
  document.getElementById('machInfoCards').innerHTML = info;

  // Live activity section
  var live = '';
  var acts = actForM(m, pRaw).slice().sort(function (a, b) { return new Date(b.timestamp || 0) - new Date(a.timestamp || 0); });
  if (run) {
    live = '<div style="padding:12px;background:rgba(34,197,94,.06);border:1px solid var(--green);border-radius:8px">'
      + '<div style="font-weight:600;color:var(--green);font-size:.9rem">' + run.operation.toUpperCase() + ' in progress</div>'
      + (run.volume ? '<div class="detail">Volume: ' + run.volume + '</div>' : '')
      + (run.phase ? '<div class="detail">Phase: ' + run.phase + '</div>' : '')
      + (run.bytes_processed ? '<div class="detail">Processed: ' + fmtSize(run.bytes_processed) + '</div>' : '')
      + (run.avg_bps ? '<div class="detail">Avg speed: ' + fmtSize(run.avg_bps) + '/s</div>' : '')
      + (run.win_bps ? '<div class="detail">Current speed: ' + fmtSize(run.win_bps) + '/s</div>' : '')
      + (run.eta_sec ? '<div class="detail">ETA: ' + run.eta_sec + 's</div>' : '')
      + (run.elapsed_sec ? '<div class="detail">Elapsed: ' + run.elapsed_sec + 's</div>' : '')
      + '<div class="detail">Started: ' + fmtTs(run.timestamp) + '</div>';
    if (run.progress_pct >= 0) {
      live += '<div class="progress-bar" style="margin-top:6px"><div class="progress-fill" style="width:' + run.progress_pct + '%;background:var(--green)"></div></div>'
        + '<div class="detail" style="margin-top:2px">' + run.progress_pct + '%</div>';
    }
    live += '</div>';
  }
  if (acts.length) {
    live += '<div style="margin-top:.75rem;border:1px solid var(--border);border-radius:8px;padding:.6rem .75rem;background:var(--surface)">'
      + '<div style="font-weight:600;font-size:.8rem;color:var(--muted);text-transform:uppercase;letter-spacing:.04em;margin-bottom:.4rem">Live operation timeline</div>';
    for (var i = 0; i < Math.min(acts.length, 8); i++) {
      var a = acts[i];
      var col = a.status === 'running' ? 'var(--green)' : a.status === 'success' ? 'var(--green)' : a.status === 'failure' ? 'var(--red)' : 'var(--muted)';
      var phase = a.phase ? (' - ' + a.phase) : '';
      var vol = a.volume ? (' [' + a.volume + ']') : '';
      var stats = ((a.win_bps || 0) > 0 || (a.avg_bps || 0) > 0) ? (' speed ' + fmtSize(a.win_bps || a.avg_bps) + '/s') : '';
      var eta = (a.eta_sec || 0) > 0 ? (' eta ' + a.eta_sec + 's') : '';
      live += '<div class="detail" style="margin:.2rem 0"><span style="color:' + col + ';font-weight:600">' + (a.operation || 'op') + ' ' + (a.status || '') + '</span>' + phase + vol + stats + eta + ' <span style="color:var(--muted)">(' + fmtTs(a.timestamp) + ')</span></div>';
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
    var b = '<div class="actions-row"><button class="btn btn-outline-danger btn-sm" onclick="disconnectMachine(\'machine\',false)">Disconnect Machine</button>';
    if (pRaw) b += '<button class="btn btn-outline-danger btn-sm" onclick="disconnectMachine(\'plan\',false)">Disconnect Plan</button>';
    b += '<button class="btn btn-outline-danger btn-sm" onclick="disconnectMachine(\'' + (pRaw ? 'plan' : 'machine') + '\',true)">Disconnect + Purge Reports</button>';
    b += '<span class="detail">Supports plan-only, machine-wide, and optional report purge modes.</span></div>';
    actionsEl.innerHTML = b;
  } else {
    actionsEl.className = '';
    actionsEl.innerHTML = '';
  }

  document.getElementById('machAgentMsg').innerHTML = '';

  if (!canOperateAgents()) {
    var hideSections = ['machCmdSection', 'machLicSection', 'machReportEmailSection', 'machEmergencyTokenSection'];
    for (var hi = 0; hi < hideSections.length; hi++) {
      var he = document.getElementById(hideSections[hi]);
      if (he) he.style.display = 'none';
    }
  } else {
    var showSections = ['machCmdSection', 'machLicSection', 'machReportEmailSection', 'machEmergencyTokenSection'];
    for (var si = 0; si < showSections.length; si++) {
      var se = document.getElementById(showSections[si]);
      if (se) se.style.display = '';
    }
    loadMachineEmergencyTokens();
  }

  // Machine-specific reports table
  var rh = '';
  if (!mr.length) {
    rh = '<div class="empty">No reports for this machine.</div>';
  } else {
    rh = '<table><thead><tr><th>Time</th><th>Op</th><th>Result</th><th>Volume</th><th>Duration</th><th>Bytes</th></tr></thead><tbody>';
    for (var i = 0; i < Math.min(mr.length, 30); i++) {
      var r = mr[i];
      rh += '<tr><td>' + fmtTs(r.finished) + '</td><td>' + escHtml(r.operation) + '</td><td>' + badge(r.result) + '</td><td>' + escHtml(r.volume || '') + '</td><td>' + fmtDur(r.duration_seconds) + '</td><td>' + fmtSize(r.bytes_processed) + '</td></tr>';
      if (r.error) rh += '<tr><td colspan="6" style="color:var(--red);font-size:.8rem;padding-left:2rem">' + escHtml(r.error) + '</td></tr>';
    }
    rh += '</tbody></table>';
  }
  document.getElementById('machReportTable').innerHTML = rh;
  renderMachineLogs();
}

// ---------------------------------------------------------------------------
// Emergency tokens
// ---------------------------------------------------------------------------
async function loadMachineEmergencyTokens() {
  var el = document.getElementById('machEmergencyTokenContent');
  if (!el || !selMachine) return;
  var res = await api('GET', API + '/machines/' + encodeURIComponent(selMachine) + '/emergency-tokens');
  if (!res.ok) {
    el.innerHTML = '<span style="color:var(--muted)">Unable to load emergency tokens.</span>';
    return;
  }
  var tokens = res.data;
  if (!tokens || !tokens.length) {
    el.innerHTML = '<span style="color:var(--muted)">No emergency tokens uploaded. Run <code>bsafe license-upload-emergency --repo &lt;path&gt;</code> on the agent.</span>';
    return;
  }
  var h = '<div style="display:flex;flex-direction:column;gap:.5rem">';
  for (var i = 0; i < tokens.length; i++) {
    var t = tokens[i];
    var rp = String(t.repoPath || '');
    h += '<div style="display:flex;align-items:center;gap:.75rem;flex-wrap:wrap">';
    h += '<span style="word-break:break-all;font-size:.9rem">' + escHtml(rp) + '</span>';
    h += '<span style="color:var(--muted);font-size:.8rem">' + fmtTs(t.updatedAt) + '</span>';
    h += '<button class="btn btn-sm btn-ghost" data-repo="' + escHtml(rp) + '" onclick="downloadEmergencyToken(this.getAttribute(\'data-repo\'))">Download</button>';
    h += '</div>';
  }
  h += '</div>';
  el.innerHTML = h;
}

function downloadEmergencyToken(repoPath) {
  if (!selMachine) return;
  var url = API + '/machines/' + encodeURIComponent(selMachine) + '/emergency-token?repo=' + encodeURIComponent(repoPath);
  window.location.href = url;
}

// ---------------------------------------------------------------------------
// Load machine commands
// ---------------------------------------------------------------------------
async function loadMachineCommands() {
  var url = API + '/commands?machine=' + encodeURIComponent(selMachine);
  if (selPlan) url += '&plan=' + encodeURIComponent(selPlan);
  var res = await api('GET', url);
  if (!res.ok) return;
  var cmds = res.data || [];
  machineCommands = cmds;
  var clrBtn = document.getElementById('clearCmdsBtn');
  if (clrBtn) clrBtn.style.display = cmds.length ? '' : 'none';
  var h = '';
  if (!cmds.length) {
    h = '<div class="empty" style="padding:1rem">No commands queued.</div>';
  } else {
    h = '<table><thead><tr><th>Command</th><th>Args</th><th>Status</th><th>Schedule</th><th>Created</th><th>By</th><th>Delivery</th><th>Correlation</th><th>Result</th><th></th></tr></thead><tbody>';
    for (var i = 0; i < cmds.length; i++) {
      var c = cmds[i];
      h += '<tr><td style="font-weight:600;white-space:nowrap">' + escHtml(c.command) + '</td>'
        + '<td style="max-width:320px">' + detailCell(domSafeId(c.id) + '-args', c.args || '') + '</td>'
        + '<td>' + badge(c.status === 'completed' ? 'success' : c.status === 'pending' ? 'warning' : c.status === 'running' ? 'warning' : c.status === 'expired' ? 'cancelled' : c.status) + '</td>'
        + '<td style="white-space:nowrap">' + (c.schedule_utc ? fmtTs(c.schedule_utc) : 'Now') + '</td>'
        + '<td style="white-space:nowrap">' + fmtTs(c.created) + '</td>'
        + '<td>' + escHtml(c.createdBy || '') + '</td>'
        + '<td style="font-size:.78rem">' + deliveryCell(c) + '</td>'
        + '<td style="font-size:.78rem;max-width:180px">' + detailCell(domSafeId(c.id) + '-corr', c.correlation_id || '-') + '</td>'
        + '<td style="font-size:.78rem;max-width:320px">' + detailCell(domSafeId(c.id) + '-result', c.result || '-') + '</td>'
        + '<td>';
      if (c.status === 'pending' || c.status === 'completed' || c.status === 'failed' || c.status === 'expired') {
        h += '<button class="btn btn-danger btn-sm" onclick="delCmd(\'' + c.id + '\')">Del</button>';
      }
      h += '</td></tr>';
    }
    h += '</tbody></table>';
  }
  document.getElementById('machCmdTable').innerHTML = h;
  renderMachineLogs();
}

// ---------------------------------------------------------------------------
// Tab / navigation (sidebar)
// ---------------------------------------------------------------------------
var panelNames = ['Dashboard', 'Agents', 'Reports', 'Commands', 'Groups', 'Settings', 'Audit', 'Users', 'Machine'];

function showTab(name, navEl) {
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
    groups: 'Groups', settings: 'Settings', audit: 'Audit Log', users: 'Users', machine: 'Machine Detail'
  };
  var titleEl = document.getElementById('topbarTitle');
  if (titleEl) titleEl.textContent = titleMap[name] || name;

  if (name === 'users') { loadUsers(); loadGroups(); }
  if (name === 'commands') { loadScheduledJobs(); }
  if (name === 'groups') { loadGroups(); }
  if (name === 'settings') { loadSettings(); }
  if (name === 'audit') { loadAuditLog(); }
  if (name === 'dashboard') { selMachine = ''; selPlan = ''; }
  if (name === 'machine' && selMachine) { renderMachinePanel(); loadMachineCommands(); }
}

function openMachine(name, plan) {
  plan = plan || '';
  selMachine = name;
  selPlan = plan;
  var navM = document.getElementById('navMachine');
  var navLabel = document.getElementById('navMachineLabel');
  if (navM) navM.style.display = '';
  if (navLabel) navLabel.textContent = selPlan ? (name + ' / ' + selPlan) : name;
  showMachineTab('overview');
  showTab('machine', navM);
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
function buildLicCommonArgs() {
  var a = ['--license-server "' + LIC_SERVER_URL + '"'];
  var skip = !!document.getElementById('licDontVerify').checked;
  if (skip) a.push('--dont-verify-cert');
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
  var from = (document.getElementById('reportEmailFrom').value || '').trim();
  var port = (document.getElementById('reportSmtpPort').value || '587').trim() || '587';
  var useTls = document.getElementById('reportSmtpUseTls') && document.getElementById('reportSmtpUseTls').checked;
  var user = (document.getElementById('reportSmtpUser').value || '').trim();
  var pass = (document.getElementById('reportSmtpPass').value || '').trim();
  var args = [
    '--report-email-to "' + String(to).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"',
    '--report-smtp-host "' + String(host).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"'
  ];
  if (from) args.push('--report-email-from "' + String(from).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"');
  args.push('--report-smtp-port ' + port);
  args.push(useTls ? '--report-smtp-use-tls' : '--report-smtp-no-tls');
  if (user) args.push('--report-smtp-user "' + String(user).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"');
  if (pass) args.push('--report-smtp-password "' + String(pass).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"');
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
      document.getElementById('reportEmailTo').value = '';
      document.getElementById('reportEmailFrom').value = '';
      document.getElementById('reportSmtpHost').value = '';
      document.getElementById('reportSmtpPort').value = '587';
      document.getElementById('reportSmtpUseTls').checked = true;
      document.getElementById('reportSmtpUser').value = '';
      document.getElementById('reportSmtpPass').value = '';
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
    var r = await fetch(url, { method: 'DELETE', headers: { 'X-Request-Id': reqId } });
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
    if (navM) navM.style.display = 'none';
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
    args.placeholder = 'e.g. --license-key BSAFE-XXXX --dont-verify-cert';
    hint.textContent = 'Required: --license-key (server auto-set to ' + LIC_SERVER_URL + ')';
  } else if (op === 'license-refresh') {
    args.placeholder = 'e.g. --dont-verify-cert';
    hint.textContent = 'Server auto-set to ' + LIC_SERVER_URL + '.';
  } else if (op === 'license-status') {
    args.placeholder = 'No extra args required';
    hint.textContent = 'Reads current machine license cache.';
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
    args.placeholder = 'e.g. --report-email-to admin@example.com --report-smtp-host smtp.example.com --report-smtp-port 587 --report-smtp-use-tls';
    hint.textContent = 'Required: --report-email-to, --report-smtp-host. Optional: --report-email-from, --report-smtp-port, --report-smtp-use-tls/--report-smtp-no-tls, --report-smtp-user, --report-smtp-password. Or use Report email section.';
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
// Group management
// ---------------------------------------------------------------------------
async function loadGroups() {
  var res = await api('GET', API + '/groups');
  if (!res.ok) return;
  groups = res.data || [];
  var h = '';
  if (!groups.length) {
    h = '<div class="empty" style="padding:1rem">No groups defined.</div>';
  } else {
    h = '<table><thead><tr><th>Group</th><th>Description</th><th>Machines</th><th>Actions</th></tr></thead><tbody>';
    for (var i = 0; i < groups.length; i++) {
      var g = groups[i];
      var machines = g.machines || [];
      var mHtml = '-';
      if (machines.length) {
        mHtml = machines.map(function (m) {
          var mEnc = encodeURIComponent(m), gEnc = encodeURIComponent(g.name);
          return '<span style="display:inline-flex;align-items:center;gap:.35rem;margin-right:.4rem">' + escHtml(m)
            + ' <button class="btn btn-danger btn-sm" onclick="delGroupMemberByEnc(\'' + gEnc + '\',\'' + mEnc + '\')">x</button></span>';
        }).join('');
      }
      var gEnc = encodeURIComponent(g.name);
      h += '<tr><td>' + escHtml(g.name) + '</td><td>' + escHtml(g.description || '') + '</td><td>' + mHtml + '</td>'
        + '<td><button class="btn btn-danger btn-sm" onclick="delGroupByEnc(\'' + gEnc + '\')">Delete Group</button></td></tr>';
    }
    h += '</tbody></table>';
  }
  document.getElementById('groupTableWrap').innerHTML = h;
}

async function addGroup() {
  var name = document.getElementById('newGroupName').value.trim();
  var description = document.getElementById('newGroupDesc').value.trim();
  if (!name) { umsg('Group name required.', 'err'); return; }
  var res = await api('POST', API + '/groups', { name: name, description: description });
  if (!res.ok) { umsg(res.error || 'Group update failed.', 'err'); return; }
  umsg('Group saved.', 'ok');
  loadGroups();
}

async function addGroupMember() {
  var group = document.getElementById('newGroupMemberGroup').value.trim();
  var machine = document.getElementById('newGroupMemberMachine').value.trim();
  if (!group || !machine) { umsg('Group and machine are required.', 'err'); return; }
  var res = await api('POST', API + '/groups/memberships', { group: group, machine: machine });
  if (!res.ok) { umsg(res.error || 'Membership update failed.', 'err'); return; }
  umsg('Machine added to group.', 'ok');
  loadGroups();
}

async function delGroup(name) {
  if (!confirm('Delete group "' + name + '" and all memberships?')) return;
  var res = await api('DELETE', API + '/groups?name=' + encodeURIComponent(name));
  if (!res.ok) { umsg(res.error || 'Delete failed.', 'err'); return; }
  umsg('Group deleted.', 'ok');
  loadGroups();
}
function delGroupByEnc(nameEnc) { return delGroup(decodeURIComponent(nameEnc || '')); }

async function delGroupMember(group, machine) {
  if (!group || !machine) return;
  if (!confirm('Remove machine "' + machine + '" from group "' + group + '"?')) return;
  var res = await api('DELETE', API + '/groups/memberships?group=' + encodeURIComponent(group) + '&machine=' + encodeURIComponent(machine));
  if (!res.ok) { umsg(res.error || 'Delete membership failed.', 'err'); return; }
  umsg('Group membership removed.', 'ok');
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
// Settings panel
// ---------------------------------------------------------------------------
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
    if (apiKeyEl) apiKeyEl.value = s.apiKey || '';
    var proto = s.tls ? 'https' : 'http';
    if (joinCmdEl) joinCmdEl.value = 'bsafe set-server --server-url ' + proto + '://<host>:' + (s.port || '') + ' --api-key ' + (s.apiKey || '');
    if (versionEl) versionEl.value = s.version || '-';
    if (dataDirEl) dataDirEl.value = s.dataDir || '-';
    if (tlsEl) tlsEl.value = s.tls ? 'Enabled' : 'Disabled';
    if (agentCountEl) agentCountEl.value = String(s.agentCount || 0);
    if (!managerCfg) managerCfg = { apiKey: s.apiKey };
    var sidebarVer = document.getElementById('sidebarVer');
    if (sidebarVer && s.version) sidebarVer.textContent = 'v' + s.version;
  }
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
    h += '<tr><td>' + fmtTs(e.ts || '') + '</td><td>' + escHtml(e.actor || '') + '</td><td>' + escHtml(e.action || '') + '</td><td>' + escHtml(e.target || '') + '</td><td>' + badge(e.outcome || 'info') + '</td><td style="font-size:.76rem">' + escHtml(e.request_id || '') + '</td><td style="font-size:.78rem;max-width:320px">' + detailCell('audit-' + i, e.detail || '') + '</td></tr>';
  }
  h += '</tbody></table>';
  el.innerHTML = h;
}

// ---------------------------------------------------------------------------
// Export reports to CSV
// ---------------------------------------------------------------------------
function exportReports() {
  if (!reports.length) { showToast('No reports to export', 'info'); return; }
  var headers = ['finished', 'operation', 'result', 'machine', 'volume', 'duration_seconds', 'bytes_processed', 'manifest', 'error'];
  var csvRows = [headers.join(',')];
  for (var i = 0; i < reports.length; i++) {
    var r = reports[i];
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
  a.download = 'bsafe-reports-' + new Date().toISOString().slice(0, 10) + '.csv';
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
  URL.revokeObjectURL(url);
  showToast('Exported ' + reports.length + ' reports', 'success');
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
    document.getElementById('userInfo').textContent = j.username + ' (' + j.role + ')';
    if (canManageUsers()) {
      var navUsers = document.getElementById('navUsers');
      if (navUsers) navUsers.style.display = '';
    }
    var navAudit = document.getElementById('navAudit');
    if (navAudit && (canManageUsers() || currentRole === 'auditor')) navAudit.style.display = '';
    if (canOperateAgents()) loadManagerConfig();
  } catch (e) {
    window.location.href = '/login';
  }
}

function doLogout() {
  fetch('/auth/logout', { method: 'POST' }).finally(function () { window.location.href = '/login'; });
}

async function refresh() {
  try {
    var info = document.getElementById('refreshInfo');
    if (info) info.textContent = 'Refreshing...';
    if (canOperateAgents() && !managerCfg) loadManagerConfig();
    var results = await Promise.all([
      api('GET', API + '/reports'),
      api('GET', API + '/agents'),
      api('GET', API + '/activity')
    ]);
    if (results[0].ok) reports = results[0].data || [];
    if (results[1].ok) agents = results[1].data || [];
    if (results[2].ok) activities = results[2].data || [];
    renderSummary();
    renderActivity();
    renderAgents();
    renderMachines();
    renderTable();
    if (selMachine) { renderMachinePanel(); loadMachineCommands(); }
    var cmdPanel = document.getElementById('panelCommands');
    if (cmdPanel && cmdPanel.classList.contains('active')) loadScheduledJobs();
    if (info) info.textContent = 'Updated ' + new Date().toLocaleTimeString() + ' (auto 10s)';
  } catch (e) {
    var info = document.getElementById('refreshInfo');
    if (info) info.textContent = 'Error: ' + (e.message || e);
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
(function init() {
  var agentSearchEl = document.getElementById('agentSearch');
  if (agentSearchEl) agentSearchEl.addEventListener('input', function () { agentSearchTerm = agentSearchEl.value || ''; renderAgents(); });
  var machineSearchEl = document.getElementById('machineSearch');
  if (machineSearchEl) machineSearchEl.addEventListener('input', function () { machineSearchTerm = machineSearchEl.value || ''; renderMachines(); });

  setupGlobalSearch();
  updateCmdArgsHint();
  initPwToggles();
  checkSession();
  refresh();
  setInterval(refresh, 10000);
})();
