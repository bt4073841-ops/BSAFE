# BSAFE Licensing PHP – API and features reference

Complete list of routes, API endpoints, admin sections, and CLI for the PHP licensing server. See [ENV_VARS.md](ENV_VARS.md) and [GO_LIVE_CHECKLIST.md](GO_LIVE_CHECKLIST.md) for deployment.

---

## 1. Public pages (web routes)

| Path | Description |
|------|-------------|
| `/` | Landing page |
| `/store` | Plans, pricing, checkout (USD; subscription vs perpetual) |
| `/store/success` | Post-payment success (Stripe/PayPal return) |
| `/docs` | Documentation (Agent, Manager, Portal, FAQ; mirrors key product UX). Technical formats for snapshot listing (`ENTRY` / `DISK` / `VOL` lines) are specified in the main repo: [`REPO_SNAPSHOT_AND_SIZE_REPORTING.html`](../bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html). See also [PORTAL_DOCS_AND_PRODUCT_PARITY.md](PORTAL_DOCS_AND_PRODUCT_PARITY.md). |
| `/login` | Sign in (email + password) |
| `/login/mfa` | MFA verification step (after login when MFA enabled) |
| `/oauth/google/start` | Start Google OAuth sign-in |
| `/oauth/google/callback` | Google OAuth callback |
| `/oauth/microsoft/start` | Start Microsoft OAuth sign-in |
| `/oauth/microsoft/callback` | Microsoft OAuth callback |
| `/signup` | Create account (request code, verify code) |
| `/reset-password` | Password reset (request code, verify and set new password) |
| `/account` | User dashboard: licenses, machines, BSAFE Manager connection keys, upgrade, profile, password, delete account |
| `/alerts` | Alerts (renewals, payment failures, security, maintenance); members only |
| `/support` | Contact support form; members only |
| `/downloads` | Agent and Manager installers; members only |
| `/reseller-signup` | Reseller program application form |
| `/reseller-faq` | Reseller FAQ |
| `/nonprofit-signup` | Nonprofit application form |
| `/oops` | Generic error page (config/validation failures redirect here) |
| `/admin` | Admin panel (admin role required) |
| `/coming-soon` | Placeholder/coming soon page |

**OAuth (Google / Microsoft)** sign-in must follow the email merge and verification rules in **[OAUTH_EMAIL_MERGE_POLICY.md](OAUTH_EMAIL_MERGE_POLICY.md)** so support and security stay aligned. **Admin &gt; Site &gt; Social login (Google / Microsoft)** stores client IDs, encrypted client secrets, redirect URIs (derived from Site URL), and step-by-step setup instructions for each provider.

---

## 2. API endpoints

### Health (no auth)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/health` | Health check (no config/store load) |
| GET | `/api/healthz` | Same as health |

### Auth (no token)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/auth/password-rules` | Returns password rules for client validation |
| POST | `/api/auth/signup/request-code` | Request signup verification code (CSRF) |
| POST | `/api/auth/signup/verify-code` | Verify code and create account (CSRF) |
| POST | `/api/auth/login` | Login; returns JWT (CSRF) |
| POST | `/api/auth/mfa/verify` | Verify MFA code (CSRF) |
| POST | `/api/auth/mfa/toggle` | Enable/disable MFA (CSRF, auth) |
| POST | `/api/auth/logout` | Logout (CSRF, auth) |
| POST | `/api/auth/reset-password/request` | Request password reset code (CSRF) |
| POST | `/api/auth/reset-password/verify` | Verify code and set new password (CSRF) |

### Account (Bearer session JWT or manager key `bsm_…`)

Session JWT and long-lived **manager connection keys** (My account → BSAFE Manager connection) use `Authorization: Bearer <token>`. New manager keys are created with a public **manager app ID** (`appId` / `bsapp_…` in the create response) and a secret **manager key** (`token` / `bsm_…`, shown once). API calls with a `bsm_` bearer token must also send `X-BSAFE-Manager-App-Id: <bsapp_…>` when the stored row has an app id (legacy rows may omit the header).

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/account/me` | Profile and unreadAlerts count |
| GET | `/api/account/overview` | Licenses, machines, profile (`stripeCustomerId` when set), upgrade options |
| GET | `/api/account/manager-tokens` | List manager connections (`appPublicId`, labels, dates; no secrets) |
| POST | `/api/account/manager-tokens` | Create pair; response includes `appId` and `token` once (CSRF) |
| DELETE | `/api/account/manager-tokens/:id` | Revoke a connection (CSRF) |
| PATCH | `/api/account/manager-tokens/:id` | Rename connection; body `{"label":"..."}` (CSRF) |
| POST | `/api/account/profile` | Update profile (CSRF) |
| POST | `/api/account/billing-portal` | Returns `{"url":"..."}` for Stripe Customer Portal (CSRF; requires `stripeCustomerId` on profile) |
| POST | `/api/account/password` | Change password (CSRF) |
| POST | `/api/account/delete` | Delete account (CSRF) |

### Alerts (Bearer JWT)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/alerts` | List alerts (paginated; query limit, offset) |
| POST | `/api/alerts/read-all` | Mark all as read (CSRF) |
| POST | `/api/alerts/:id/read` | Mark one alert read (CSRF) |

