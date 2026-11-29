(function () {
  'use strict';
  const $ = function (id) {
    return document.getElementById(id);
  };

  function showErr(msg) {
    const e = $('err');
    if (!e) return;
    e.textContent = msg;
    e.style.display = 'block';
  }
  function hideErr() {
    const e = $('err');
    if (e) e.style.display = 'none';
  }

  window.backToLogin = function () {
    hideErr();
    $('newPw1').value = '';
    $('newPw2').value = '';
    $('changePwForm').style.display = 'none';
    $('loginForm').style.display = 'block';
    $('user').focus();
  };

  function initPwToggles() {
    const on =
      '<svg class="pw-icon-on" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>';
    const off =
      '<svg class="pw-icon-off" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0112 20c-7 0-11-8-11-8a18.45 18.45 0 015.06-5.94M9.9 4.24A9.12 9.12 0 0112 4c7 0 11 8 11 8a18.5 18.5 0 01-2.16 3.19m-6.72-1.07a3 3 0 11-4.24-4.24"/><line x1="1" y1="1" x2="23" y2="23"/></svg>';
    document.querySelectorAll('.pw-wrap').forEach(function (w) {
      if (w.querySelector('.pw-toggle-btn')) return;
      const i = w.querySelector('input[type="password"]');
      if (!i) return;
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'pw-toggle-btn';
      b.innerHTML = on + off;
      b.onclick = function () {
        const v = i.type === 'text';
        i.type = v ? 'password' : 'text';
        w.classList.toggle('pw-visible', !v);
      };
      w.appendChild(b);
    });
  }

  window.doLogin = async function () {
    hideErr();
    const user = $('user').value.trim();
    const pass = $('pass').value;
    if (!user || !pass) {
      showErr('Enter username and password.');
      return;
    }
    try {
      const r = await fetch('/auth/login', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ username: user, password: pass }),
      });
      const j = await r.json();
      if (!r.ok) {
        showErr(j.error || 'Login failed.');
        return;
      }
      if (j.csrfToken) window._csrf = j.csrfToken;
      if (j.mustChangePassword) {
        $('loginForm').style.display = 'none';
        $('changePwForm').style.display = 'block';
        return;
      }
      window.location.href = '/';
    } catch (e) {
      showErr('Connection error.');
    }
  };

  window.doChangePw = async function () {
    hideErr();
    const p1 = $('newPw1').value;
    const p2 = $('newPw2').value;
    if (!p1 || p1.length < 8) {
      showErr('Password must be at least 8 characters.');
      return;
    }
    if (p1 !== p2) {
      showErr('Passwords do not match.');
      return;
    }
    try {
      if (!window._csrf) {
        const me = await fetch('/auth/me');
        if (me.ok) {
          const mj = await me.json();
          if (mj.csrfToken) window._csrf = mj.csrfToken;
        }
      }
      var hdrs = { 'Content-Type': 'application/json' };
      if (window._csrf) hdrs['X-CSRF-Token'] = window._csrf;
      const r = await fetch('/auth/change-password', {
        method: 'POST',
        headers: hdrs,
        body: JSON.stringify({ newPassword: p1 }),
      });
      const j = await r.json();
      if (!r.ok) {
        showErr(j.error || 'Failed to change password.');
        return;
      }
      window.location.href = '/';
    } catch (e) {
      showErr('Connection error.');
    }
  };

  function bindUi() {
    const signIn = $('btnLoginSignIn');
    const chg = $('btnLoginChangePw');
    const back = $('btnLoginBack');
    if (signIn) signIn.addEventListener('click', function () { window.doLogin(); });
    if (chg) chg.addEventListener('click', function () { window.doChangePw(); });
    if (back) back.addEventListener('click', function () { window.backToLogin(); });
    const passEl = $('pass');
    const newPw2El = $('newPw2');
    if (passEl) {
      passEl.addEventListener('keydown', function (e) {
        if (e.key === 'Enter') window.doLogin();
      });
    }
    if (newPw2El) {
      newPw2El.addEventListener('keydown', function (e) {
        if (e.key === 'Enter') window.doChangePw();
      });
    }
  }

  async function prefillDefaultsIfNeeded() {
    try {
      const r = await fetch('/auth/login-defaults');
      if (!r.ok) return;
      const j = await r.json();
      if (!j || !j.prefill) return;
      const u = $('user');
      const p = $('pass');
      if (u && !u.value) u.value = j.username || 'admin';
      if (p && !p.value) p.value = j.password || 'admin';
    } catch (e) {
      /* offline / first paint — ignore */
    }
  }

  initPwToggles();
  bindUi();
  prefillDefaultsIfNeeded();
})();
