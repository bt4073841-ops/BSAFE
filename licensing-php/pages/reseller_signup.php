<?php
/** Reseller signup page. Form submits to /api/reseller/apply. */
$base = $basePath ?? '';
?>
<div class="wrap">
  <header class="portal-page-header">
  <h1>Reseller Program</h1>
  <p class="subtitle">Volume licensing for partners. Apply to become a BSAFE reseller and sell licenses through your web or mobile apps.</p>
  </header>
  <div class="card">
    <h3>Apply for reseller status</h3>
    <p class="text-muted mb-2">We'll review your application and get back to you with pricing and API access.</p>
    <form id="resellerForm">
      <div class="row">
        <div>
          <label for="company">Company / business name <span class="required">*</span></label>
          <input id="company" name="company" required placeholder="Acme Solutions Ltd">
        </div>
        <div>
          <label for="contactName">Contact name <span class="required">*</span></label>
          <input id="contactName" name="contactName" required placeholder="Jane Smith">
        </div>
      </div>
      <div class="row">
        <div>
          <label for="email">Email <span class="required">*</span></label>
          <input id="email" name="email" type="email" required placeholder="partner@example.com">
        </div>
        <div>
          <label for="phone">Phone</label>
          <input id="phone" name="phone" type="tel" placeholder="+1 234 567 8900">
        </div>
      </div>
      <div class="row">
        <div>
          <label for="website">Website</label>
          <input id="website" name="website" type="url" placeholder="https://example.com">
        </div>
        <div>
          <label for="country">Country / region <span class="required">*</span></label>
          <input id="country" name="country" required placeholder="United States">
        </div>
      </div>
      <div class="row">
        <div>
          <label for="expectedVolume">Expected monthly volume (machines)</label>
          <select id="expectedVolume" name="expectedVolume">
            <option value="">Select range</option>
            <option value="1-10">1 to 10</option>
            <option value="11-50">11 to 50</option>
            <option value="51-200">51 to 200</option>
            <option value="201-500">201 to 500</option>
            <option value="500+">500+</option>
          </select>
        </div>
        <div>
          <label for="salesChannels">Primary sales channels</label>
          <select id="salesChannels" name="salesChannels">
            <option value="">Select</option>
            <option value="web">Web app / SaaS</option>
            <option value="mobile">Mobile app</option>
            <option value="direct">Direct sales</option>
            <option value="msp">MSP / managed services</option>
            <option value="other">Other</option>
          </select>
        </div>
      </div>
      <div>
        <label for="integration">How do you plan to integrate BSAFE licensing?</label>
        <select id="integration" name="integration">
          <option value="">Select</option>
          <option value="api">API (purchase from our backend)</option>
          <option value="portal">Redirect to BSAFE portal</option>
          <option value="both">Both API and portal</option>
          <option value="undecided">Not yet decided</option>
        </select>
      </div>
      <div>
        <label for="taxId">Tax ID / business registration (optional)</label>
        <input id="taxId" name="taxId" placeholder="For invoicing">
      </div>
      <div>
        <label for="notes">Additional notes</label>
        <textarea id="notes" name="notes" rows="4" placeholder="Tell us about your business, target market, or any questions..."></textarea>
      </div>
      <div class="honeypot-field" aria-hidden="true" style="position:absolute;left:-9999px;width:1px;height:1px;overflow:hidden">
        <label for="website_url">Leave blank</label>
        <input type="text" id="website_url" name="website_url" tabindex="-1" autocomplete="off">
      </div>
      <button type="submit" class="btn-green btn-lg" id="submitBtn">Submit application</button>
    </form>
  </div>
  <p class="mt-2 text-muted">Questions? <a href="<?= $base ?>/reseller-faq">Reseller FAQ</a> (discounts, tiers, how to qualify) | <a href="<?= $base ?>/support">Contact support</a> | <a href="<?= $base ?>/store">View plans</a></p>
</div>
<?php
$GLOBALS['reseller_signup_script'] = <<<SCRIPT
<script>
var setMsg = window.setMsg || function(){};
document.getElementById('resellerForm').addEventListener('submit', async function(e){
  e.preventDefault();
  var btn = document.getElementById('submitBtn');
  btn.disabled = true;
  try {
    var r = await window.api('/api/reseller/apply', 'POST', {
      company: document.getElementById('company').value.trim(),
      contactName: document.getElementById('contactName').value.trim(),
      email: document.getElementById('email').value.trim(),
      phone: document.getElementById('phone').value.trim() || null,
      website: document.getElementById('website').value.trim() || null,
      country: document.getElementById('country').value.trim(),
      expectedVolume: document.getElementById('expectedVolume').value || null,
      salesChannels: document.getElementById('salesChannels').value || null,
      integration: document.getElementById('integration').value || null,
      taxId: document.getElementById('taxId').value.trim() || null,
      notes: document.getElementById('notes').value.trim() || null,
      website_url: document.getElementById('website_url') ? document.getElementById('website_url').value.trim() || null : null
    });
    if (r.status === 'ok') {
      setMsg('Application submitted. We will review and contact you shortly.', 'success');
      document.getElementById('resellerForm').reset();
    } else {
      setMsg(r.error || 'Submission failed. Please try again.', 'error');
    }
  } catch (err) {
    setMsg('Connection error. Please try again.', 'error');
  }
  btn.disabled = false;
});
</script>
SCRIPT;