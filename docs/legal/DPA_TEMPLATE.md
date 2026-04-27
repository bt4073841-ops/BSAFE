# Data Processing Agreement (template)

**Status: template, not a signed agreement.** This document is supplied
under audit residual W13.B as the GDPR Article 28 / UK GDPR Article 28
template that BSAFE Software offers to customers acting as data
controllers. To execute this DPA, a customer fills in the placeholder
fields in section 0 and returns a signed copy to `legal@bsafesoft.com`.

> If you are a BSAFE customer and you need a signed DPA before going to
> production, send a written request to `legal@bsafesoft.com`. We will
> return a customer-specific countersigned copy within 5 business days.
> This template is published so that procurement and security reviewers
> can read the exact terms in advance.

---

## 0. Parties and effective date

| Field | Value |
|-------|-------|
| Controller (Customer) | _______________________________ |
| Controller registered address | _______________________________ |
| Controller representative (name, role) | _______________________________ |
| Processor (Provider) | BSAFE Software, [registered entity], [registered address] |
| Processor representative | Data Protection Officer, BSAFE Software, `dpo@bsafesoft.com` |
| Effective date | _______________________________ |
| Underlying agreement | The "Master Subscription Agreement" or "User Agreement" between the parties dated _____, hereafter the **Principal Agreement** |

This Data Processing Agreement (**DPA**) supplements the Principal
Agreement. Where there is conflict between this DPA and the Principal
Agreement on data-protection matters, this DPA prevails.

---

## 1. Definitions

The terms **personal data**, **processing**, **controller**,
**processor**, **data subject**, **personal data breach**, and
**supervisory authority** have the meanings given in Article 4 of
Regulation (EU) 2016/679 ("**GDPR**"). For UK-based controllers, the
equivalent UK GDPR definitions apply. Other capitalised terms have the
meaning given in the Principal Agreement.

**Sub-processor** means any processor engaged by the Processor that
processes personal data on behalf of the Controller.

**Applicable Data Protection Law** means GDPR, UK GDPR (as amended by
the Data Protection Act 2018), and any other data-protection law
applicable to the parties.

---

## 2. Subject matter, duration, nature, and purpose

| Aspect | Description |
|--------|-------------|
| Subject matter | The processing necessary for the Processor to deliver the BSAFE backup, restore, manager, and licensing services to the Controller under the Principal Agreement. |
| Duration | The term of the Principal Agreement, plus the retention windows in section 9. |
| Nature of processing | Storage of backup payloads (encrypted at rest), retention metadata, audit logs of operator and agent actions, and licensing identifiers. Restoration of those payloads on Controller request. |
| Purpose | (a) Provision of the contracted backup and restore service. (b) License entitlement enforcement. (c) Diagnostic support when the Controller raises a ticket. |

### 2.1 Categories of data subject

Whose personal data is processed depends on what the Controller chooses
to back up. Typical categories:

* Employees and contractors of the Controller (file owners, mailbox
  owners, account holders).
* Customers and end users of the Controller, where their data is
  present in systems the Controller backs up.
* IT operators and administrators (their account names appear in audit
  logs and operator session records).

### 2.2 Categories of personal data

| Category | Origin | Processing location |
|----------|--------|---------------------|
| File and folder contents from Controller systems | Backup agent on Controller endpoints / servers | Stored encrypted at rest in the repository the Controller chooses (Controller-owned or Processor-managed). |
| File metadata (paths, timestamps, ACL hints, sizes, hashes) | Backup agent | Same as above. |
| Operator and administrator identifiers | Manager web app | Manager database (Controller-deployable; Processor-hosted in the SaaS tier only). |
| License identifiers (machine ID, license key fingerprint, plan, expiry) | Licensing API | `licensing-php` database. |
| IP address, user agent | Manager web app, licensing API | Audit logs, retained per section 9. |
| Stripe customer ID, last 4 digits of payment instrument | Stripe webhook | `licensing-php` database. **No full PAN, no CVV.** |

The Controller represents that it has lawful basis under Article 6 GDPR
(and where applicable Article 9) for the processing it instructs.

---

## 3. Controller instructions

The Processor processes personal data only on documented instructions
from the Controller. Documented instructions include:

* The Principal Agreement.
* This DPA.
* Configuration the Controller chooses inside the BSAFE products
  (which paths to back up, retention, encryption, scheduling).
* Tickets the Controller raises through the support channel.

If the Processor believes an instruction infringes Applicable Data
Protection Law, the Processor will inform the Controller without delay
and may suspend that processing until the instruction is revised.

The Processor will not process personal data for its own purposes or
for third-party purposes, except as required by Union or Member State
law to which the Processor is subject. In that case the Processor will
inform the Controller of the legal requirement before processing,
unless the law prohibits that disclosure on important grounds of public
interest.

---

## 4. Confidentiality

