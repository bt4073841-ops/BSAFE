<?php
/** Store page. Plans loaded via JS from /api/plans. */
$base = $basePath ?? '';
$storeUrl = ($base !== '' ? $base : '') . '/store';
$loginCheckoutHref = htmlspecialchars(($base !== '' ? $base : '') . '/login?redirect=' . rawurlencode($storeUrl), ENT_QUOTES, 'UTF-8');
$signupCheckoutHref = htmlspecialchars(($base !== '' ? $base : '') . '/signup?redirect=' . rawurlencode($storeUrl), ENT_QUOTES, 'UTF-8');
?>
<div class="wrap-wide">
  <header class="portal-page-header portal-page-header--center">
  <h1>Plans &amp; Pricing</h1>
  <p class="subtitle" id="storeSubtitleDefault">Choose the plan that fits your setup</p>
  <p class="subtitle hidden" id="storeSubtitleOnetime" style="font-weight:400;color:#9ca3af;font-size:1rem;max-width:32rem;margin-left:auto;margin-right:auto">One payment per seat, yours to keep. No monthly subscription on this store. Browse without an account; sign in at checkout.</p>
  <p class="text-muted" style="margin:0.5rem 0 0;font-size:0.9rem">All prices in USD. <a href="<?= $base ?>/refund-policy">Refund policy</a></p>
  </header>
  <div class="pricing-grid hydrate-pending" id="pricingGrid"><span class="bsafe-spinner"></span> Loading plans...</div>
  <div class="card mt-3" id="checkout-card" style="display:none">
    <h3>Checkout</h3>
    <p id="checkout-plan" class="mb-1"></p>
    <div id="checkout-free" class="hidden">
      <div class="row">
        <div>
          <label for="seats">Number of machines (seats)</label>
          <input id="seats" type="number" value="1" min="1" max="500">
        </div>
        <div>
          <label>&nbsp;</label>
          <p id="checkout-total" style="font-size:1.1rem;color:#60a5fa;padding-top:.4rem"></p>
        </div>
      </div>
      <div id="checkout-auth" class="hidden">
        <p class="text-muted mt-1">To get a license, <a href="<?= $loginCheckoutHref ?>">sign in</a> or <a href="<?= $signupCheckoutHref ?>">create an account</a>, then complete checkout here.</p>
      </div>
      <div id="checkout-btn" class="hidden">
        <button class="btn-green btn-lg" id="purchaseBtn">Get license</button>
      </div>
    </div>
    <div id="checkout-paid" class="hidden">
      <div id="checkout-paid-form" class="hidden">
        <div class="row">
          <div>
            <label for="seats-paid">Number of machines (seats)</label>
            <input id="seats-paid" type="number" value="1" min="1" max="500">
          </div>
          <div id="checkout-purchase-type-row">
            <label for="purchaseType">Purchase type</label>
            <select id="purchaseType">
              <option value="subscription">Subscription (monthly, auto-renew)</option>
              <option value="perpetual">Perpetual (one-time)</option>
            </select>
          </div>
          <div>
            <label for="paymentMethod">Payment method</label>
            <select id="paymentMethod">
              <option value="card">Credit or debit card (Visa, Mastercard)</option>
              <option value="paypal">PayPal</option>
            </select>
          </div>
          <div>
            <label>&nbsp;</label>
            <p id="checkout-paid-total" style="font-size:1.1rem;color:#60a5fa;padding-top:.4rem"></p>
          </div>
        </div>
        <div id="checkout-paid-auth" class="hidden">
          <p class="text-muted mt-1">To pay, <a href="<?= $loginCheckoutHref ?>">sign in</a> or <a href="<?= $signupCheckoutHref ?>">create an account</a>, then use Complete purchase below.</p>
        </div>
        <div id="checkout-paid-btn" class="hidden">
          <button class="btn-green btn-lg" id="purchasePaidBtn">Complete purchase</button>
        </div>
      </div>
      <p id="checkout-paid-unconfigured" class="text-muted hidden">This plan requires payment. Configure Stripe or PayPal in config to enable checkout.</p>
    </div>
  </div>
