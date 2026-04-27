# BSAFE security disclosure policy

> **Status:** policy v1, published 2026-04-27 as part of audit residual W12.D.
> Reviewed annually. Next review: 2027-04.

This document describes how to report a security issue in BSAFE, what to
expect after you report it, and what we will do (and not do) in response.
It is the canonical source. The shorter, machine-readable form lives at
[`/.well-known/security.txt`](https://www.bsafesoft.com/.well-known/security.txt)
on the licensing portal.

## In scope

The following components are in scope for vulnerability reports under
this policy:

| Component | Source path | Distribution |
|-----------|-------------|--------------|
| Agent service | `bsafe_service/` | `bsafe_agent.msi` (Windows Service `LocalSystem`) |
| Agent CLI | `bsafe/` | `bsafe.exe`, shipped with the agent MSI |
| Agent UI | `bsafe_ui/` | WPF app, ships with the agent MSI |
| Manager web app | `bsafe_manager/` | `bsafe_manager.msi` |
| Recovery (WinPE) | `bsafe_recovery_pe/`, `tools/Build-RecoveryIso.ps1` | ISO produced by the PE Builder |
| Recovery (Linux) | `recovery-linux/`, `bsafe_recovery_linux/` | ISO produced by `build-debian-live.sh` |
| Licensing portal | `licensing-php/` | https://www.bsafesoft.com (production), https://license.bsafesoft.com |
| Update channel | Release workflow + agent self-update | https://updates.bsafesoft.com |

Out of scope (please do not report these to the security mailbox; open a
GitHub issue instead):

- Documentation typos.
- Cosmetic UI bugs without a security implication.
- Best-practice findings without a demonstrated exploit (we appreciate
  hardening suggestions, but please file them as regular issues so they
  do not consume the security triage SLA).
- Findings against `0.0.0-dev` or pre-release builds. We patch tagged
  releases (`v*`) and the current `master`. If you find an issue in an
  older release, please verify it still reproduces against the latest
  tagged release before reporting.
- Issues in the licensing portal's hosting infrastructure (TLS
  configuration, DNS, mail records). Those are the responsibility of
  our hosting provider; please report them to BSAFE Software anyway and
  we will forward to the host.

## How to report

Email **`security@bsafesoft.com`**. Encrypt the report with our PGP key
if you are reporting an unfixed remote-code-execution issue:

```
PGP fingerprint: TBD (key will be published at
https://www.bsafesoft.com/.well-known/pgp-key.txt before v1.0)
```

If you cannot use email, you may also file a private security advisory
on GitHub:
<https://github.com/bsafesoft/bsafe/security/advisories/new>

A good report contains:

- A short description of the issue and its impact.
- The exact version of BSAFE you tested against (`bsafe.exe --version`,
  the manager's bottom-right footer, or the MSI ProductVersion).
- Reproduction steps (a `curl` invocation, a sample manifest, a video
  if interactive).
- Whether you have already disclosed this to anyone else and any
  embargo deadlines.

## Triage SLA

| Stage | Target |
|-------|--------|
| Initial human acknowledgment of receipt | within 2 business days (UK/AU office hours) |
| Severity classification (P0/P1/P2) | within 5 business days |
| P0 patch in a tagged release | within 14 calendar days |
| P1 patch in a tagged release | within 30 calendar days |
| P2 / hardening | next minor release |
| CVE assignment (if applicable) | at the same time as the public advisory |

Severity uses the same scale as the internal audit
([`docs/AUDIT_2026_04.md`](docs/AUDIT_2026_04.md) section 1):

- **P0**: blocks shipping or actively unsafe at any customer (RCE, auth
  bypass, data destruction, supply-chain compromise).
- **P1**: must fix before charging enterprise money or before scale.
- **P2**: tech debt or polish, will hurt the product over 6 to 12
  months.

We will keep you informed at each stage. If you do not hear from us
within 5 business days of your initial report, please escalate to
**`ben@bsafesoft.com`** with subject prefix `SECURITY ESCALATION`.

## Coordinated disclosure

We follow a 90-day disclosure window starting from the date we
acknowledge a P0 or P1 report. If we have not shipped a patch by day
90, we will work with you to agree on an extension or a coordinated
public disclosure, whichever protects customers best.

For P2 findings the window is 180 days.

If we ship a patch before 90 days, we will publish a security advisory
naming you (with your consent) and crediting your work in the
[hall of fame](https://www.bsafesoft.com/security/hall-of-fame). We do
not pay bug bounties at this time, but we will provide a written
acknowledgment suitable for a CV or audit log.

## Safe harbour

We will not pursue civil or criminal action against researchers who:

- Report findings privately to the addresses above.
- Make a good-faith effort to avoid privacy violations, data
  destruction, denial of service, and degradation of customer
  experience.
- Do not exfiltrate data beyond the minimum necessary to demonstrate
  the issue.
- Stop testing as soon as we ask, and grant us reasonable time to
  patch before public disclosure.

This policy is granted directly to the researcher; we cannot waive
liability against third parties (e.g. a customer's own infrastructure
or a hosting provider's terms).

## What we have already audited

The April 2026 BSAFE solution audit
([`docs/AUDIT_2026_04.md`](docs/AUDIT_2026_04.md)) documents every P0
and P1 finding found by the internal audit and the iterative remediation
that followed (W1 through W12). The audit, the threat model
([`docs/SECURITY_THREAT_MODEL.md`](docs/SECURITY_THREAT_MODEL.md)) and
this policy together make up the public-facing security baseline.

## Out-of-policy compensation

We have no funded bug bounty programme yet. We may, at our discretion,
send merchandise or a small thank-you payment for severe findings. Do
not assume payment, but please do not hesitate to report.

---

This policy is licensed under
[CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) so other
projects may copy and adapt it. The wording draws on the
[disclose.io](https://disclose.io/) core terms and the
[GitHub Security Lab](https://securitylab.github.com/) policy.