### Support (Bearer JWT)

| Method | Path | Description |
|--------|------|-------------|
| POST | `/api/support/send` | Send support message (CSRF, rate limited) |

### Store (public + auth for checkout)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/store/locale` | USD-only placeholder for store UI (`ratesSource: usd_only`) |
| GET | `/api/store/billing` | Whether Stripe/PayPal configured; optional `siteUrl` |
| POST | `/api/store/create-checkout` | Create Stripe or PayPal checkout (CSRF, auth). Body: `planId`, `seats`, `paymentMethod` (`card` \| `paypal`), `purchaseType` (`subscription` \| `perpetual`). Subscriptions: Stripe only (PayPal rejected). |
| POST | `/api/store/create-upgrade-checkout` | Upgrade or plan change (CSRF, auth). Body: `licenseId`, `newPlanId`, `newType` (`subscription` \| `perpetual`), `seats`, `paymentMethod`. PayPal not allowed for `subscription`. |
| GET | `/api/store/complete-session` | Success-page fallback: create license from Stripe session (`session_id` query). **Requires signed-in portal user matching Checkout `metadata.userId`.** Response: `created` (and `upgrade` if applicable) only; never `licenseKey`. |
| GET | `/api/store/paypal/return` | PayPal return handler (completes capture, creates license) |
| POST | `/api/store/webhook` | Stripe webhook: `checkout.session.completed`, `invoice.paid`, `customer.subscription.updated`, `customer.subscription.deleted`, `invoice.payment_failed` |

### Plans (public)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/plans` | List plans and pricing (respects reseller/nonprofit) |

### Licenses (agent or user)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/licenses/public-key` | RS256 public key (PEM) for client verification |
| POST | `/api/licenses/activate` | Activate machine (license key in body) |
| POST | `/api/licenses/refresh` | Refresh entitlement (license key in body) |
| POST | `/api/licenses/revoke` | Revoke machine. Body: `licenseKey`, `machineId`. Browser: CSRF + cookie session. `Authorization: Bearer` (portal JWT or Manager key + `X-BSAFE-Manager-App-Id`): CSRF not required. |

### Updates (agent)

| Method | Path | Description |
|--------|------|-------------|
| POST | `/api/updates/check` | Update check (contract updates.check.v1). Release fields (`version`, `downloadUrl`, `sha256`, `notes`, `updateAvailable`) only when `licenseKey` + `machineId` match an active, non-expired activation. |
| GET | `/api/updates/download/:version` | Serves uploaded release file from `<data-dir>/releases/` (default agent: `BSAFE_Installer_<version>.msi`; see `api.php`). Shipped build artifact is `bsafe_agent.msi`; portal upload stores under the PHP naming convention. Optional `?productType=` / `&ext=` for other artifacts. |
| POST | `/api/updates/report` | Update report (contract updates.report.v1) |

### Reseller

| Method | Path | Description |
|--------|------|-------------|
| POST | `/api/reseller/apply` | Submit reseller application (CSRF, rate limited) |
| GET | `/api/reseller/me` | Reseller dashboard data (auth) |
| POST | `/api/reseller/purchase` | Create license for end customer (X-Api-Key; body: planId, seats, email, idempotencyKey) |

### Nonprofit

| Method | Path | Description |
|--------|------|-------------|
| POST | `/api/nonprofit/apply` | Submit nonprofit application (CSRF, rate limited) |

### Admin (Bearer JWT + admin role)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/admin/price-calculator` | Reseller price calculator |
| GET | `/api/admin/plans-pricing` | Plans and pricing config |
| GET | `/api/admin/reseller-applications` | List reseller applications |
| GET | `/api/admin/reseller-accounts` | List reseller accounts |
| PATCH | `/api/admin/reseller-accounts/:id` | Update reseller (e.g. pricing overrides) |
| GET | `/api/admin/analytics` | Analytics data |
| GET | `/api/admin/activity` | Activity log |
| DELETE | `/api/admin/activity/:id` | Delete activity entry |
| POST | `/api/admin/activity/clear-all` | Clear all activity (CSRF) |
| POST | `/api/admin/activity/reset-summary` | Reset attack/error summary (CSRF) |
| POST | `/api/admin/unblock-rate-limit` | Unblock by email or IP (CSRF) |
| PATCH | `/api/admin/licenses/:id/seats` | Update license seat count |
| GET | `/api/admin/releases` | List all releases (including unpublished) |
| POST | `/api/admin/releases` | Create or update release metadata (CSRF) |
| POST | `/api/admin/releases/publish` | Publish or hide a release (CSRF) |
| GET | `/api/admin/update-policy` | Read site update policy settings |
| POST | `/api/admin/update-policy` | Update site update policy (CSRF) |
| GET | `/api/admin/update-events` | List agent update report events (paginated) |
| POST | `/api/admin/logs/clear-oops` | Clear oops dump log (CSRF) |
| POST | `/api/admin/logs/clear-app-errors` | Clear application errors log (CSRF) |