</div>
<?php
$GLOBALS['store_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var plans = [];
  var offerSubscriptions = false;
  var setMsg = window.setMsg || window.bsafeToast || function(t) { if (typeof alert !== 'undefined') alert(t); };
  function formatPrice(usdCents) {
    var amount = (Number(usdCents) / 100).toFixed(2);
    var parts = amount.split('.');
    parts[0] = parts[0].replace(/\B(?=(\d{3})+(?!\d))/g, ',');
    return '$' + parts.join('.');
  }
  function esc(s){
    var d = document.createElement('div');
    d.textContent = s;
    return d.innerHTML;
  }
  function getPriceHtml(p) {
    var sub = p.priceCents != null ? Number(p.priceCents) : null;
    var perm = p.priceCentsPerpetual != null ? Number(p.priceCentsPerpetual) : null;
    if (p.id === 'trial') return '<div class="price">' + formatPrice(0) + ' <span>trial</span></div>';
    if (p.id === 'reseller') return '<div class="price">Contact for pricing</div>';
    if (!offerSubscriptions && p.id === 'not_for_profit') {
      if (perm != null && perm > 0) {
        return '<div class="price">' + formatPrice(perm) + ' <span class="price-desc">per seat, one-time</span></div>';
      }
      if (sub != null && sub > 0) {
        return '<div class="price">' + formatPrice(sub) + ' <span>per seat / month</span></div><p class="text-muted" style="font-size:0.8rem;margin:0.35rem 0 0">One-time store mode: set an outright price in Admin or enable subscriptions on the store.</p>';
      }
      return '<div class="price">50% off Small Business rates (apply to verify)</div>';
    }
    if (offerSubscriptions && p.id === 'not_for_profit') {
      if (sub != null && sub > 0 && perm != null && perm > 0) {
        return '<div class="price price-dual"><span class="price-option"><span class="price-amount">' + formatPrice(sub) + '</span> <span class="price-desc">per seat / month</span></span> <span class="price-or">or</span> <span class="price-option"><span class="price-amount">' + formatPrice(perm) + '</span> <span class="price-desc">per seat one-time</span></span></div>';
      }
      if (sub != null && sub > 0) return '<div class="price">' + formatPrice(sub) + ' <span>per machine / month</span></div>';
      return '<div class="price">50% off Small Business rates (apply to verify)</div>';
    }
    if (!offerSubscriptions && (p.id === 'home' || p.id === 'small_business' || p.id === 'enterprise')) {
      if (perm != null && perm > 0) {
        return '<div class="price">' + formatPrice(perm) + ' <span class="price-desc">per seat, one-time</span></div>';
      }
      if (sub != null && sub > 0) {
        return '<div class="price text-muted" style="font-size:0.95rem">Outright price not set</div><p class="text-muted" style="font-size:0.8rem;margin:0.35rem 0 0">Add a perpetual price in Admin &gt; Products, or enable subscriptions on the public store.</p>';
      }
      return '<div class="price">Contact for pricing</div>';
    }
    if (sub != null && sub > 0 && perm != null && perm > 0) {
      return '<div class="price price-dual"><span class="price-option"><span class="price-amount">' + formatPrice(sub) + '</span> <span class="price-desc">per seat / month</span></span> <span class="price-or">or</span> <span class="price-option"><span class="price-amount">' + formatPrice(perm) + '</span> <span class="price-desc">per seat one-time</span></span></div>';
    }
    if (sub != null && sub > 0) return '<div class="price">' + formatPrice(sub) + ' <span>per machine / month</span></div>';
    return '<div class="price">Contact for pricing</div>';
  }
  function renderPlans(){
    var grid = document.getElementById('pricingGrid');
    if (!grid) return;
    var html = '';
    function priceHtml(p) {
      return getPriceHtml(p);
    }
    function buttonLabel(p) {
      if (p.id === 'trial') return 'Start trial';
      if (p.id === 'reseller') return 'Apply for reseller';
      if (p.id === 'not_for_profit') {
        var nc = p.priceCents != null ? Number(p.priceCents) : null;
        var npc = p.priceCentsPerpetual != null ? Number(p.priceCentsPerpetual) : null;
        if (!offerSubscriptions && npc != null && npc > 0) return 'Buy now';
        if (offerSubscriptions && nc != null && nc > 0) return 'Buy now';
        return (nc != null && nc > 0) ? 'Buy now' : 'Apply for non-profit';
      }
      var cents = p.priceCents != null ? Number(p.priceCents) : null;
      var pc = p.priceCentsPerpetual != null ? Number(p.priceCentsPerpetual) : null;
      if (!offerSubscriptions) {
        if (pc != null && pc > 0) return 'Buy now';
        return 'Get started';
      }
      if (cents != null && cents > 0) return 'Buy now';
      return 'Get started';
    }
    var UNLIMITED = 999999;
    function machineRange(policy) {
      var min = policy.minMachines != null ? Number(policy.minMachines) : 1;
      var max = policy.maxMachines != null ? Number(policy.maxMachines) : 1;
      if (max >= UNLIMITED) return min + '–Unlimited';
      if (min === max) return min + (min === 1 ? ' seat' : ' seats');
      return min + '–' + max;
    }
    function seatsDisplay(policy) {
      var r = machineRange(policy);
      var min = policy.minMachines != null ? Number(policy.minMachines) : 1;
      var max = policy.maxMachines != null ? Number(policy.maxMachines) : 1;
      return (r.indexOf('–') >= 0 || max >= UNLIMITED) ? r + ' seats' : r;
    }
    for (var i = 0; i < plans.length; i++) {
      var p = plans[i];
      var policy = p.policy || {};
      var price = priceHtml(p);
      var seatsText = seatsDisplay(policy);
      var features = [];
      if (policy.canBareMetal) features.push('<li>Bare-metal restore</li>'); else features.push('<li class="disabled">Bare-metal restore</li>');
      if (p.id === 'trial') {
        features.push('<li>100 GB repository cap</li>');
        features.push('<li>7 day evaluation</li>');
        features.push('<li>1 machine</li>');
        if (policy.canEncryption) features.push('<li>AES-256 encryption</li>');
      }
      else if (policy.canEncryption) features.push('<li>AES-256 encryption</li>'); else features.push('<li class="disabled">AES-256 encryption</li>');
      if (policy.canDelta) features.push('<li>Delta / dedup backup</li>'); else features.push('<li class="disabled">Delta / dedup backup</li>');
      var fl = features.join('');
      var descOrFaq = p.id === 'reseller'
        ? '<a href="' + base + '/reseller-faq" class="pricing-card-faq-link" onclick="event.stopPropagation()">FAQ</a>'
        : p.id === 'not_for_profit'
        ? '<a href="' + base + '/nonprofit-signup" class="pricing-card-faq-link" onclick="event.stopPropagation()">Apply for non-profit</a>'
        : '<p class="desc">' + esc(p.description || '') + '</p>';
      var npNoPrice = p.id === 'not_for_profit' && (offerSubscriptions
        ? (p.priceCents == null || Number(p.priceCents) <= 0)
        : (p.priceCentsPerpetual == null || Number(p.priceCentsPerpetual) <= 0));
      var noOutright = !offerSubscriptions && (p.id === 'home' || p.id === 'small_business' || p.id === 'enterprise')
        && (p.priceCentsPerpetual == null || Number(p.priceCentsPerpetual) <= 0);
      var btn = (p.id === 'reseller' || npNoPrice || noOutright)
        ? '<button type="button" class="btn">' + esc(buttonLabel(p)) + '</button>'
        : '<button class="btn js-select-plan" data-plan-id="' + esc(p.id) + '">' + esc(buttonLabel(p)) + '</button>';
      var blocked = noOutright ? ' data-plan-blocked="1"' : '';
      html += '<div class="pricing-card" data-plan="' + esc(p.id) + '"' + blocked + '><h3>' + esc(p.name) + '</h3><p class="pricing-card-seats">' + esc(seatsText) + '</p>' + price + descOrFaq + '<ul>' + fl + '</ul>' + btn + '</div>';
    }
    if (window.bsafeHydrate) window.bsafeHydrate('pricingGrid', html || 'No plans available.');
    else grid.innerHTML = html || 'No plans available.';
    var cards = grid.querySelectorAll('.pricing-card');
    function setFeatured(card) {
      cards.forEach(function(c){ c.classList.remove('featured'); });
      if (card) card.classList.add('featured');
    }
    cards.forEach(function(card){
      card.addEventListener('mouseenter', function(){ setFeatured(card); });
      card.addEventListener('mouseleave', function(){ setFeatured(null); });
      card.addEventListener('touchstart', function(){ setFeatured(card); }, { passive: true });
    });
    document.addEventListener('click', function(e){
      var card = e.target.closest('.pricing-card');
      if (!card || card.getAttribute('data-plan-blocked') === '1') return;
      var planId = card.getAttribute('data-plan') || '';
      if (planId === 'reseller') { window.location.href = base + '/reseller-signup'; return; }
      if (planId === 'not_for_profit') {
        var npPlan = plans.find(function(x) { return x.id === 'not_for_profit'; });
        var npc = npPlan && npPlan.priceCents != null ? Number(npPlan.priceCents) : null;
        var npp = npPlan && npPlan.priceCentsPerpetual != null ? Number(npPlan.priceCentsPerpetual) : null;
        if (!offerSubscriptions) {
          if (npp == null || npp <= 0) { window.location.href = base + '/nonprofit-signup'; return; }
        } else if (npc == null || npc <= 0) {
          window.location.href = base + '/nonprofit-signup'; return;
        }
      }
      selectPlan(planId);
    });
  }
  var selectedPlan = null;
  var billing = { hasCard: false, hasPaypal: false };
  var isAuthenticated = false;
  function updatePaidTotal(){
    if (!selectedPlan) return;
    var el = document.getElementById('seats-paid');
    var typeEl = document.getElementById('purchaseType');
    var s = parseInt(el && el.value, 10) || 1;
    var isPerpetual = !offerSubscriptions || (typeEl && typeEl.value === 'perpetual');
    var cents = isPerpetual && (selectedPlan.priceCentsPerpetual != null)
      ? Number(selectedPlan.priceCentsPerpetual) * s
      : (selectedPlan.priceCents != null ? Number(selectedPlan.priceCents) : 0) * s;
    var totalEl = document.getElementById('checkout-paid-total');
    if (totalEl) totalEl.textContent = 'Total: ' + formatPrice(cents) + (isPerpetual ? ' one-time' : '/month');
  }
  function selectPlan(id){
    selectedPlan = plans.find(function(p){ return p.id === id; });
    if (!selectedPlan) return;
    var card = document.getElementById('checkout-card');
    var freeBlock = document.getElementById('checkout-free');
    var paidBlock = document.getElementById('checkout-paid');
    var paidForm = document.getElementById('checkout-paid-form');
    var paidUnconfigured = document.getElementById('checkout-paid-unconfigured');
    card.style.display = '';
    document.getElementById('checkout-plan').textContent = 'Selected: ' + selectedPlan.name + ' (' + selectedPlan.id + ')';
    var subC = selectedPlan.priceCents != null ? Number(selectedPlan.priceCents) : null;
    var permC = selectedPlan.priceCentsPerpetual != null ? Number(selectedPlan.priceCentsPerpetual) : null;
    var isPaidPlan = (subC != null && subC > 0) || (permC != null && permC > 0);
    if (isPaidPlan) {
      if (freeBlock) freeBlock.classList.add('hidden');
      if (paidBlock) paidBlock.classList.remove('hidden');
      if (billing.hasCard || billing.hasPaypal) {
        if (paidForm) paidForm.classList.remove('hidden');
        if (paidUnconfigured) paidUnconfigured.classList.add('hidden');
        var ptr = document.getElementById('checkout-purchase-type-row');
        var pt = document.getElementById('purchaseType');
        if (ptr) ptr.classList.toggle('hidden', !offerSubscriptions);
        if (pt) {
          if (!offerSubscriptions) pt.value = 'perpetual';
          var hasPerpetual = selectedPlan.priceCentsPerpetual != null && selectedPlan.priceCentsPerpetual > 0;
          var opt = pt.querySelector('option[value="perpetual"]');
          if (opt) opt.disabled = !hasPerpetual;
        }
        updatePaidTotal();
        if (isAuthenticated) {
          var paidBtn = document.getElementById('checkout-paid-btn');
          var paidAuth = document.getElementById('checkout-paid-auth');
          if (paidBtn) paidBtn.classList.remove('hidden');
          if (paidAuth) paidAuth.classList.add('hidden');
        } else {
          var paidAuth = document.getElementById('checkout-paid-auth');
          var paidBtn = document.getElementById('checkout-paid-btn');
          if (paidAuth) paidAuth.classList.remove('hidden');
          if (paidBtn) paidBtn.classList.add('hidden');
        }
        var pm = document.getElementById('paymentMethod');
        if (pm) { pm.options[0].disabled = !billing.hasCard; pm.options[1].disabled = !billing.hasPaypal; if (!billing.hasCard && billing.hasPaypal) pm.value = 'paypal'; }
        (function syncPaypalForSub(){
          var pmEl = document.getElementById('paymentMethod');
          var ptEl = document.getElementById('purchaseType');
          if (!pmEl || !ptEl) return;
          var isSub = offerSubscriptions && (ptEl.value || '') === 'subscription';
          if (pmEl.options[1] && pmEl.options[1].value === 'paypal') {
            pmEl.options[1].disabled = isSub || !billing.hasPaypal;
            if (isSub && pmEl.value === 'paypal') pmEl.value = 'card';
          }
        })();
        var policy = selectedPlan.policy || {};
        var minSeats = policy.minMachines != null ? Number(policy.minMachines) : 1;
        var maxSeats = Math.min(500, (policy.maxMachines != null && policy.maxMachines < 999999) ? Number(policy.maxMachines) : 500);
        var seatsPaidInp = document.getElementById('seats-paid');
        if (seatsPaidInp) {
          seatsPaidInp.min = minSeats;
          seatsPaidInp.max = maxSeats;
          var v = parseInt(seatsPaidInp.value, 10) || 1;
          if (v < minSeats) seatsPaidInp.value = minSeats;
          else if (v > maxSeats) seatsPaidInp.value = maxSeats;
        }
      } else {
        if (paidForm) paidForm.classList.add('hidden');
        if (paidUnconfigured) paidUnconfigured.classList.remove('hidden');
      }
    } else {
      if (paidBlock) paidBlock.classList.add('hidden');
      if (freeBlock) freeBlock.classList.remove('hidden');
      var policy = selectedPlan.policy || {};
      var minSeats = policy.minMachines != null ? Number(policy.minMachines) : 1;
      var maxSeats = Math.min(500, (policy.maxMachines != null && policy.maxMachines < 999999) ? Number(policy.maxMachines) : 500);
      var seatsInp = document.getElementById('seats');
      if (seatsInp) {
        seatsInp.min = minSeats;
        seatsInp.max = maxSeats;
        var v = parseInt(seatsInp.value, 10) || 1;
        if (v < minSeats) seatsInp.value = minSeats;
        else if (v > maxSeats) seatsInp.value = maxSeats;
      }
      updateTotal();
      if (isAuthenticated) {
        document.getElementById('checkout-btn').classList.remove('hidden');
        document.getElementById('checkout-auth').classList.add('hidden');
      } else {
        document.getElementById('checkout-auth').classList.remove('hidden');
        document.getElementById('checkout-btn').classList.add('hidden');
      }
    }
    card.scrollIntoView({ behavior: 'smooth' });
  }
  function updateTotal(){
    var el = document.getElementById('seats');
    var s = parseInt(el && el.value, 10) || 1;
    document.getElementById('checkout-total').textContent = 'Total: ' + s + ' seat(s)';
  }
  async function loadPlans(){
    /* Do not redirect anonymous visitors: browsing prices is public; sign-in is only required at checkout (API returns sign_in_required). */
    var authRes = await window.api('/api/account/me', 'GET', null, { redirectOn401: false });
    if (authRes.redirecting) return;
    isAuthenticated = !!(authRes && !authRes.error && !authRes.unauthorized && (authRes.userId || authRes.email));
    var r = await window.api('/api/plans');
    if (r.error) {
      var msg = r.error;
      if (r.detail) msg += ' ' + r.detail;
      if (r.path) msg += ' Path: ' + r.path;
      if (r.hint) msg += ' ' + r.hint;
      if (r.file) msg += ' [' + r.file + (r.line ? ':' + r.line : '') + ']';
      setMsg(msg, 'error');
      var grid = document.getElementById('pricingGrid');
      if (grid) grid.innerHTML = '<p class="text-muted">Could not load plans. Try again.</p>';
      return;
    }
    plans = r.plans || [];
    offerSubscriptions = !!r.offerSubscriptions;
    var b = await window.api('/api/store/billing');
    if (b && !b.error) {
      billing = { hasCard: !!b.hasCard, hasPaypal: !!b.hasPaypal };
      if (typeof b.offerSubscriptions === 'boolean') offerSubscriptions = b.offerSubscriptions;
    }
    var sd = document.getElementById('storeSubtitleDefault');
    var so = document.getElementById('storeSubtitleOnetime');
    if (sd && so) {
      if (offerSubscriptions) { sd.classList.remove('hidden'); so.classList.add('hidden'); }
      else { sd.classList.add('hidden'); so.classList.remove('hidden'); }
    }
    renderPlans();
  }
  async function purchase(){
    if (typeof window.clearMsg === 'function') window.clearMsg();
    if (!selectedPlan) return;
    var subPaid = selectedPlan.priceCents != null ? Number(selectedPlan.priceCents) : null;
    var permPaid = selectedPlan.priceCentsPerpetual != null ? Number(selectedPlan.priceCentsPerpetual) : null;
    if ((subPaid != null && subPaid > 0) || (permPaid != null && permPaid > 0)) {
      var s = parseInt(document.getElementById('seats-paid') && document.getElementById('seats-paid').value, 10) || 1;
      var method = (document.getElementById('paymentMethod') && document.getElementById('paymentMethod').value) || 'card';
      var purchaseType = offerSubscriptions
        ? ((document.getElementById('purchaseType') && document.getElementById('purchaseType').value) || 'subscription')
        : 'perpetual';
      try {
        var r = await window.api('/api/store/create-checkout', 'POST', { planId: selectedPlan.id, seats: s, paymentMethod: method, purchaseType: purchaseType });
        if (r.redirecting) return;
        if (r.checkoutUrl) { window.location.href = r.checkoutUrl; return; }
        var paidMsg = r.detail || r.error || 'Checkout failed.';
        if (r.code === 'sign_in_required' || r.unauthorized) {
          paidMsg = 'Your session expired. Sign in again, then return to checkout.';
        } else if (r.code === 'nonprofit_required') {
          paidMsg = 'Apply for nonprofit verification first, then you can purchase this plan.';
        } else if (r.code === 'rate_limit_checkout') {
          paidMsg = 'Too many checkout attempts. Wait a minute and try again.';
        } else if (r.code === 'perpetual_price_required') {
          paidMsg = r.error || 'Outright price required for this plan. Check Admin > Products.';
        }
        setMsg(paidMsg, 'error');
      } catch(e) { setMsg('Connection error.', 'error'); }
      return;
    }
    if (selectedPlan.id === 'enterprise' || selectedPlan.id === 'reseller') { setMsg('Contact us for pricing.', 'info'); window.location.href = base + '/support'; return; }
    if (selectedPlan.id === 'not_for_profit') {
      var npc = selectedPlan.priceCents != null ? Number(selectedPlan.priceCents) : null;
      var npp = selectedPlan.priceCentsPerpetual != null ? Number(selectedPlan.priceCentsPerpetual) : null;
      if (!offerSubscriptions) {
        if (npp == null || npp <= 0) { setMsg('Apply for nonprofit verification to unlock pricing.', 'info'); window.location.href = base + '/nonprofit-signup'; return; }
      } else if (npc == null || npc <= 0) {
        setMsg('Apply for nonprofit verification to unlock pricing.', 'info'); window.location.href = base + '/nonprofit-signup'; return;
      }
    }
    var seatsEl = document.getElementById('seats');
    var s = parseInt(seatsEl && seatsEl.value, 10) || 1;
    try {
      var r = await window.api('/api/store/create-checkout', 'POST', { planId: selectedPlan.id, seats: s });
      if (r.redirecting) return;
      if (r.licenseKey) {
        setMsg('License created: ' + r.licenseKey + '. Go to Account to see it.', 'success');
      } else {
        var freeMsg = r.error || 'Failed.';
        if (r.code === 'sign_in_required' || r.unauthorized) {
          freeMsg = 'Your session expired. Sign in again, then complete checkout.';
        } else if (r.code === 'nonprofit_required') {
          freeMsg = 'Apply for nonprofit verification first, then you can get this plan.';
        } else if (r.code === 'rate_limit_checkout') {
          freeMsg = 'Too many checkout attempts. Wait a minute and try again.';
        }
        setMsg(freeMsg, 'error');
      }
    } catch(e) { setMsg('Connection error.', 'error'); }
  }
  loadPlans();
  var seatsEl = document.getElementById('seats');
  if (seatsEl) seatsEl.addEventListener('input', updateTotal);
  var seatsPaidEl = document.getElementById('seats-paid');
  if (seatsPaidEl) seatsPaidEl.addEventListener('input', updatePaidTotal);
  var purchaseTypeEl = document.getElementById('purchaseType');
  if (purchaseTypeEl) purchaseTypeEl.addEventListener('change', function(){ updatePaidTotal(); var pmEl = document.getElementById('paymentMethod'); var ptEl = document.getElementById('purchaseType'); if (!pmEl || !ptEl) return; var isSub = offerSubscriptions && (ptEl.value || '') === 'subscription'; if (pmEl.options[1] && pmEl.options[1].value === 'paypal') { pmEl.options[1].disabled = isSub || !billing.hasPaypal; if (isSub && pmEl.value === 'paypal') pmEl.value = 'card'; } });
  var purchaseBtn = document.getElementById('purchaseBtn');
  if (purchaseBtn) purchaseBtn.addEventListener('click', purchase);
  var purchasePaidBtn = document.getElementById('purchasePaidBtn');
  if (purchasePaidBtn) purchasePaidBtn.addEventListener('click', purchase);
})();
</script>
SCRIPT;
