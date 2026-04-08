/* BSAFE client-side helpers. Auth via HttpOnly cookie only (no sessionStorage) for XSS safety. */
(function () {
  'use strict';

  window.getToken = function getToken() {
    return '';
  };

  window.setToken = function setToken() {
    /* no-op: auth is cookie-based */
  };

  window.clearToken = function clearToken() {
    /* no-op: cookie cleared by /api/auth/logout */
  };

  function bsafeDefaultRedirectOn401(apiPath) {
    if (!apiPath || typeof apiPath !== 'string') return false;
    if (/^\/api\/account\//.test(apiPath)) return true;
    if (apiPath === '/api/licenses/revoke') return true;
    if (apiPath === '/api/reseller/me') return true;
    if (/^\/api\/store\/(billing|create-checkout|create-upgrade-checkout)/.test(apiPath)) return true;
    return false;
  }

  window.api = async function api(path, method, body, opts) {
    method = method || 'GET';
    opts = opts || {};
    const base = window.BSAFE_BASE_PATH || '';
    const url = (base + path).replace(/([^:])\/\/+/, '$1/');
    const headers = {};
    if (body) headers['Content-Type'] = 'application/json';
    var csrfEl = document.querySelector('meta[name="csrf-token"]');
    if (csrfEl && csrfEl.content && (method === 'POST' || method === 'PUT' || method === 'PATCH' || method === 'DELETE')) {
      headers['X-CSRF-Token'] = csrfEl.content;
    }
    try {
      const res = await fetch(url, {
        method: method,
        headers: headers,
        credentials: 'same-origin',
        body: body ? JSON.stringify(body) : null
      });
      let data = {};
      try {
        data = await res.json();
      } catch (e) {
        data = { error: res.ok ? 'Parse error' : 'HTTP ' + res.status };
      }
      if (res.status === 401) {
        data = Object.assign({}, data, {
          error: (data && data.error) || 'Session expired. Please sign in again.',
          unauthorized: true,
          httpStatus: 401
        });
      }
      var ro = opts.redirectOn401;
      if (data.unauthorized === true && (ro === true || (ro !== false && bsafeDefaultRedirectOn401(path)))) {
        var next = window.location.pathname + (window.location.search || '');
        window.location.href = base + '/login?redirect=' + encodeURIComponent(next) + '&reason=session_expired';
        return Object.assign({}, data, { redirecting: true });
      }
      return Object.assign({}, data, { httpStatus: res.status });
    } catch (e) {
      return { error: 'Connection error.' };
    }
  };

  window.show = function show(id, html) {
    const el = document.getElementById(id);
    if (el) el.innerHTML = html;
  };

  /** setMsg / clearMsg: provided by layout (fixed toast). Do not override. */

  /** Locale for Intl when profile "Browser default" is empty: browser language, or en-AU for Australia/* timezones. */
  function bsafeResolveDateLocale(explicitLocale) {
    var fromArg = explicitLocale && String(explicitLocale).trim();
    if (fromArg) return fromArg;
    var saved = (window.__bsafeLocale && String(window.__bsafeLocale).trim()) || '';
    if (saved) return saved;
    var tz = String(window.__bsafeTz || '');
    if (/^Australia\//.test(tz)) return 'en-AU';
    if (/^Pacific\/(Auckland|Chatham)/.test(tz)) return 'en-NZ';
    return undefined;
  }

  window.formatDate = function formatDate(iso, tz, locale) {
    if (!iso) return '-';
    try {
      const d = new Date(iso);
      if (isNaN(d.getTime())) return iso;
      const t = tz || (window.__bsafeTz || 'UTC');
      const loc = bsafeResolveDateLocale(locale);
      return new Intl.DateTimeFormat(loc, { timeZone: t, dateStyle: 'short', timeStyle: 'medium' }).format(d);
    } catch (e) { return iso; }
  };

  /** Central date formatter: all user-facing timestamps go through this. Uses Account timezone/locale. */
  window.bsafeFormatDate = function (iso) {
    if (!iso) return '-';
    return (typeof window.formatDate === 'function' ? window.formatDate(iso) : String(iso).slice(0, 19));
  };

  /** Auto-format all elements with data-iso-date, data-created-at, or data-expires-at (server-rendered dates). */
  function bsafeFormatDates() {
    document.querySelectorAll('[data-iso-date], [data-created-at], [data-expires-at]').forEach(function (el) {
      var v = el.getAttribute('data-iso-date') || el.getAttribute('data-created-at') || el.getAttribute('data-expires-at');
      if (v && v.trim() && typeof window.bsafeFormatDate === 'function') el.textContent = window.bsafeFormatDate(v);
    });
  }
  document.addEventListener('DOMContentLoaded', bsafeFormatDates);
  document.addEventListener('bsafe-admin-ready', bsafeFormatDates);
  document.addEventListener('bsafe-profile-ready', bsafeFormatDates);

  /** Password visibility toggle: init all .pw-wrap elements. */
  function initPwToggles() {
    var eyeOn = '<svg class="pw-icon-on" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>';
    var eyeOff = '<svg class="pw-icon-off" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0112 20c-7 0-11-8-11-8a18.45 18.45 0 015.06-5.94M9.9 4.24A9.12 9.12 0 0112 4c7 0 11 8 11 8a18.5 18.5 0 01-2.16 3.19m-6.72-1.07a3 3 0 11-4.24-4.24"/><line x1="1" y1="1" x2="23" y2="23"/></svg>';
    document.querySelectorAll('.pw-wrap').forEach(function (wrap) {
      if (wrap.querySelector('.pw-toggle-btn')) return;
      var input = wrap.querySelector('input[type="password"], input[type="text"]');
      if (!input || input.type !== 'password') return;
      var btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'pw-toggle-btn';
      btn.setAttribute('aria-label', 'Show password');
      btn.setAttribute('title', 'Show password');
      btn.innerHTML = eyeOn + eyeOff;
      btn.addEventListener('click', function () {
        var visible = input.type === 'text';
        input.type = visible ? 'password' : 'text';
        wrap.classList.toggle('pw-visible', !visible);
        btn.setAttribute('aria-label', visible ? 'Show password' : 'Hide password');
        btn.setAttribute('title', visible ? 'Show password' : 'Hide password');
      });
      wrap.appendChild(btn);
    });
  }
  document.addEventListener('DOMContentLoaded', initPwToggles);
  document.addEventListener('bsafe-admin-ready', initPwToggles);

  window.redirect = function redirect(url, delay) {
    setTimeout(function () {
      location.href = url;
    }, delay || 600);
  };

  window.logout = function logout() {
    var headers = {};
    var csrfEl = document.querySelector('meta[name="csrf-token"]');
    if (csrfEl && csrfEl.content) headers['X-CSRF-Token'] = csrfEl.content;
    fetch((window.BSAFE_BASE_PATH || '') + '/api/auth/logout', { method: 'POST', credentials: 'same-origin', headers: headers })
      .catch(function () {})
      .finally(function () {
        window.clearToken();
        location.href = (window.BSAFE_BASE_PATH || '') + '/login';
      });
  };

  window.escHtml = function escHtml(s) {
    const d = document.createElement('div');
    d.textContent = s;
    return d.innerHTML;
  };

  /** Password validation (matches server rules). Fetches rules from API or uses defaults. */
  window.bsafeValidatePassword = async function bsafeValidatePassword(password, rules) {
    if (!rules) {
      try {
        var r = await fetch((window.BSAFE_BASE_PATH || '') + '/api/auth/password-rules', { credentials: 'same-origin' });
        if (r.ok) rules = await r.json();
      } catch (e) {}
      rules = rules || { min_length: 8, max_length: 256, require_upper: true, require_lower: true, require_digit: true, require_symbol: false };
    }
    var pw = String(password || '');
    if (pw.length < rules.min_length) return { ok: false, error: 'Password must be at least ' + rules.min_length + ' characters.' };
    if (pw.length > rules.max_length) return { ok: false, error: 'Password must be no more than ' + rules.max_length + ' characters.' };
    if (rules.require_upper && !/[A-Z]/.test(pw)) return { ok: false, error: 'Password must contain at least one uppercase letter.' };
    if (rules.require_lower && !/[a-z]/.test(pw)) return { ok: false, error: 'Password must contain at least one lowercase letter.' };
    if (rules.require_digit && !/\d/.test(pw)) return { ok: false, error: 'Password must contain at least one digit.' };
    if (rules.require_symbol && !/[^A-Za-z0-9]/.test(pw)) return { ok: false, error: 'Password must contain at least one symbol (e.g. !@#$%).' };
    return { ok: true };
  };

  window.updateNavAuth = function updateNavAuth() {
    // Nav auth state (sign-in, account, admin, alerts) is handled by the
    // inline script in layout.php which calls /api/account/me and registers
    // the admin launch click handler. This function exists as a hook for
    // pages that need to refresh nav state after login/logout actions.
  };

  /** Admin form password validation before submit */
  function initAdminPwValidation() {
    if (!document.body.classList.contains('bsafe-admin-page')) return;
    document.querySelectorAll('form').forEach(function (form) {
      var action = (form.querySelector('input[name="action"]') || {}).value;
      if (!action) return;
      // Release toggles and uploads must not get password-validation submit handlers.
      if (action === 'set-release-published' || action === 'delete-release' || action === 'add-release') return;
      if (form.dataset.pwValidated) return;
      form.dataset.pwValidated = '1';
      form.addEventListener('submit', function (e) {
        if (action === 'create-user') {
          var pw = (form.querySelector('input[name="password"]') || {}).value || '';
          if (pw.length > 0) {
            e.preventDefault();
            window.bsafeValidatePassword(pw).then(function (r) {
              if (!r.ok) { if (window.setMsg) window.setMsg(r.error, 'error'); else alert(r.error); return; }
              form.submit();
            });
            return false;
          }
        } else if (action === 'create-admin') {
          var pw = (form.querySelector('input[name="password"]') || {}).value || '';
          if (pw.length > 0) {
            e.preventDefault();
            window.bsafeValidatePassword(pw).then(function (r) {
              if (!r.ok) { if (window.setMsg) window.setMsg(r.error, 'error'); else alert(r.error); return; }
              form.submit();
            });
            return false;
          }
        } else if (action === 'reset-password') {
          var np = (form.querySelector('input[name="new_password"]') || {}).value || '';
          var cp = (form.querySelector('input[name="confirm_password"]') || {}).value || '';
          if (np !== cp) { e.preventDefault(); if (window.setMsg) window.setMsg('Passwords do not match.', 'error'); else alert('Passwords do not match.'); return false; }
          if (np.length > 0) {
            e.preventDefault();
            window.bsafeValidatePassword(np).then(function (r) {
              if (!r.ok) { if (window.setMsg) window.setMsg(r.error, 'error'); else alert(r.error); return; }
              form.submit();
            });
            return false;
          }
        }
      });
    });
  }
  document.addEventListener('DOMContentLoaded', initAdminPwValidation);
  document.addEventListener('bsafe-admin-ready', initAdminPwValidation);

  /** Login: reveal email/password when “Sign in with BSAFE” is clicked (runs from nonce’d app.js so CSP cannot block it). */
  function bsafeLoginRevealOnClick(ev) {
    var btn = ev.target && ev.target.closest && ev.target.closest('#btnSigninBsafe');
    if (!btn) return;
    var emailReveal = document.getElementById('loginEmailReveal');
    if (!emailReveal) return;
    ev.preventDefault();
    emailReveal.classList.remove('login-email-reveal-collapsed');
    emailReveal.removeAttribute('hidden');
    var authFooterWrap = document.getElementById('loginAuthFooterWrap');
    if (authFooterWrap) {
      authFooterWrap.classList.remove('login-auth-footer-collapsed');
      authFooterWrap.removeAttribute('hidden');
    }
    btn.setAttribute('aria-expanded', 'true');
    function focusEmail() {
      var em = document.getElementById('email');
      if (!em) return;
      try {
        em.focus({ preventScroll: true });
      } catch (e) {
        em.focus();
      }
      em.scrollIntoView({ behavior: 'smooth', block: 'center' });
    }
    if (typeof requestAnimationFrame === 'function') {
      requestAnimationFrame(function () {
        requestAnimationFrame(focusEmail);
      });
    } else {
      setTimeout(focusEmail, 0);
    }
  }
  document.addEventListener('click', bsafeLoginRevealOnClick, true);
})();