Admin panel also uses form POSTs to `admin.php` (releases, SMTP, site settings, billing, product pricing, Stripe catalog actions such as `stripe-catalog-fetch`, `stripe-save-price-map`, `stripe-push-plans-to-stripe`, create/archive product/price, etc.). See **Products → Billing** in the table above.

### Cron (token in query; no session)

| Method | Path | Description |
|--------|------|-------------|
| GET | `/api/cron/activity-alerts` | Send activity/error alerts (hourly) |
| GET | `/api/cron/license-expiry` | Send expiry reminders (daily) |
| GET | `/api/cron/refresh-rates` | Refresh Frankfurter FX cache (every 5 min optional) |

Use `?token=YOUR_CRON_TOKEN` (same as BSAFE_CRON_TOKEN or admin secret).

---

## 3. Admin panel sections

Access at `/admin`. Admin signs in via the main site with an admin user; no separate admin login.

| Tab | Description |
|-----|-------------|
| **Licenses** | List licenses; filter by plan, status; create license; revoke machine; view activations; PATCH seats; **Releases**: add release, set channel/product type, publish, delete release |
| **Users** | List users (all or admins); create user; create admin; revoke admin; filter by type |
| **Site** | Site URL, staging gate (require sign-in), **maintenance mode** (file `lic-data/maintenance.on`), session timeout, admin secret (CLI/cron), blocked users/IPs, post maintenance alert |
| **Email** | SMTP settings; test email; templates; last cron run (activity-alerts, license-expiry) |
| **Logs** | Activity log; Oops dump; application errors; clear actions |
| **Resellers** | Applications; accounts (API key, pricing overrides) |
| **Intrusion** | Auth log; rate limit config; blocked list; unblock; blocklist |
| **Products** | **Releases:** add/publish/delete releases. **Billing:** Stripe/PayPal secrets and site URL; Stripe appearance; `stripe_price_map` JSON; **Stripe catalog (API)** (load catalog, map prices to plans, push portal prices to Stripe, create/archive products and prices). **Sales:** payments report. **Products and pricing:** plan copy and per-seat cents (subscription monthly / perpetual). Reseller calculator is under **Resellers** tab. |
| **Analytics** | Traffic charts (overview) |

---

## 4. CLI (admin.php)

Run from the `licensing-php` directory. Requires `config.php` and writable `lic-data/`.

| Command | Description |
|---------|-------------|
| `php admin.php show-plans` | List plan IDs |
| `php admin.php list-users` | List users |
| `php admin.php list-licenses` | List licenses |
| `php admin.php list-activations` | List activations |
| `php admin.php list-admins` | List admin users |
| `php admin.php create-user --email x --password y` | Create user |
| `php admin.php create-admin [--email x] [--password y]` | Create admin |
| `php admin.php create-license --email x --plan-id pro [--seats 5]` | Create license |
| `php admin.php revoke-machine --license-key KEY --machine-id ID` | Revoke machine |

Use `--data-dir ./lic-data` (or config default) so the same data dir as the web app is used.

---

## 5. Portal `/docs` content and product parity

The `/docs` routes render PHP-built HTML for **Overview**, **Agent**, **Manager**, **Portal**, **Licensing**, **FAQ**, and (admins) **API Reference** / **Admin CLI**. This is **not** a copy of the entire `docs/` folder from the BSAFE repository; it highlights tasks customers perform on this site and in the Agent/Manager UIs.

**When to edit:** If you change Recover flows, snapshot tables, or licensing messaging in the product, update:

- `licensing-php/pages/docs.php` (portal help), and
- The canonical pages under `docs/user/` and `docs/developer/` in the BSAFE repo.

**Snapshot listing and sizes:** Columns **Source size** and **Backup size** (and tab-separated IPC/CLI lines) are documented in [`../bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html`](../bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html). Keep the Agent and Manager sections in `docs.php` consistent with that behavior.

Further notes: [PORTAL_DOCS_AND_PRODUCT_PARITY.md](PORTAL_DOCS_AND_PRODUCT_PARITY.md).
