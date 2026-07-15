<?php
/** Store page. Plans loaded via JS from /api/plans. Single-page checkout with a live order summary. */
$base = $basePath ?? '';
?>
<div class="wrap-wide store-wrap">
  <header class="portal-page-header portal-page-header--center">
  <h1>Plans &amp; Pricing</h1>
  <p class="subtitle" id="storeSubtitleDefault">Choose the plan that fits your setup</p>
  <p class="subtitle hidden" id="storeSubtitleOnetime" style="font-weight:400;color:#9ca3af;font-size:1rem;max-width:32rem;margin-left:auto;margin-right:auto">One payment per seat, yours to keep. No monthly subscription on this store. Browse without an account; sign in at checkout.</p>
  <p class="text-muted" style="margin:0.5rem 0 0;font-size:0.9rem">All prices in USD. <a href="<?= $base ?>/refund-policy">Refund policy</a></p>
  </header>
  <div class="store-layout">
    <div class="store-main">
      <div class="pricing-grid hydrate-pending" id="pricingGrid"><span class="bsafe-spinner"></span> Loading plans...</div>
    </div>
    <aside class="store-summary">
      <div class="order-summary-card" id="orderSummary">
        <h3>Order summary</h3>
        <p class="summary-empty" id="summaryEmpty">Pick a plan to see your total and check out. You can browse without an account; sign in at checkout.</p>
        <div id="summaryContent" class="hidden"></div>
      </div>
    </aside>
  </div>
