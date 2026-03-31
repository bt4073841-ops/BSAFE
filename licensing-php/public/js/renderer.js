/**
 * BSAFE renderer: hero loads first, then wait for DOMContentLoaded with spinner,
 * then display the page. Data fields show a spinner until hydrated via bsafeHydrate().
 */
(function () {
  'use strict';

  const HERO_TIMEOUT_MS = 5000;
  const OVERLAY_ID = 'bsafe-renderer-overlay';

  function waitForHero() {
    var overlay = document.getElementById(OVERLAY_ID);
    var hero = overlay && overlay.querySelector('.bsafe-overlay-hero');
    if (!hero || overlay.classList.contains('bsafe-overlay-admin')) return Promise.resolve();
    return new Promise(function (resolve) {
      if (hero.complete && hero.naturalWidth > 0) {
        resolve();
        return;
      }
      if (hero.complete && hero.naturalWidth === 0) {
        resolve();
        return;
      }
      var done = function () { resolve(); };
      hero.onload = done;
      hero.onerror = done;
      setTimeout(done, HERO_TIMEOUT_MS);
    });
  }

  function waitForDOM() {
    if (document.readyState !== 'loading') return Promise.resolve();
    return new Promise(function (resolve) {
      document.addEventListener('DOMContentLoaded', resolve, { once: true });
    });
  }

  function showPage() {
    var overlay = document.getElementById(OVERLAY_ID);
    if (overlay) overlay.classList.add('bsafe-hidden');
    document.body.classList.remove('bsafe-loading');
    document.body.classList.add('bsafe-ready');
    document.dispatchEvent(new CustomEvent('bsafe-page-ready'));
  }

  function init() {
    document.body.classList.add('bsafe-loading');
    // Do not block the whole page on the hero image: users must be able to click (e.g. login) quickly.
    var ready = Promise.all([waitForHero(), waitForDOM()]);
    var maxWait = new Promise(function (resolve) {
      window.setTimeout(resolve, 1200);
    });
    Promise.race([ready, maxWait]).then(showPage);
    // Last-resort failsafe if neither path settled (should not happen).
    window.setTimeout(function () {
      if (!document.body.classList.contains('bsafe-ready')) {
        showPage();
      }
    }, 6000);
  }

  window.bsafeHydrate = function (id, content) {
    var el = document.getElementById(id);
    if (!el) return;
    el.innerHTML = content;
    el.classList.remove('hydrate-pending');
    el.classList.add('hydrate-done');
  };

  window.bsafeHydrateHtml = function (id, html) {
    window.bsafeHydrate(id, html);
  };

  init();
})();
