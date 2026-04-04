# OAuth sign-in: email merge policy

This document is the **authoritative policy** for linking Google or Microsoft identities to existing BSAFE licensing portal accounts by **email address**. It exists so engineering, security reviews, and support use the same rules.

---

## Goal

When a user signs in with an external provider (OAuth 2.0 / OpenID Connect), the application may find an existing portal user with the **same email**. **Email merge** means: attach the new `(provider, provider_sub)` row in `external_identities` to that existing `user_id` instead of creating a second account.

Email merge improves UX but is **unsafe** if the provider has not confirmed control of that inbox.

---

## Policy (summary)

| Situation | Action |
|-----------|--------|
| Provider asserts the email is **verified** (see provider sections below) and normalized email matches an existing `users.email` | **Allow merge:** upsert `external_identities` for that `user_id`. |
| Email matches an existing user but **verification cannot be established** | **Do not merge by email.** Create a new user bound only to `provider_sub`, or reject with a clear message, or require a separate **explicit “link account”** flow while the user is already signed in with a known-good session. |
| No existing user with that email | Create user (and identity row) per normal signup rules. |

---

## Google

Requirements **before** merging to an existing user by email:

1. ID token (or validated OIDC userinfo, if that is what you trust) contains a non-empty **`email`** that passes the same normalization and validation as portal login (`validation_email()` and consistent lowercasing).
2. Claim **`email_verified`** is present and is the boolean **`true`**.

If `email_verified` is missing, false, or not boolean `true`, **do not** email-merge.

---

## Microsoft (Entra ID / Microsoft account)

Microsoft ID tokens vary by **app registration**, **token version (v1 vs v2)**, and **account type** (work/school vs personal). Implementations MUST follow current Microsoft documentation for the exact token profile you configure.

**Default product rule (same security bar as Google):**

- Only email-merge when the token (or validated userinfo) includes an explicit **email verification** assertion. In many OIDC configurations this is the **`email_verified`** claim set to **`true`**. If your token profile does not issue a reliable verification claim, **do not email-merge**.

**If `email_verified` is absent:**

- **Conservative default:** treat as **not verified** for merge purposes. Only match existing users by stored **`provider` + `provider_sub`** in `external_identities` (returning user). New `sub` → new account or explicit link flow.

**Single-tenant / enterprise-only deployments:**

- A deployment that restricts sign-in to **one known Entra tenant** MAY document a **written exception** (e.g. “all identities are directory-controlled; merge allowed when `email` matches and tenant ID matches X”). That exception is **not** assumed for general-purpose or multi-tenant “Sign in with Microsoft” and must be captured in that site’s runbook, not in this file as a global rule.

---

## Email normalization

Before comparing to `users.email`:

- Trim, lowercase, and use the same canonicalization as the rest of the portal so `User@Domain.com` and `user@domain.com` match consistently.

---

## Threat model (why this matters)

Without verified-email rules, an attacker who can obtain OAuth sign-in with an **unverified** or **wrong** email claim could be merged into a victim’s BSAFE account (account takeover). Requiring provider-side verification aligns merge decisions with **proof of inbox control** at the IdP.

---

## Support implications

- **“I have an account but OAuth created another one.”** Common causes: different email at Google/Microsoft than on the BSAFE account; merge blocked because `email_verified` (or equivalent) was not satisfied; or first-time `sub` never linked. Support should check which email the IdP returns and whether the user can sign in with password to the original account.
- **FAQ text (suggested):** Social sign-in links using your provider’s **verified** email. It must match your BSAFE account email for automatic linking; otherwise use the same provider email or contact support for manual review.

---

## Data model

- Linked identities: table **`external_identities`** (`provider`, `provider_sub`, `email`, `user_id`, timestamps, …). Email merge adds or updates a row pointing at the **existing** `user_id`.
- OAuth-only accounts may use a non-login placeholder `password_hash` (e.g. `oauth$…`) so password login remains disabled; MFA toggle logic in `api.php` already references the `oauth$` prefix for some flows.

---

## Orphaned `external_identities` (operations)

If a **user** row was removed (admin delete, bad migration, manual DB edit) but a row in **`external_identities`** still references that `user_id`, the next OAuth callback can hit “Could not load user account” because `findUserById` returns nothing.

**List orphan rows** (read-only; uses the same `config.php` / `data_dir` as the live site):

```bash
php admin.php list-oauth-orphans
```

Output columns: `id`, stale `user_id`, `provider`, `provider_sub`, cached `email`, `created_at`, `last_login_at`.

**Cleanup:** After confirming each row, delete it or point `user_id` at the correct surviving user (SQLite: `DELETE FROM external_identities WHERE id = '…';`). For **JSON** storage, edit the shard files under `lic-data` and remove or fix the matching object in `external_identities` (take a backup first; the store uses file locking).

---

## Change control

Any change to this policy (e.g. loosening Microsoft rules for a specific tenant) must be **documented in writing** for that deployment and reviewed for security impact.
