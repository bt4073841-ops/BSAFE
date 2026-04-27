<?php
/**
 * Public Data Processing Agreement page (audit W14.A).
 * Canonical URL: {siteUrl}{basePath}/legal/dpa
 *
 * Renders the GDPR Article 28 / UK GDPR Article 28 template that we
 * countersign for customers on request. The "Request signed copy"
 * button POSTs to /api/legal/request-dpa (audit W14.B) which emits an
 * audit event the admin acts on within 5 business days.
 */
$base = $basePath ?? '';
$company = $BRANDING['companyName'] ?? 'BSAFE Software';
$domain = $BRANDING['domain'] ?? 'bsafesoft.com';
$legalEmail = 'legal@' . $domain;
$securityEmail = 'security@' . $domain;
?>
<div class="wrap legal-page">
  <header class="portal-page-header">
    <h1>Data Processing Agreement</h1>
    <p class="subtitle text-muted">GDPR Article 28 / UK GDPR Article 28 template &mdash; last updated April 2026.</p>
  </header>

  <div class="card legal-card">
    <p>
      This page publishes the Data Processing Agreement (&ldquo;DPA&rdquo;) that
      <strong><?= esc_title($company) ?></strong> offers to customers acting as
      data controllers. Procurement and security reviewers can read the exact
      terms here in advance of contract signature; the canonical, signable
      version lives in the source repository at
      <code>docs/legal/DPA_TEMPLATE.md</code>.
    </p>

    <p>
      To execute this DPA, send a written request to
      <a href="mailto:<?= esc_attr($legalEmail) ?>"><?= esc_title($legalEmail) ?></a>
      naming your registered entity and an authorised signatory. We return a
      countersigned copy within <strong>5 business days</strong>. If you have an
      account on this portal you can also use the form below to file the request
      and we will reply to your account email.
    </p>

    <h2 class="legal-h2">Section 1: Parties and effective date</h2>
    <p>The DPA is between you (the Controller) and <?= esc_title($company) ?> (the Processor) and supplements the Master Subscription Agreement / User Agreement between us. Where there is conflict on data-protection matters, the DPA prevails.</p>

    <h2 class="legal-h2">Section 2: Scope of processing</h2>
    <ul class="legal-list">
      <li><strong>Subject matter.</strong> Processing necessary for us to deliver the BSAFE backup, restore, manager, and licensing services.</li>
      <li><strong>Duration.</strong> The term of the underlying agreement, plus the retention windows in section 9.</li>
      <li><strong>Nature.</strong> Storage of backup payloads (encrypted at rest), retention metadata, audit logs of operator and agent actions, and licensing identifiers.</li>
      <li><strong>Purpose.</strong> Provision of the contracted backup and restore service, license entitlement enforcement, and diagnostic support.</li>
    </ul>

    <h2 class="legal-h2">Section 3: Controller instructions</h2>
    <p>We process personal data only on documented instructions from you, including the configuration you choose inside the BSAFE products. If we believe an instruction infringes data-protection law we will notify you without delay and may suspend that processing.</p>

    <h2 class="legal-h2">Section 4: Confidentiality and access control</h2>
    <p>Persons authorised to process personal data have committed to confidentiality and least-privilege access. Access to customer backup payloads is limited to the on-call engineer named in an open ticket, or members of the platform-operations rota for break-glass restores under two-person review. All access is logged.</p>

    <h2 class="legal-h2">Section 5: Security of processing (Article 32)</h2>
    <ul class="legal-list">
      <li><strong>Encryption at rest:</strong> AES-256-GCM per chunk, derived per-repository via PBKDF2 from a customer-supplied passphrase or customer-managed key. We cannot decrypt customer backups without that key material.</li>
      <li><strong>Encryption in transit:</strong> TLS 1.2+ for manager, agent, and licensing endpoints.</li>
      <li><strong>Integrity:</strong> per-chunk authenticated tags; atomic, fsync-committed manifests; end-to-end <code>verify</code> command.</li>
      <li><strong>Resilience and restoration:</strong> the customer can restore at any time using the standard <code>restore</code> flow without involving us.</li>
      <li><strong>Testing:</strong> annual external review (<a href="https://github.com/" rel="noopener">AUDIT_2026_04.md</a> in the public repo, with closure mapping in AUDIT_2026_04_CLOSURE.md) plus build-integrity tests on every PR.</li>
    </ul>

    <h2 class="legal-h2">Section 6: Sub-processors</h2>
    <p>You authorise the sub-processors listed on the <a href="<?= esc_attr($base . '/legal/sub-processors') ?>">sub-processors page</a>. We bind each sub-processor by written contract to data-protection obligations no less protective than this DPA, and we notify you in writing at least <strong>30 calendar days</strong> before adding or replacing one. You may object on reasonable grounds.</p>

    <h2 class="legal-h2">Section 7: International transfers</h2>
    <p>For controllers in the EEA, UK, or Switzerland, the DPA incorporates the European Commission Standard Contractual Clauses (Implementing Decision (EU) 2021/914), Module 2, with Option 1 docking clause. For UK controllers, the UK International Data Transfer Addendum (version B1.0) applies.</p>

    <h2 class="legal-h2">Section 8: Data-subject rights</h2>
    <p>We assist you in fulfilling data-subject requests. The portal provides <code>/api/account/export</code> for access and portability, account-side erase via <code>/api/account/erase</code>, and we will action restriction or objection requests within 30 days of a support ticket.</p>

    <h2 class="legal-h2">Section 9: Personal-data breach notification</h2>
    <p>We notify you of any personal-data breach without undue delay, and in any event <strong>within 48 hours</strong> of becoming aware. Our primary breach contact is <a href="mailto:<?= esc_attr($securityEmail) ?>"><?= esc_title($securityEmail) ?></a>; the corresponding security disclosure policy and PGP key are at <a href="<?= esc_attr($base . '/legal/security') ?>">/legal/security</a> and <code>/.well-known/security.txt</code>.</p>

    <h2 class="legal-h2">Section 10: Audit and inspection</h2>
    <p>Once per twelve-month period, on at least 30 calendar days written notice and at your expense, you may inspect our processing under the DPA. We may satisfy the audit by providing the latest external audit report, the closure summary, and pen-test summaries available under NDA.</p>

    <h2 class="legal-h2">Section 11: Return or deletion</h2>
    <p>On termination of the underlying agreement and at your choice, we will within 30 calendar days either return or destroy all personal data, except records we must retain by law (see retention table in the canonical template).</p>

    <h2 class="legal-h2">Section 12: Annex A &mdash; sub-processors</h2>
    <p>See <a href="<?= esc_attr($base . '/legal/sub-processors') ?>">/legal/sub-processors</a> for the current production list with named providers and dates.</p>

    <h2 class="legal-h2">Section 13: Annex B &mdash; technical and organisational measures</h2>
    <p>The detailed measures are in the <a href="<?= esc_attr($base . '/legal/security') ?>">security page</a> and the public threat model in the source repo at <code>docs/SECURITY_THREAT_MODEL.md</code>.</p>
  </div>

  <div class="card legal-card legal-cta">
    <h2 class="legal-h2">Request a countersigned DPA</h2>
    <p>
      Use this form to ask us to countersign the DPA against your account.
      We will reply to your account email within 5 business days. If you do not
      have a portal account yet, please email
      <a href="mailto:<?= esc_attr($legalEmail) ?>"><?= esc_title($legalEmail) ?></a>
      with your registered entity, point of contact, and the data
      controller(s) the DPA should name.
    </p>

    <div id="dpa-request-status" role="status" aria-live="polite" class="dpa-status"></div>
    <form id="dpa-request-form" class="dpa-form" autocomplete="off">
      <label class="dpa-label" for="dpa-entity">Registered entity name</label>
      <input class="dpa-input" id="dpa-entity" name="entity" type="text" maxlength="200" required placeholder="ACME Holdings GmbH">

      <label class="dpa-label" for="dpa-contact">Authorised signatory (name + role)</label>
      <input class="dpa-input" id="dpa-contact" name="contact" type="text" maxlength="200" required placeholder="Jane Doe, DPO">

      <label class="dpa-label" for="dpa-jurisdiction">Jurisdiction (for SCC / UK addendum)</label>
      <input class="dpa-input" id="dpa-jurisdiction" name="jurisdiction" type="text" maxlength="100" placeholder="EU member state, UK, or other">

      <label class="dpa-label" for="dpa-notes">Notes (optional)</label>
      <textarea class="dpa-input" id="dpa-notes" name="notes" rows="3" maxlength="2000" placeholder="Special requirements, e.g. Module 2 + Module 3 controller-to-controller chain"></textarea>

      <button type="submit" class="dpa-submit">Request signed DPA</button>
      <p class="dpa-hint text-muted">You must be signed in. We log your account email + the entity above as part of the request audit trail.</p>
    </form>
  </div>