The Processor ensures that persons authorised to process the personal
data have committed to confidentiality, by contract or under a
statutory obligation. Access is granted on a least-privilege basis.

Engineers who can access Controller backup payloads are limited to:

* The on-call engineer named in the support ticket, while the ticket
  is open.
* Members of the platform-operations rota for break-glass restore
  scenarios, with two-person review.

All such access is logged.

---

## 5. Security of processing (Article 32)

The Processor implements appropriate technical and organisational
measures. The current measures are described in
[`SECURITY_THREAT_MODEL.md`](../SECURITY_THREAT_MODEL.md) and
[`AUDIT_2026_04_CLOSURE.md`](../AUDIT_2026_04_CLOSURE.md). In
particular:

* **Pseudonymisation and encryption.** Backup payloads are encrypted at
  rest with AES-256-GCM, with keys derived per-repository via PBKDF2
  from a Controller-supplied passphrase or from a Controller-managed
  key. The Processor cannot decrypt Controller backups without that
  passphrase or key.
* **Confidentiality, integrity, availability, resilience.** Manager
  and agent traffic is mutually authenticated over TLS. Backups carry
  per-chunk authenticated tags. Manifest writes are atomic and
  fsync-committed. The repository format is verifiable end-to-end with
  the `verify` command.
* **Restoration.** The Processor's backup and restore software is the
  product. The Controller can restore at any time using the standard
  `restore` flow without involving the Processor.
* **Regular testing.** The product ships with a build-integrity test
  suite, a release smoke checklist, and a yearly external review (the
  current cycle is `AUDIT_2026_04.md`).

---

## 6. Sub-processors

The Controller authorises the Processor to engage the sub-processors
listed in Annex A. The Processor will:

1. Bind each sub-processor by written contract to data-protection
   obligations no less protective than those in this DPA.
2. Remain liable to the Controller for the sub-processor's acts and
   omissions.
3. Notify the Controller in writing at least 30 calendar days before
   adding or replacing a sub-processor. The Controller may object on
   reasonable data-protection grounds; if the parties cannot agree
   within 30 calendar days of objection, the Controller may terminate
   the affected service with no early-termination fee.

The current sub-processor list is published at
`https://www.bsafesoft.com/legal/sub-processors` and is reproduced as
Annex A on the date this DPA is signed.

---

## 7. International transfers

For Controllers established in the EEA, UK, or Switzerland whose
Principal Agreement involves transfer of personal data outside the
EEA / UK / Switzerland, the parties incorporate by reference:

* The European Commission Standard Contractual Clauses
  (Implementing Decision (EU) 2021/914), Module 2 (controller to
  processor), with Option 1 docking clause, Option "destruction" in
  Clause 8.5, and the supervisory authority of the Controller's
  establishment.
* Where the Controller is in the UK, the UK International Data
  Transfer Addendum to the EU SCCs, version B1.0.

The factual information needed to populate the SCCs (parties, transfer
list, technical and organisational measures) is captured in this DPA
and Annex A.

---

## 8. Data-subject rights

The Processor will, taking into account the nature of the processing,
assist the Controller by appropriate technical and organisational
measures, insofar as this is possible, to fulfil the Controller's
obligation to respond to requests for exercising data-subject rights
under Chapter III GDPR.

In practice:

* **Right of access (Article 15).** The Controller can produce a
  data export for a given user via the manager UI. For licensing-side
  requests, the `/api/account/export` endpoint returns the user's
  licenses, payments, and audit rows as JSON.
* **Right to rectification (Article 16).** Manager and licensing UIs
  provide editing for the fields the Controller administers.
* **Right to erasure (Article 17).** The Controller can delete user
  records via the manager. For licensing data, the
  `/api/account/erase` endpoint hard-deletes the user, retaining only
  the records the Processor must keep under section 9.
* **Right to data portability (Article 20).** The export endpoints
  return machine-readable JSON.
* **Right to restriction / objection (Articles 18, 21).** Tickets to
  `support@bsafesoft.com` reference the Controller's account and we
  will action restriction within 30 days.

If a data subject contacts the Processor directly, the Processor will
forward that contact to the Controller without responding on
substance, unless instructed otherwise.

---

## 9. Personal-data breach notification

The Processor notifies the Controller of any personal-data breach
without undue delay, and in any event within **48 hours** of becoming
aware. The notification will include, to the extent known:

* Nature of the breach, including categories and approximate numbers
  of data subjects and records.
* Likely consequences.
* Measures taken or proposed to address it and mitigate adverse
  effects.
* Contact point for further information.

The Processor's primary breach contact is `security@bsafesoft.com` (PGP
key on the BSAFE security.txt page). The Controller is responsible for
notifying its supervisory authority and affected data subjects under
Articles 33 and 34 GDPR; the Processor will provide reasonable
assistance.

### 9.1 Retention

