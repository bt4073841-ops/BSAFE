# Payment and checkout security (Licensing PHP)

This document records **non-negotiable rules** for anything that touches money, Stripe, PayPal, or license issuance. Read before adding or changing checkout, webhooks, or success-page logic.

## Invariants

1. **Never expose license keys over unauthenticated or weakly authenticated HTTP**  
   Endpoints reachable from a browser must not return a `licenseKey` (or equivalent secret) unless the caller is strongly authenticated **and** authorized for that license.  
   Duplicate-payment idempotency in storage must **not** attach existing keys to JSON responses by default. Use `returnExistingLicenseKey => true` only on **server-to-server** APIs (e.g. reseller idempotent purchase) after HMAC or admin auth.

2. **`GET /api/store/complete-session` (Stripe success-page fallback)**  
   - **Requires** a valid portal session (`bsafe_auth` cookie or Bearer) matching **exactly** `metadata.userId` on the Stripe Checkout Session.  
   - Returns only `{ created, upgrade? }`. **Never** `licenseKey`.  
   - Rationale: Stripe `session_id` can leak via referrers, logs, or shared URLs. Without binding to the purchaser, anyone with the id could otherwise obtain the license key from the JSON body.

3. **Primary fulfillment path**  
   Production should rely on **`POST /api/store/webhook`** with a valid Stripe signing secret. The success-page call is a **fallback** when the webhook is delayed or misconfigured.

4. **Webhook**  
   Verify Stripe signature and timestamp window (`stripe_verify_webhook`). Do not add unauthenticated shortcuts that create or reveal licenses.

5. **PayPal return**  
   PayPal completion runs server-side after redirect; keep license issuance tied to validated PayPal capture data and session metadata consistent with your threat model (see existing `api.php` handlers).

6. **Checkout return URLs (Stripe / PayPal / billing portal)**  
   Use `billing_checkout_origin_for_redirects()` in `includes/billing.php`: the origin is taken from **configured `site_url`** unless `HTTP_HOST` matches that host (www/apex tolerant) or `billing_trust_request_host` is enabled. This avoids host-header driven redirects to a wrong origin.

7. **Client-visible payment errors**  
   `show_payment_errors` alone does not expose raw provider messages except on localhost; set `billing_allow_public_payment_errors` only for non-production debugging on a real hostname.

## Code map

| Piece | Location |
|--------|----------|
| Complete-session (auth + user match, no license key in JSON) | `licensing-php/api.php` |
| Success page fetch (`credentials: 'same-origin'`, 401/403 UX) | `licensing-php/router.php` (`store/success`) |
| Duplicate payment: omit existing key unless opt-in | `licensing-php/storage_pdo.php`, `storage_json.php` (`returnExistingLicenseKey`) |
| Webhook | `licensing-php/api.php` → `stripe_verify_webhook` in `includes/billing.php` |
| Redirect origin for checkout / portal | `licensing-php/includes/billing.php` (`billing_checkout_origin_for_redirects`) |

## Review checklist (PRs touching payments)

- [ ] No new JSON field that leaks license keys, Stripe secrets, or raw payment tokens to the browser.  
- [ ] Any new “complete” or “finalize” route checks portal user (or webhook signature), not only an opaque id from the query string.  
- [ ] Idempotent storage returns for duplicates do not re-enable key disclosure without an explicit, documented server-only flag.  
- [ ] Error messages to the client stay generic; details go to server logs only.

## History

- **2026-04-08**: Hardened `complete-session` (portal auth + `userId` match, no `licenseKey` in response); duplicate rows in `createLicenseAndPaymentIfNew` no longer return existing keys unless `returnExistingLicenseKey` (reseller API only).
