/* BSAFE Admin Activity - hourly rollups, recent events. Admin only. */
(function () {
  var base = window.BSAFE_BASE_PATH || '';
  var analyticsHoursBack = 24;

  function escHtml(s) {
    if (s == null || s === undefined) return '';
    var d = document.createElement('div');
    d.textContent = String(s);
    return d.innerHTML;
  }

  async function api(path, method, body) {
    method = method || 'GET';
    var url = base + path;
    var headers = {};
    if (body) headers['Content-Type'] = 'application/json';
    if (method === 'POST' || method === 'PUT' || method === 'DELETE') {
      var csrfEl = document.querySelector('meta[name="csrf-token"]');
      if (csrfEl && csrfEl.content) headers['X-CSRF-Token'] = csrfEl.content;
    }
    try {
      var res = await fetch(url, {
        method: method,
        headers: headers,
        credentials: 'same-origin',
        body: body ? JSON.stringify(body) : null,
      });
      var data = {};
      try {
        data = await res.json();
      } catch (e) {
        data = { error: res.ok ? 'Parse error' : 'HTTP ' + res.status };
      }
      if (res.status === 401) {
        return { error: 'Session expired.', unauthorized: true, httpStatus: 401 };
      }
      data.httpStatus = res.status;
      return data;
    } catch (e) {
      return { error: 'Connection error.' };
    }
  }

  function setMsg(msg, type) {
    if (window.bsafeToast) { window.bsafeToast(msg, type || 'info'); return; }
    var el = document.getElementById('msg');
    if (!el) return;
    el.className = 'msg msg-' + (type || 'info');
    el.textContent = msg;
    el.classList.remove('hidden');
  }

  function renderChart(chartData) {
    if (!chartData || !chartData.length) return '<p class="text-muted">No data for this period.</p>';
    var max = 1;
    for (var i = 0; i < chartData.length; i++) {
      var r = (chartData[i].requests || 0) + (chartData[i].attacks || 0) + (chartData[i].downloads || 0) + (chartData[i].errors || 0);
      if (r > max) max = r;
    }
    var h = '';
    for (var i = 0; i < chartData.length; i++) {
      var p = chartData[i];
      var req = p.requests || 0;
      var atk = p.attacks || 0;
      var dwn = p.downloads || 0;
      var err = p.errors || 0;
      var total = req + atk + dwn + err;
      var label = (p.period || '').replace('T', ' ');
      if (label.length > 13) label = label.slice(0, 13);
      var barWidth = total ? Math.min(100, (total / max) * 100) : 0;
      var rPct = total ? (req / total) * barWidth : 0;
      var aPct = total ? (atk / total) * barWidth : 0;
      var dPct = total ? (dwn / total) * barWidth : 0;
      var ePct = total ? (err / total) * barWidth : 0;
      h += '<div class="analytics-chart-row">';
      h += '<span class="analytics-chart-label">' + escHtml(label) + '</span>';
      h += '<div class="analytics-chart-bar-wrap">';
      if (rPct > 0) h += '<span class="analytics-bar analytics-bar-requests" style="width:' + rPct + '%" title="Page views: ' + req + '"></span>';
      if (aPct > 0) h += '<span class="analytics-bar analytics-bar-attacks" style="width:' + aPct + '%" title="Attacks: ' + atk + '"></span>';
      if (dPct > 0) h += '<span class="analytics-bar analytics-bar-downloads" style="width:' + dPct + '%" title="Downloads: ' + dwn + '"></span>';
      if (ePct > 0) h += '<span class="analytics-bar analytics-bar-errors" style="width:' + ePct + '%" title="Errors: ' + err + '"></span>';
      h += '</div>';
      h += '<span class="analytics-chart-value">' + total + '</span>';
      h += '</div>';
    }
    return '<div class="analytics-chart-bars">' + h + '</div><div class="analytics-legend"><span class="analytics-legend-item"><i class="analytics-legend-dot analytics-bar-requests"></i> Page views</span><span class="analytics-legend-item"><i class="analytics-legend-dot analytics-bar-attacks"></i> Attacks</span><span class="analytics-legend-item"><i class="analytics-legend-dot analytics-bar-downloads"></i> Downloads</span><span class="analytics-legend-item"><i class="analytics-legend-dot analytics-bar-errors"></i> Errors</span></div>';
  }

  function renderSummary(summary) {
    if (!summary) return 'No data.';
    var s = summary;
    var total = (s.requests || 0) + (s.attacks || 0) + (s.downloads || 0) + (s.errors || 0);
    var card = function (label, count, extraClass) {
      var cls = 'activity-summary-card' + (extraClass ? ' ' + extraClass : '');
      return '<div class="' + cls + '">' +
        '<span style="font-size:.75rem;color:#9ca3af">' + escHtml(label) + '</span>' +
        '<span class="analytics-num">' + count + '</span></div>';
    };
    return '<div class="analytics-summary-grid" id="analyticsSummaryGrid">' +
      card('All', total, '') +
      card('Page views', s.requests || 0, '') +
      card('Attacks', s.attacks || 0, 'activity-summary-attack') +
      card('Downloads', s.downloads || 0, 'activity-summary-download') +
      card('Errors', s.errors || 0, 'activity-summary-error') +
      '</div>';
  }

  function renderRecentEvents(rows, emptyMsg) {
    if (!rows || !rows.length) {
      return '<p class="text-muted">' + escHtml(emptyMsg) + '</p>';
    }
    var h = '<ul class="analytics-error-ul">';
    for (var i = 0; i < rows.length; i++) {
      var e = rows[i] || {};
      var time = escHtml(e.createdAt || '');
      var ip = escHtml(e.ip || '');
      var p = escHtml(e.path || '');
      h += '<li><span class="text-muted">' + time + '</span> ' + ip + ' <code>' + p + '</code></li>';
    }
    h += '</ul>';
    return h;
  }

  async function loadAnalytics() {
    var chartEl = document.getElementById('trafficChart');
    var sumEl = document.getElementById('analyticsSummary');
    if (!chartEl || !sumEl) return;

    chartEl.textContent = 'Loading...';
    sumEl.textContent = 'Loading...';
    var errEl = document.getElementById('analyticsRecentErrors');
    var atkEl = document.getElementById('analyticsRecentAttacks');
    if (errEl) errEl.innerHTML = '<span class="bsafe-spinner"></span> Loading...';
    if (atkEl) atkEl.innerHTML = '<span class="bsafe-spinner"></span> Loading...';

    var r = await api('/api/admin/analytics?hours=' + analyticsHoursBack);
    var noauth = document.getElementById('noauth');
    var authed = document.getElementById('authed');
    if (r.error || r.httpStatus === 401 || r.httpStatus === 403) {
      if (noauth) {
        noauth.classList.remove('hidden');
        noauth.innerHTML = r.unauthorized
          ? 'Session expired. <a href="' + base + '/login" style="color:#fca5a5">Sign in</a> again.'
          : (r.httpStatus === 403
            ? 'Admin access required. <a href="' + base + '/login" style="color:#fca5a5">Sign in</a> with an admin account.'
            : 'Failed to load: ' + escHtml(r.error || ''));
      } else {
        chartEl.textContent = r.error || 'Failed to load analytics.';
        sumEl.innerHTML = escHtml(r.error || 'Failed to load analytics.');
      }
      if (authed) authed.classList.add('hidden');
      if (errEl) errEl.innerHTML = '';
      if (atkEl) atkEl.innerHTML = '';
      return;
    }

    if (noauth) noauth.classList.add('hidden');
    if (authed) authed.classList.remove('hidden');

    var hydrate = window.bsafeHydrate ? window.bsafeHydrate.bind(window) : function (id, html) {
      var el = document.getElementById(id);
      if (el) el.innerHTML = html;
    };
    hydrate('trafficChart', renderChart(r.chartData || []) || '<p class="text-muted">No data for this period.</p>');
    hydrate('analyticsSummary', renderSummary(r.summary || {}));
    if (errEl) hydrate('analyticsRecentErrors', renderRecentEvents(r.recentErrors, 'No recent errors.'));
    if (atkEl) hydrate('analyticsRecentAttacks', renderRecentEvents(r.recentAttacks, 'No recent blocked attempts.'));
  }

  function bindUi() {
    document.addEventListener('click', function (ev) {
      var t = ev.target;
      if (t.closest && t.closest('.analytics-range-btn')) {
        var btn = t.closest('.analytics-range-btn');
        document.querySelectorAll('.analytics-range-btn').forEach(function (b) { b.classList.remove('active'); });
        btn.classList.add('active');
        analyticsHoursBack = parseInt(btn.getAttribute('data-hours'), 10) || 24;
        loadAnalytics();
      }
    });
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', function () {
      bindUi();
      loadAnalytics();
    });
  } else {
    bindUi();
    loadAnalytics();
  }
})();