| Data | Retention beyond Principal Agreement termination |
|------|---------------------------------------------------|
| Backup payloads on Controller-deployed repositories | None. The Controller controls retention. |
| Backup payloads on Processor-hosted repositories (SaaS tier) | 30 days, then irreversibly deleted. The Controller may request earlier deletion in writing. |
| Operator audit logs | 13 months (statute of limitations buffer for security review). |
| Licensing records | 6 years (UK statutory tax retention) for billing-related rows; the user can be erased after the underlying invoice retention obligation lapses. |
| Support tickets | 3 years from ticket close. |

---

## 10. Audit and inspection

Once per twelve-month period, on at least 30 calendar days written
notice and at the Controller's expense, the Controller (or an
independent auditor mandated by the Controller, subject to confidentiality)
may inspect the Processor's processing of personal data under this DPA.

The Processor will reasonably accommodate the audit during business
hours and will not unreasonably restrict scope. To minimise disruption,
the Processor may satisfy the audit by providing:

* The latest external security audit (currently `AUDIT_2026_04.md`).
* SOC2 / ISO 27001 reports once obtained.
* The closure summary `AUDIT_2026_04_CLOSURE.md` with current commit
  references.
* Penetration test summaries available under NDA.

For Controllers under specific regulatory regimes (e.g. Article 28(3)(h)
audits required by a financial regulator), the parties will agree
scoped on-site arrangements in good faith.

---

## 11. Return or deletion at end of services

On termination of the Principal Agreement and at the Controller's
choice, the Processor will, within 30 calendar days, either:

(a) return all personal data to the Controller in a commonly used
machine-readable format and destroy existing copies; or

(b) destroy all personal data and certify that destruction in writing.

This obligation does not apply to data the Processor must retain by
law (see section 9.1, "Licensing records" row).

---

## 12. Liability and limitation

Each party's liability under or in connection with this DPA is subject
to the limitations and exclusions of liability in the Principal
Agreement. Nothing in this DPA limits any liability that cannot be
limited under Applicable Data Protection Law.

---

## 13. General

* **Order of precedence.** This DPA prevails over the Principal
  Agreement on data-protection matters, except where the SCCs
  prevail.
* **Governing law and jurisdiction.** As stated in the Principal
  Agreement, except for matters of mandatory data-protection law,
  which are governed by the law of the Controller's establishment.
* **Counterparts.** This DPA may be executed in counterparts including
  by electronic signature.

Signed for and on behalf of:

| Controller | Processor (BSAFE Software) |
|------------|----------------------------|
| Name: ________________________ | Name: ________________________ |
| Title: _______________________ | Title: _______________________ |
| Signature: ___________________ | Signature: ___________________ |
| Date: ________________________ | Date: ________________________ |

---

## Annex A: Sub-processors

| Sub-processor | Processing activity | Location | Safeguard |
|---------------|---------------------|----------|-----------|
| Stripe Payments Europe Ltd | Payment processing for licensing | Ireland (with US transfers under Stripe's SCCs) | SCC + Stripe DPA |
| (SaaS-tier hosting provider) | Manager and licensing API hosting (when SaaS tier active) | EEA region of choice | SCC + provider DPA |
| (Email provider) | Outbound transactional email (license keys, password reset) | EEA region of choice | SCC + provider DPA |

The current production list (with named providers and dates) is at
`https://www.bsafesoft.com/legal/sub-processors`. Inclusion of a row
above with a placeholder name reflects the SaaS-tier roadmap; for the
self-hosted product as currently sold, only Stripe is engaged.

## Annex B: Technical and organisational measures (TOMs)

These TOMs supplement section 5. The detailed and current measures are
in [`SECURITY_THREAT_MODEL.md`](../SECURITY_THREAT_MODEL.md). At a
glance:

| Area | Measure |
|------|---------|
| Access control | RBAC on manager (admin / operator / read-only). MFA roadmap. SSO via SAML on enterprise tier. |
| Encryption in transit | TLS 1.2+ for manager, agent, and licensing endpoints. Loopback exception for service IPC. |
| Encryption at rest | AES-256-GCM per chunk in repositories, derived from a per-repo passphrase via PBKDF2. |
| Authentication | Bcrypt password hashing for operators; pairing-secret enrollment for agents; signed bootstrap token for manager admin first-login. |
| Logging and monitoring | Manager audit log with operator, action, target, IP, user agent. Service event log. Licensing API audit log. |
| Backup integrity | `verify --quick` reads sampled packs by default. `verify --full` reads every pack. Manifests are atomic. |
| Patch and vulnerability management | Annual external audit, Dependabot, signed releases (when EV cert provisioned), 14-day P0 patch SLA per `SECURITY.md`. |
| Personnel | Confidentiality covenants in employment / contractor agreements. Background checks on engineers with access to Controller payloads. |
| Incident response | 48-hour breach notification under section 9. Documented playbook in `docs/operations/INCIDENT_RESPONSE.md`. |
| Physical security | Inherited from sub-processor data centres (Annex A). |