</div>
<?php
$GLOBALS['store_script'] = <<<SCRIPT
<script>
(function(){
  var base = window.BSAFE_BASE_PATH || '';
  var storeUrl = base + '/store';
  var loginCheckoutHref = base + '/login?redirect=' + encodeURIComponent(storeUrl);
  var signupCheckoutHref = base + '/signup?redirect=' + encodeURIComponent(storeUrl);
  var plans = [];
  var offerSubscriptions = false;
  var billing = { hasCard: false, hasPaypal: false };
  var isAuthenticated = false;
  var setMsg = window.setMsg || window.bsafeToast || function(t) { if (typeof alert !== 'undefined') alert(t); };
  var UNLIMITED = 999999;

  function formatPrice(usdCents) {
    var amount = (Number(usdCents) / 100).toFixed(2);
    var parts = amount.split('.');
    parts[0] = parts[0].replace(/\B(?=(\d{3})+(?!\d))/g, ',');
    return '$' + parts.join('.');
  }
  function esc(s){
    var d = document.createElement('div');
    d.textContent = s == null ? '' : s;
    return d.innerHTML;
  }

  /* ---------- Plans grid (unchanged pricing display logic) ---------- */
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
  function buttonLabel(p) {
    if (p.id === 'trial') return 'Start trial';
    if (p.id === 'reseller') return 'Apply for reseller';
    if (p.id === 'not_for_profit') {
      var nc = p.priceCents != null ? Number(p.priceCents) : null;
      var npc = p.priceCentsPerpetual != null ? Number(p.priceCentsPerpetual) : null;
      if (!offerSubscriptions && npc != null && npc > 0) return 'Select';
      if (offerSubscriptions && nc != null && nc > 0) return 'Select';
      return (nc != null && nc > 0) ? 'Select' : 'Apply for non-profit';
    }
    var cents = p.priceCents != null ? Number(p.priceCents) : null;
    var pc = p.priceCentsPerpetual != null ? Number(p.priceCentsPerpetual) : null;
    if (!offerSubscriptions) {
      if (pc != null && pc > 0) return 'Select';
      return 'Get started';
    }
    if (cents != null && cents > 0) return 'Select';
    return 'Get started';
  }
  function machineRange(policy) {
    var min = policy.minMachines != null ? Number(policy.minMachines) : 1;
    var max = policy.maxMachines != null ? Number(policy.maxMachines) : 1;
    if (max >= UNLIMITED) return min + '\u2013Unlimited';
    if (min === max) return min + (min === 1 ? ' seat' : ' seats');
    return min + '\u2013' + max;
  }
  function seatsDisplay(policy) {
    var r = machineRange(policy);
    var max = policy.maxMachines != null ? Number(policy.maxMachines) : 1;
    return (r.indexOf('\u2013') >= 0 || max >= UNLIMITED) ? r + ' seats' : r;
  }
  function seatBounds(policy) {
    var min = policy.minMachines != null ? Number(policy.minMachines) : 1;
    var max = Math.min(500, (policy.maxMachines != null && policy.maxMachines < UNLIMITED) ? Number(policy.maxMachines) : 500);
    if (max < min) max = min;
    return { min: min, max: max };
  }
  function renderPlans(){
    var grid = document.getElementById('pricingGrid');
    if (!grid) return;
    var html = '';
    for (var i = 0; i < plans.length; i++) {
      var p = plans[i];
      var policy = p.policy || {};
      var price = getPriceHtml(p);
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
    cards.forEach(function(card){
      card.addEventListener('mouseenter', function(){ if (!card.classList.contains('selected')) card.classList.add('featured'); });
      card.addEventListener('mouseleave', function(){ card.classList.remove('featured'); });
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

  /* ---------- Order summary (single-page checkout) ---------- */
  var state = { plan: null, mode: 'free', seats: 1, purchaseType: 'subscription', paymentMethod: 'card' };

  function markSelectedCard(id){
    var cards = document.querySelectorAll('#pricingGrid .pricing-card');
    cards.forEach(function(c){
      var on = c.getAttribute('data-plan') === id;
      c.classList.toggle('selected', on);
      if (on) c.classList.remove('featured');
    });
  }

  function planPrices(p){
    return {
      sub: p.priceCents != null ? Number(p.priceCents) : null,
      perm: p.priceCentsPerpetual != null ? Number(p.priceCentsPerpetual) : null
    };
  }

  function classify(p){
    if (p.id === 'reseller') return { mode: 'apply', label: 'Apply for reseller', href: base + '/reseller-signup', note: 'Reseller pricing is tailored to volume. Apply and we will get you set up.' };
    var pr = planPrices(p);
    if (p.id === 'not_for_profit') {
      var hasNp = offerSubscriptions ? (pr.sub != null && pr.sub > 0) : (pr.perm != null && pr.perm > 0);
      if (!hasNp) return { mode: 'apply', label: 'Apply for non-profit', href: base + '/nonprofit-signup', note: 'Verify your non-profit status to unlock 50% off Small Business rates.' };
    }
    var isPaid = (pr.sub != null && pr.sub > 0) || (pr.perm != null && pr.perm > 0);
    if (isPaid) {
      if (!billing.hasCard && !billing.hasPaypal) return { mode: 'paid_unconfigured' };
      return { mode: 'paid' };
    }
    if (p.id === 'enterprise') return { mode: 'apply', label: 'Contact us', href: base + '/support', note: 'Enterprise pricing is custom. Contact us and we will tailor a quote.' };
    return { mode: 'free' };
  }

  function seg(id, ariaLabel, options){
    var h = '<div class="segmented" id="' + id + '" role="group" aria-label="' + esc(ariaLabel) + '">';
    for (var i = 0; i < options.length; i++) {
      var o = options[i];
      h += '<button type="button" data-val="' + esc(o.val) + '" aria-pressed="' + (o.on ? 'true' : 'false') + '"' + (o.disabled ? ' disabled' : '') + '>' + esc(o.label) + '</button>';
    }
    return h + '</div>';
  }

  function renderSummary(){
    var p = state.plan;
    var empty = document.getElementById('summaryEmpty');
    var content = document.getElementById('summaryContent');
    if (!p || !content) return;
    if (empty) empty.classList.add('hidden');
    content.classList.remove('hidden');

    var info = classify(p);
    state.mode = info.mode;
    var policy = p.policy || {};
    var bounds = seatBounds(policy);
    if (state.seats < bounds.min) state.seats = bounds.min;
    if (state.seats > bounds.max) state.seats = bounds.max;

    var html = '<p class="summary-plan-name">' + esc(p.name) + '</p>'
      + '<p class="summary-plan-range">' + esc(seatsDisplay(policy)) + '</p>';

    if (info.mode === 'apply') {
      html += '<p class="summary-note" style="margin-top:0">' + esc(info.note || '') + '</p>'
        + '<div class="summary-actions"><a class="btn btn-lg" href="' + info.href + '">' + esc(info.label) + '</a></div>';
      content.innerHTML = html;
      return;
    }

    if (info.mode === 'paid_unconfigured') {
      html += '<p class="summary-note" style="margin-top:0">This plan requires payment. Card or PayPal checkout is not configured yet, so it cannot be purchased right now.</p>';
      content.innerHTML = html;
      return;
    }

    var pr = planPrices(p);
    var isPaid = info.mode === 'paid';

    // Seats
    var stepperDisabled = bounds.min === bounds.max;
    html += '<div class="summary-field"><label for="sumSeats">Machines (seats)</label>'
      + '<div class="seat-stepper">'
      + '<button type="button" id="sumSeatMinus" aria-label="Fewer seats"' + (stepperDisabled ? ' disabled' : '') + '>\u2212</button>'
      + '<input id="sumSeats" type="number" inputmode="numeric" value="' + state.seats + '" min="' + bounds.min + '" max="' + bounds.max + '"' + (stepperDisabled ? ' readonly' : '') + '>'
      + '<button type="button" id="sumSeatPlus" aria-label="More seats"' + (stepperDisabled ? ' disabled' : '') + '>+</button>'
      + '</div></div>';

    if (isPaid) {
      var hasSub = pr.sub != null && pr.sub > 0;
      var hasPerm = pr.perm != null && pr.perm > 0;
      // Billing period toggle only when subscriptions are offered and both options exist.
      if (offerSubscriptions && hasSub) {
        if (state.purchaseType === 'perpetual' && !hasPerm) state.purchaseType = 'subscription';
        html += '<div class="summary-field"><label>Billing</label>'
          + seg('sumTypeSeg', 'Billing period', [
              { val: 'subscription', label: 'Monthly', on: state.purchaseType === 'subscription' },
              { val: 'perpetual', label: 'One-time', on: state.purchaseType === 'perpetual', disabled: !hasPerm }
            ])
          + '</div>';
      } else {
        state.purchaseType = 'perpetual';
      }
      // Payment method toggle when more than one is configured.
      if (billing.hasCard && billing.hasPaypal) {
        if (state.paymentMethod === 'card' && !billing.hasCard) state.paymentMethod = 'paypal';
        if (state.paymentMethod === 'paypal' && !billing.hasPaypal) state.paymentMethod = 'card';
        var isSub = offerSubscriptions && state.purchaseType === 'subscription';
        if (isSub && state.paymentMethod === 'paypal') state.paymentMethod = 'card';
        html += '<div class="summary-field"><label>Payment method</label>'
          + seg('sumMethodSeg', 'Payment method', [
              { val: 'card', label: 'Card', on: state.paymentMethod === 'card' },
              { val: 'paypal', label: 'PayPal', on: state.paymentMethod === 'paypal', disabled: isSub }
            ])
          + '</div>';
      } else {
        state.paymentMethod = billing.hasCard ? 'card' : 'paypal';
      }
      html += '<div class="summary-divider"></div>'
        + '<div class="summary-row"><span class="summary-label">Price per seat</span><span id="sumUnitVal"></span></div>'
        + '<div class="summary-row"><span class="summary-label">Seats</span><span id="sumSeatsVal"></span></div>'
        + '<div class="summary-total"><span class="summary-total-label">Total</span><span><span class="summary-total-amount" id="sumTotalAmount"></span><span class="summary-total-suffix" id="sumTotalSuffix"></span></span></div>';
    } else {
      html += '<div class="summary-divider"></div>'
        + '<div class="summary-row"><span class="summary-label">Seats</span><span id="sumSeatsVal"></span></div>'
        + '<div class="summary-total"><span class="summary-total-label">Total</span><span><span class="summary-total-amount" id="sumTotalAmount">Free</span></span></div>';
    }

    // Action / auth
    html += '<div class="summary-actions" id="sumActions"></div>';
    if (!isAuthenticated) {
      html += '<p class="summary-note">New to BSAFE? <a href="' + signupCheckoutHref + '">Create an account</a>.</p>';
    }
    content.innerHTML = html;

    // Action button
    var actions = document.getElementById('sumActions');
    if (!isAuthenticated) {
      actions.innerHTML = '<a class="btn btn-green btn-lg" href="' + loginCheckoutHref + '">Sign in to continue</a>';
    } else if (isPaid) {
      actions.innerHTML = '<button type="button" class="btn btn-green btn-lg" id="sumCheckoutBtn">Complete purchase</button>';
      document.getElementById('sumCheckoutBtn').addEventListener('click', purchase);
    } else {
      var freeLabel = p.id === 'trial' ? 'Start trial' : 'Get license';
      actions.innerHTML = '<button type="button" class="btn btn-green btn-lg" id="sumCheckoutBtn">' + esc(freeLabel) + '</button>';
      document.getElementById('sumCheckoutBtn').addEventListener('click', purchase);
    }

    bindSummaryControls();
    updateTotal();
  }

  function clampSeats(v){
    var p = state.plan; if (!p) return 1;
    var bounds = seatBounds(p.policy || {});
    v = parseInt(v, 10);
    if (isNaN(v)) v = bounds.min;
    if (v < bounds.min) v = bounds.min;
    if (v > bounds.max) v = bounds.max;
    return v;
  }

  function bindSummaryControls(){
    var seatsInp = document.getElementById('sumSeats');
    var minus = document.getElementById('sumSeatMinus');
    var plus = document.getElementById('sumSeatPlus');
    if (seatsInp) {
      seatsInp.addEventListener('input', function(){ state.seats = parseInt(seatsInp.value, 10) || state.seats; updateTotal(); });
      seatsInp.addEventListener('blur', function(){ seatsInp.value = clampSeats(seatsInp.value); state.seats = parseInt(seatsInp.value, 10); updateTotal(); });
    }
    if (minus) minus.addEventListener('click', function(){ seatsInp.value = clampSeats((parseInt(seatsInp.value, 10) || state.seats) - 1); state.seats = parseInt(seatsInp.value, 10); updateTotal(); });
    if (plus) plus.addEventListener('click', function(){ seatsInp.value = clampSeats((parseInt(seatsInp.value, 10) || state.seats) + 1); state.seats = parseInt(seatsInp.value, 10); updateTotal(); });

    var typeSeg = document.getElementById('sumTypeSeg');
    if (typeSeg) typeSeg.addEventListener('click', function(e){
      var b = e.target.closest('button'); if (!b || b.disabled) return;
      state.purchaseType = b.getAttribute('data-val');
      setPressed(typeSeg, state.purchaseType);
      // PayPal is card-only for subscriptions; re-render to reflect method availability.
      renderSummary();
    });
    var methodSeg = document.getElementById('sumMethodSeg');
    if (methodSeg) methodSeg.addEventListener('click', function(e){
      var b = e.target.closest('button'); if (!b || b.disabled) return;
      state.paymentMethod = b.getAttribute('data-val');
      setPressed(methodSeg, state.paymentMethod);
    });
  }

  function setPressed(container, val){
    container.querySelectorAll('button').forEach(function(b){
      b.setAttribute('aria-pressed', b.getAttribute('data-val') === val ? 'true' : 'false');
    });
  }

  function updateTotal(){
    var p = state.plan; if (!p) return;
    var seatsVal = document.getElementById('sumSeatsVal');
    var s = state.seats || 1;
    if (seatsVal) seatsVal.textContent = String(s);
    if (state.mode !== 'paid') return;
    var pr = planPrices(p);
    var isPerpetual = !offerSubscriptions || state.purchaseType === 'perpetual';
    var unit = isPerpetual
      ? (pr.perm != null ? pr.perm : 0)
      : (pr.sub != null ? pr.sub : 0);
    var unitEl = document.getElementById('sumUnitVal');
    var amountEl = document.getElementById('sumTotalAmount');
    var suffixEl = document.getElementById('sumTotalSuffix');
    if (unitEl) unitEl.textContent = formatPrice(unit) + (isPerpetual ? '' : '/mo');
    if (amountEl) amountEl.textContent = formatPrice(unit * s);
    if (suffixEl) suffixEl.textContent = isPerpetual ? ' one-time' : '/month';
  }

  function selectPlan(id){
    var p = plans.find(function(x){ return x.id === id; });
    if (!p) return;
    state.plan = p;
    var bounds = seatBounds(p.policy || {});
    state.seats = bounds.min;
    var pr = planPrices(p);
    state.purchaseType = (offerSubscriptions && pr.sub != null && pr.sub > 0) ? 'subscription' : 'perpetual';
    state.paymentMethod = billing.hasCard ? 'card' : (billing.hasPaypal ? 'paypal' : 'card');
    markSelectedCard(id);
    renderSummary();
    var card = document.getElementById('orderSummary');
    if (card && window.matchMedia && !window.matchMedia('(min-width:1000px)').matches) {
      card.scrollIntoView({ behavior: 'smooth', block: 'start' });
    }
  }

  async function purchase(){
    if (typeof window.clearMsg === 'function') window.clearMsg();
    var p = state.plan;
    if (!p) return;
    var pr = planPrices(p);
    var s = clampSeats(state.seats);

    if ((pr.sub != null && pr.sub > 0) || (pr.perm != null && pr.perm > 0)) {
      var method = state.paymentMethod || 'card';
      var purchaseType = offerSubscriptions ? (state.purchaseType || 'subscription') : 'perpetual';
      try {
        var r = await window.api('/api/store/create-checkout', 'POST', { planId: p.id, seats: s, paymentMethod: method, purchaseType: purchaseType });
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

    if (p.id === 'enterprise' || p.id === 'reseller') { setMsg('Contact us for pricing.', 'info'); window.location.href = base + '/support'; return; }
    if (p.id === 'not_for_profit') {
      if (!offerSubscriptions) {
        if (pr.perm == null || pr.perm <= 0) { setMsg('Apply for nonprofit verification to unlock pricing.', 'info'); window.location.href = base + '/nonprofit-signup'; return; }
      } else if (pr.sub == null || pr.sub <= 0) {
        setMsg('Apply for nonprofit verification to unlock pricing.', 'info'); window.location.href = base + '/nonprofit-signup'; return;
      }
    }
    try {
      var fr = await window.api('/api/store/create-checkout', 'POST', { planId: p.id, seats: s });
      if (fr.redirecting) return;
      if (fr.licenseKey) {
        setMsg('License created: ' + fr.licenseKey + '. Go to Account to see it.', 'success');
      } else {
        var freeMsg = fr.error || 'Failed.';
        if (fr.code === 'sign_in_required' || fr.unauthorized) {
          freeMsg = 'Your session expired. Sign in again, then complete checkout.';
        } else if (fr.code === 'nonprofit_required') {
          freeMsg = 'Apply for nonprofit verification first, then you can get this plan.';
        } else if (fr.code === 'rate_limit_checkout') {
          freeMsg = 'Too many checkout attempts. Wait a minute and try again.';
        }
        setMsg(freeMsg, 'error');
      }
    } catch(e) { setMsg('Connection error.', 'error'); }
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

  loadPlans();
})();
</script>
SCRIPT;
