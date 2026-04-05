<?php
/** Nonprofit application page. Form submits to /api/nonprofit/apply. */
$base = $basePath ?? '';
?>
<div class="wrap">
  <header class="portal-page-header">
  <h1>Nonprofit Discount</h1>
  <p class="subtitle">Verified nonprofits pay half of Small Business per-seat rates on any paid plan (seat and repo limits still follow the plan you choose). Apply here first; after approval, sign in and purchase from the store.</p>
  </header>
  <div class="card">
    <h3>Apply for nonprofit status</h3>
    <p class="text-muted mb-2">We will verify your nonprofit status and contact you with next steps. You may need to provide proof of 501(c)(3) or equivalent status.</p>
    <form id="nonprofitForm">
      <div class="row">
        <div>
          <label for="orgName">Organization name <span class="required">*</span></label>
          <input id="orgName" name="orgName" required placeholder="Example Charity Inc">
        </div>
        <div>
          <label for="contactName">Contact name <span class="required">*</span></label>
          <input id="contactName" name="contactName" required placeholder="Jane Smith">
        </div>
      </div>
      <div class="row">
        <div>
          <label for="email">Email <span class="required">*</span></label>
          <input id="email" name="email" type="email" required placeholder="contact@charity.org">
        </div>
        <div>
          <label for="phone">Phone</label>
          <input id="phone" name="phone" type="tel" placeholder="+1 234 567 8900">
        </div>
      </div>
      <div class="row">
        <div>
          <label for="website">Website</label>
          <input id="website" name="website" type="url" placeholder="https://example.org">
        </div>
        <div>
          <label for="country">Country / region <span class="required">*</span></label>
          <input id="country" name="country" required placeholder="United States">
        </div>
      </div>
      <div>
        <label for="taxId">Tax ID or registration number (optional)</label>
        <input id="taxId" name="taxId" placeholder="EIN, charity number, etc.">
      </div>
      <div>
        <label for="notes">Tell us about your organization and how you plan to use BSAFE</label>
        <textarea id="notes" name="notes" rows="4" placeholder="Brief description of your mission, expected number of machines, and any questions..."></textarea>
      </div>
      <div class="honeypot-field" aria-hidden="true" style="position:absolute;left:-9999px;width:1px;height:1px;overflow:hidden">
        <label for="website_url">Leave blank</label>
        <input type="text" id="website_url" name="website_url" tabindex="-1" autocomplete="off">
      </div>
      <button type="submit" class="btn-green btn-lg" id="submitBtn">Submit application</button>
    </form>
  </div>
  <p class="mt-2 text-muted">Questions? <a href="<?= $base ?>/support">Contact support</a> | <a href="<?= $base ?>/store">View plans</a></p>
</div>
<?php
$GLOBALS['nonprofit_signup_script'] = <<<SCRIPT
<script>
var setMsg = window.setMsg || function(){};
document.getElementById('nonprofitForm').addEventListener('submit', async function(e){
  e.preventDefault();
  var btn = document.getElementById('submitBtn');
  btn.disabled = true;
  try {
    var r = await window.api('/api/nonprofit/apply', 'POST', {
      orgName: document.getElementById('orgName').value.trim(),
      contactName: document.getElementById('contactName').value.trim(),
      email: document.getElementById('email').value.trim(),
      phone: document.getElementById('phone').value.trim() || null,
      website: document.getElementById('website').value.trim() || null,
      country: document.getElementById('country').value.trim(),
      taxId: document.getElementById('taxId').value.trim() || null,
      notes: document.getElementById('notes').value.trim() || null,
      website_url: document.getElementById('website_url').value.trim() || null
    });
    if (r.status === 'ok') {
      setMsg('Application submitted. We will verify your nonprofit status and contact you shortly.', 'success');
      document.getElementById('nonprofitForm').reset();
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
