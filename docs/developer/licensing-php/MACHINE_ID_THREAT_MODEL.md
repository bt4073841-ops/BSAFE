# Machine ID attestation threat model (W9.6)

> Companion to `docs/developer/licensing-php/SECURITY_REVIEW.md`. Addresses
> audit item 3.4 P2 in `docs/AUDIT_2026_04.md`: "machineId is fully
> client-supplied, no attestation".

## Summary

The BSAFE license API treats the `machineId` field on every license-related
request (`/api/license/activate`, `/api/license/refresh`,
`/api/license/deactivate`, machine inventory upsert) as a self-asserted
identifier provided by the agent. There is no cryptographic device
attestation. This document explains:

1. What that buys us today,
2. What it does NOT buy us,
3. Why we still ship the product this way,
4. The exact incremental work required if we want to harden it for a
   high-assurance plan tier in the future.

This is intentional, not a bug. It is documented so an integrator,
penetration tester, or insurance auditor reading the licensing surface
sees the trade-off explicitly instead of inferring it from the code.

## What we use machineId for

`machineId` is the seat key inside a single licensed account. Concretely:

- Each activation row in `activations.json` is keyed by
  `(licenseId, machineId)`. A duplicate `machineId` for the same license
  refreshes the existing seat instead of consuming a new one
  (`Store::touchActivationWithSeatLimit`).
- The seat counter that decides whether the next activation succeeds (3
  seats, 5 seats, etc., per plan) is `count(distinct machineId)` for that
  license, scoped to non-revoked activations.
- The signed entitlement JWT minted by `createEntitlementToken` contains
  the `machineId` claim. The agent verifies its own `machineId` matches the
  JWT before accepting the entitlement, so a stolen JWT will not silently
  re-bind to a new machine.
- The dashboard's "machines" view (and the GDPR data export added in W7.7)
  groups activity, alerts, and license history by `machineId`.

## What we do NOT use machineId for

These are the "if attestation existed, it would let us do X" questions.
We deliberately do not depend on any of them:

- We do **not** treat `machineId` as authentication. The shared license
  key + (where present) the per-machine bearer token are what gate access.
  Spoofing someone else's `machineId` does not log you in as them.
- We do **not** reject restore / recovery operations on a
  `machineId` mismatch. Recovery on bare metal is the whole point of the
  product; if a customer's box is dead, the recovery image must run on a
  brand-new piece of hardware that by definition has a different
  `machineId`. The Linux recovery ISO does not even validate a license
  (W8.6, by design).
- We do **not** rely on `machineId` being globally unique across customers.
  Two unrelated tenants could pick the same string and nothing breaks; the
  scoping to `(licenseId, machineId)` makes the namespace per-license.
- We do **not** use `machineId` to tie a particular human user to a
  particular machine. Identity for the portal is the email + password +
  optional 2FA on the licensing site.

## Threat model

| # | Threat | Realistic? | What stops it | Residual risk |
|---|--------|-----------|---------------|---------------|
| T1 | Honest customer with a stolen license key spins up extra seats by sending different `machineId` strings | Yes | Seat-cap enforcement: `touchActivationWithSeatLimit` refuses the activation when `count(distinct machineId) >= seatLimit`. Excess seats simply do not get a JWT. | Customer can still rotate seats by deactivating one machine and activating another; this is identical to honest seat reuse and is intended. |
| T2 | Attacker replays a stolen entitlement JWT against the agent on a different box | Yes | Agent compares its locally-derived `machineId` to the JWT's `machineId` claim before accepting it. JWT signature verification refuses anything with the claim rewritten. | If the attacker also controls the local agent process they can force any `machineId` they like; at that point they already have local admin and we are out of trust to start with. |
| T3 | Attacker forges a `machineId` to impersonate another customer's machine in the dashboard | No | Dashboards are scoped per `licenseId` / per portal user. Knowing or guessing another customer's `machineId` does not get you into their tenant. | None we worry about. |
| T4 | Customer with one license attempts to share the key out-of-band (e.g. with a friend) | Yes | Seat cap (T1) plus subscription billing (lapsed key stops minting tokens) plus per-machine bearer tokens (rotating one revokes the seat). | A customer can still legitimately move a single seat from one machine to another, because that is the licensed behaviour. |
| T5 | A trial-tier customer sends a sequence of throwaway `machineId` strings to repeatedly grab fresh trial entitlements | Already mitigated upstream by the trial-cap on canonical email (W7.4) and the seat cap inside a single trial license. The per-machine plumbing is irrelevant here. | None new. |
| T6 | An attacker steals the license key AND the bearer token AND knows the victim's `machineId`, then activates from a third box | Yes (rare) | Activation goes through, attacker gets a valid JWT, victim's next refresh sees a higher activation count and the operator notices in the dashboard. Recovery is "rotate the license key from the portal" which invalidates all minted tokens. | Same as any other shared-secret system: if all three secrets are stolen, the attacker wins until the operator rotates. |

