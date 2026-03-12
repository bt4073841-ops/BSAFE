<?php
/** Store page. Plans loaded via JS from /api/plans. */
$base = $basePath ?? '';
?>
<div class="wrap-wide">
  <h1 style="text-align:center">Plans &amp; Pricing</h1>
  <p class="subtitle" style="text-align:center">Choose the plan that fits your infrastructure</p>
  <p class="store-currency-row" style="text-align:center;margin:0.5rem 0 1rem;font-size:0.95rem">
    <label for="storeCurrency">Prices in </label>
    <select id="storeCurrency" aria-label="Currency"><option value="USD">USD ($)</option></select>
    <span class="text-muted" style="margin-left:0.5rem;font-size:0.85rem" id="storeCurrencyNote">Charges use the same rate so your invoice matches.</span>
  </p>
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
        <p class="text-muted mt-1">You need to <a href="<?= $base ?>/login">sign in</a> or <a href="<?= $base ?>/signup">create an account</a> first.</p>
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
          <div>
            <label for="purchaseType">Purchase type</label>
            <select id="purchaseType">
              <option value="subscription">Subscription (monthly)</option>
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
          <p class="text-muted mt-1">You need to <a href="<?= $base ?>/login">sign in</a> or <a href="<?= $base ?>/signup">create an account</a> first.</p>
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
  var locale = { currency: 'USD', rates: { USD: 1 } };
  var setMsg = window.setMsg || window.bsafeToast || function(t) { if (typeof alert !== 'undefined') alert(t); };
  var CURRENCY_SYMBOLS = { USD: '$', GBP: '£', EUR: '€', AUD: 'A$', CAD: 'C$', CHF: 'CHF ', JPY: '¥', PLN: 'zł', SEK: 'kr', DKK: 'kr', NOK: 'kr', CZK: 'Kč', INR: '₹', BRL: 'R$', MXN: 'MX$', NZD: 'NZ$', PHP: '₱', CNY: '¥', HKD: 'HK$', SGD: 'S$', KRW: '₩', THB: '฿', ZAR: 'R', ILS: '₪', HUF: 'Ft', RON: 'lei', MYR: 'RM', IDR: 'Rp', TRY: '₺' };
  function formatPrice(usdCents, currency, rates) {
    var rate = (rates && rates[currency]) || 1;
    var amount = (usdCents / 100) * rate;
    var sym = CURRENCY_SYMBOLS[currency] || (currency + ' ');
    if (currency === 'JPY') return sym + Math.round(amount);
    return sym + amount.toFixed(2).replace(/\B(?=(\d{3})+(?!\d))/g, ',');
  }
  function esc(s){
    var d = document.createElement('div');
    d.textContent = s;
    return d.innerHTML;
  }
  function getPriceHtml(p, cur) {
    var sub = p.priceCents != null ? Number(p.priceCents) : null;
    var perm = p.priceCentsPerpetual != null ? Number(p.priceCentsPerpetual) : null;
    var rates = locale.rates || { USD: 1 };
    if (p.id === 'trial') return '<div class="price">' + formatPrice(0, cur, rates) + ' <span>per machine / month</span></div>';
    if (p.id === 'reseller') return '<div class="price">Contact for pricing</div>';
    if (p.id === 'not_for_profit') return '<div class="price">50% off for verified nonprofits</div>';
    if (sub != null && sub > 0 && perm != null && perm > 0) {
      return '<div class="price price-dual"><span class="price-option"><span class="price-amount">' + formatPrice(sub, cur, rates) + '</span> <span class="price-desc">per seat / month</span></span> <span class="price-or">or</span> <span class="price-option"><span class="price-amount">' + formatPrice(perm, cur, rates) + '</span> <span class="price-desc">per seat one-time</span></span></div>';
    }
    if (sub != null && sub > 0) return '<div class="price">' + formatPrice(sub, cur, rates) + ' <span>per machine / month</span></div>';
    return '<div class="price">Contact for pricing</div>';
  }
  function updateCardPrices() {
    var cur = locale.currency || 'USD';
    var grid = document.getElementById('pricingGrid');
    if (!grid) return;
    var cards = grid.querySelectorAll('.pricing-card');
    cards.forEach(function(card) {
      var planId = card.getAttribute('data-plan');
      var plan = plans.find(function(p) { return p.id === planId; });
      var priceEl = card.querySelector('.price');
      if (plan && priceEl) priceEl.outerHTML = getPriceHtml(plan, cur);
    });
  }
  function renderPlans(){
    var grid = document.getElementById('pricingGrid');
    if (!grid) return;
    var html = '';
    function priceHtml(p) {
      return getPriceHtml(p, locale.currency || 'USD');
    }
    function buttonLabel(p) {
      if (p.id === 'trial') return 'Start trial';
      if (p.id === 'reseller') return 'Apply for reseller';
      if (p.id === 'not_for_profit') return 'Apply for non-profit';
      var cents = p.priceCents != null ? Number(p.priceCents) : null;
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
      if (p.id === 'trial') { features.push('<li>100Gb limit</li>'); features.push('<li>1 day retention</li>'); }
      else if (policy.canEncryption) features.push('<li>AES-256 encryption</li>'); else features.push('<li class="disabled">AES-256 encryption</li>');
      if (policy.canDelta) features.push('<li>Delta / dedup backup</li>'); else features.push('<li class="disabled">Delta / dedup backup</li>');
      var fl = features.join('');
      var descOrFaq = p.id === 'reseller'
        ? '<a href="' + base + '/reseller-faq" class="pricing-card-faq-link" onclick="event.stopPropagation()">FAQ</a>'
        : p.id === 'not_for_profit'
        ? '<a href="' + base + '/nonprofit-signup" class="pricing-card-faq-link" onclick="event.stopPropagation()">Apply for non-profit</a>'
        : '<p class="desc">' + esc(p.description || '') + '</p>';
      var btn = (p.id === 'reseller' || p.id === 'not_for_profit')
        ? '<button type="button" class="btn">' + esc(buttonLabel(p)) + '</button>'
        : '<button class="btn js-select-plan" data-plan-id="' + esc(p.id) + '">' + esc(buttonLabel(p)) + '</button>';
      html += '<div class="pricing-card" data-plan="' + esc(p.id) + '"><h3>' + esc(p.name) + '</h3><p class="pricing-card-seats">' + esc(seatsText) + '</p>' + price + descOrFaq + '<ul>' + fl + '</ul>' + btn + '</div>';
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
      if (!card) return;
      var planId = card.getAttribute('data-plan') || '';
      if (planId === 'reseller') { window.location.href = base + '/reseller-signup'; return; }
      if (planId === 'not_for_profit') { window.location.href = base + '/nonprofit-signup'; return; }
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
    var isPerpetual = typeEl && typeEl.value === 'perpetual';
    var cents = isPerpetual && (selectedPlan.priceCentsPerpetual != null)
      ? Number(selectedPlan.priceCentsPerpetual) * s
      : (selectedPlan.priceCents != null ? Number(selectedPlan.priceCents) : 0) * s;
    var totalEl = document.getElementById('checkout-paid-total');
    if (totalEl) totalEl.textContent = 'Total: ' + formatPrice(cents, locale.currency || 'USD', locale.rates || { USD: 1 }) + (isPerpetual ? ' one-time' : '/month');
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
    var cents = selectedPlan.priceCents != null ? Number(selectedPlan.priceCents) : null;
    if (cents != null && cents > 0) {
      if (freeBlock) freeBlock.classList.add('hidden');
      if (paidBlock) paidBlock.classList.remove('hidden');
      if (billing.hasCard || billing.hasPaypal) {
        if (paidForm) paidForm.classList.remove('hidden');
        if (paidUnconfigured) paidUnconfigured.classList.add('hidden');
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
        var pt = document.getElementById('purchaseType');
        if (pt) {
          var hasPerpetual = selectedPlan.priceCentsPerpetual != null && selectedPlan.priceCentsPerpetual > 0;
          var opt = pt.querySelector('option[value="perpetual"]');
          if (opt) opt.disabled = !hasPerpetual;
        }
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
    var localeRes = await window.api('/api/store/locale');
    if (localeRes && !localeRes.error) {
      locale = { currency: localeRes.currency || 'USD', rates: localeRes.rates || { USD: 1 } };
      var sel = document.getElementById('storeCurrency');
      if (sel && locale.rates) {
        var keys = Object.keys(locale.rates);
        keys.sort(function(a, b) { return a === 'USD' ? -1 : (b === 'USD' ? 1 : a.localeCompare(b)); });
        sel.innerHTML = keys.map(function(c) { return '<option value="' + esc(c) + '">' + esc(c) + ' (' + (CURRENCY_SYMBOLS[c] || c) + ')</option>'; }).join('');
        sel.value = (locale.currency && keys.indexOf(locale.currency) >= 0) ? locale.currency : 'USD';
      }
    }
    var authRes = await window.api('/api/account/me');
    isAuthenticated = authRes && !authRes.error && (authRes.userId || authRes.email);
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
    var b = await window.api('/api/store/billing');
    if (b && !b.error) { billing = { hasCard: !!b.hasCard, hasPaypal: !!b.hasPaypal }; }
    renderPlans();
    var storeCurrencyEl = document.getElementById('storeCurrency');
    if (storeCurrencyEl) storeCurrencyEl.addEventListener('change', function() {
      locale.currency = this.value;
      updateCardPrices();
      if (selectedPlan) updatePaidTotal();
    });
  }
  async function purchase(){
    if (typeof window.clearMsg === 'function') window.clearMsg();
    if (!selectedPlan) return;
    var cents = selectedPlan.priceCents != null ? Number(selectedPlan.priceCents) : null;
    if (cents != null && cents > 0) {
      var s = parseInt(document.getElementById('seats-paid') && document.getElementById('seats-paid').value, 10) || 1;
      var method = (document.getElementById('paymentMethod') && document.getElementById('paymentMethod').value) || 'card';
      var purchaseType = (document.getElementById('purchaseType') && document.getElementById('purchaseType').value) || 'subscription';
      try {
        var cur = locale.currency || 'USD';
        var r = await window.api('/api/store/create-checkout', 'POST', { planId: selectedPlan.id, seats: s, paymentMethod: method, purchaseType: purchaseType, currency: cur });
        if (r.checkoutUrl) { window.location.href = r.checkoutUrl; return; }
        setMsg(r.detail || r.error || 'Checkout failed.', 'error');
      } catch(e) { setMsg('Connection error.', 'error'); }
      return;
    }
    if (selectedPlan.id === 'enterprise' || selectedPlan.id === 'reseller') { setMsg('Contact us for pricing.', 'info'); window.location.href = base + '/support'; return; }
    if (selectedPlan.id === 'not_for_profit') { setMsg('Apply for non-profit status to receive the discount.', 'info'); window.location.href = base + '/nonprofit-signup'; return; }
    var seatsEl = document.getElementById('seats');
    var s = parseInt(seatsEl && seatsEl.value, 10) || 1;
    try {
      var r = await window.api('/api/store/create-checkout', 'POST', { planId: selectedPlan.id, seats: s });
      if (r.licenseKey) {
        setMsg('License created: ' + r.licenseKey + '. Go to Account to see it.', 'success');
      } else { setMsg(r.error || 'Failed.', 'error'); }
    } catch(e) { setMsg('Connection error.', 'error'); }
  }
  loadPlans();
  var seatsEl = document.getElementById('seats');
  if (seatsEl) seatsEl.addEventListener('input', updateTotal);
  var seatsPaidEl = document.getElementById('seats-paid');
  if (seatsPaidEl) seatsPaidEl.addEventListener('input', updatePaidTotal);
  var purchaseTypeEl = document.getElementById('purchaseType');
  if (purchaseTypeEl) purchaseTypeEl.addEventListener('change', updatePaidTotal);
  var purchaseBtn = document.getElementById('purchaseBtn');
  if (purchaseBtn) purchaseBtn.addEventListener('click', purchase);
  var purchasePaidBtn = document.getElementById('purchasePaidBtn');
  if (purchasePaidBtn) purchasePaidBtn.addEventListener('click', purchase);
})();
</script>
SCRIPT;