</div>
<style>
.legal-page .legal-h2{font-size:1.05rem;color:#e5e7eb;margin:1.25rem 0 .5rem}
.legal-page .legal-list{margin:.5rem 0 0;padding-left:1.25rem;color:#d1d5db;line-height:1.55}
.legal-page .legal-list li{margin-bottom:.65rem}
.legal-page .legal-card p{color:#d1d5db;line-height:1.55}
.legal-page .legal-card a{color:#93c5fd}
.legal-page .legal-cta{margin-top:1rem}
.legal-page .dpa-form{display:flex;flex-direction:column;gap:.5rem;max-width:520px}
.legal-page .dpa-label{font-size:.85rem;color:#9ca3af;margin-top:.5rem}
.legal-page .dpa-input{background:#0b1220;border:1px solid #374151;color:#e5e7eb;border-radius:.35rem;padding:.5rem .65rem;font:inherit}
.legal-page .dpa-submit{margin-top:.75rem;background:#2563eb;color:#fff;border:0;padding:.55rem 1rem;border-radius:.35rem;cursor:pointer;font-weight:600;align-self:flex-start}
.legal-page .dpa-submit[disabled]{opacity:.6;cursor:wait}
.legal-page .dpa-hint{font-size:.78rem;margin-top:.4rem}
.legal-page .dpa-status{margin-bottom:.6rem;font-size:.9rem}
.legal-page .dpa-status.dpa-ok{color:#86efac}
.legal-page .dpa-status.dpa-err{color:#fca5a5}
</style>
<?php
$GLOBALS['dpa_script'] = <<<'JS'
(function(){
  var form = document.getElementById('dpa-request-form');
  var status = document.getElementById('dpa-request-status');
  if (!form || !status) return;

  function setStatus(text, kind){
    status.textContent = text || '';
    status.classList.remove('dpa-ok', 'dpa-err');
    if (kind) status.classList.add('dpa-' + kind);
  }

  form.addEventListener('submit', function(ev){
    ev.preventDefault();
    var btn = form.querySelector('button[type="submit"]');
    if (btn) btn.disabled = true;
    setStatus('Submitting...', null);

    var body = {
      entity: form.entity.value.trim(),
      contact: form.contact.value.trim(),
      jurisdiction: form.jurisdiction.value.trim(),
      notes: form.notes.value.trim()
    };
    var headers = {'Content-Type':'application/json','Accept':'application/json'};
    var meta = document.querySelector('meta[name="csrf-token"]');
    if (meta) headers['X-CSRF-Token'] = meta.getAttribute('content') || '';

    fetch('/api/legal/request-dpa', {
      method: 'POST',
      credentials: 'same-origin',
      headers: headers,
      body: JSON.stringify(body)
    }).then(function(r){
      return r.json().then(function(j){ return {ok:r.ok, body:j}; });
    }).then(function(res){
      if (res.ok && res.body && res.body.status === 'ok') {
        setStatus('Request received. We will reply to your account email within 5 business days. Reference: ' + (res.body.requestId || 'N/A'), 'ok');
        form.reset();
      } else {
        var msg = (res.body && res.body.error) ? res.body.error : 'Request failed. Please try again or email legal@bsafesoft.com.';
        if (res.body && res.body.unauthorized) msg = 'Please sign in first, then re-submit.';
        setStatus(msg, 'err');
      }
    }).catch(function(){
      setStatus('Network error. Please try again or email legal@bsafesoft.com.', 'err');
    }).then(function(){
      if (btn) btn.disabled = false;
    });
  });
})();
JS;