The point of this table is that for every realistic threat, the
`machineId`-without-attestation design fails into a state that is either
detected (T6), capped (T1, T4), or defeated by orthogonal authentication
(T3). It does not silently become an open door.

## Why we are not adding device attestation today

A "real" device attestation chain would mean one of:

- TPM-backed device certificate, issued during agent install, signed by a
  per-tenant CA, and presented as a client cert on the TLS connection to
  the license API. The licensing site would refuse activations that don't
  present a cert, and the cert's TPM-bound key would be the actual
  identifier instead of the self-asserted `machineId` string.
- Microsoft Entra device registration / Azure Attestation / a similar
  cloud attestation service that the licensing API would call out to on
  every activation.
- Custom hardware-rooted boot attestation (Intel TXT / AMD SVM / Secure
  Boot + measured boot logs).

All three impose significant operational cost on the customer:

- They require a TPM, which excludes most home-lab and small-business
  hardware bought before ~2018, every Hyper-V VM that has not had a vTPM
  enabled, and most container / nested-virt environments customers use
  for staging and recovery rehearsals.
- They require a cert lifecycle (issue, renew, revoke) the customer has
  to operate, which is indistinguishable from a corporate PKI deployment
  in complexity.
- They cannot survive bare-metal recovery onto new hardware without an
  out-of-band re-enrollment step, which is exactly the workflow we sell.

The audit does not ask us to do any of this; it asks us to document the
choice and make it available as an option for high-assurance plans.

## When we WOULD add it

We will add device attestation as an opt-in on a future
"BSAFE Enterprise / Compliance" plan tier when at least one of the
following is true:

1. A customer signs a contract that requires it (typically because their
   compliance regime, e.g. PCI / HIPAA / FedRAMP-moderate, calls for
   device-bound credentials).
2. Our own seat-cap enforcement is being routinely defeated in the wild
   and we have data showing the seat-sharing rate is a material revenue
   loss.
3. We expand the product into a managed-service / multi-tenant offering
   where the licensing API mints credentials that grant cross-tenant
   trust.

None of those is true today.

## Implementation sketch (for the day this changes)

The licensing API is structured so the following changes would be local:

1. Add an `attestation` column on the `activations` table containing a
   serialised attestation envelope (TPM EK cert + AIK + quote, or an
   Azure Attestation token).
2. In `POST /api/license/activate`, when the license's plan record has
   `requireAttestation = true`, refuse the activation if the request body
   has no `attestation` field or the envelope fails verification. The
   verification path is intentionally pluggable (`AttestationVerifier`
   interface) so we can ship TPM, Entra, and "self-assert" backends side
   by side; the existing unattested behaviour is just the self-assert
   verifier saying "ok".
3. Bind the entitlement JWT's `machineId` claim to the attested
   identifier (e.g. the TPM EK pubkey hash) instead of the
   self-asserted string. The agent already compares its local
   `machineId` to the JWT claim, so the comparison source on the agent
   side becomes "TPM-derived identifier" instead of "registry
   `machineId` string".
4. Surface an "attestation: required / not required" indicator on the
   plan's billing record so the storefront can advertise the tier
   accurately, and so the dashboard can show operators which seats are
   attested.

No changes are required to the agent's recovery image or the WinPE /
Linux recovery ISOs: those paths intentionally bypass the licensing API
(W8.6).

## Pen-test guidance

A penetration tester reading this document should validate the following
when reviewing the licensing surface:

- Spoofing `machineId` on `/api/license/activate` cannot exceed the
  plan's seat cap. (Try sending 100 distinct `machineId` values against
  a 3-seat license and confirm the 4th onwards is rejected.)
- A modified entitlement JWT (claims rewritten, signature stripped) is
  rejected by the agent's local verifier.
- A stolen entitlement JWT replayed on a different machine does not
  unlock features there. (The agent compares its local
  `machineId` to the JWT claim.)
- Trial caps cannot be defeated by varying `machineId` alone; they are
  scoped to the canonical email key (W7.4).
- The dashboard never displays another tenant's `machineId` to an
  unrelated portal user.

If any of those fail, that is a real bug, not a documented design
choice. Open it as a P0 against `licensing-php/api.php`.
