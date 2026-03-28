# BSAFE Licensing PHP – API and features reference

Complete list of routes, API endpoints, admin sections, and CLI for the PHP licensing server. See [ENV_VARS.md](ENV_VARS.md) and [GO_LIVE_CHECKLIST.md](GO_LIVE_CHECKLIST.md) for deployment.

---

## 1. Public pages (web routes)

| Path | Description |
|------|-------------|
| `/` | Landing page |
| `/store` | Plans, pricing, currency selector, checkout |
| `/store/success` | Post-payment success (Stripe/PayPal return) |
| `/docs` | Documentation |
| `/login` | Sign in (email + password) |
| `/login/mfa` | MFA verification step (after login when MFA enabled) |
| `/signup` | Create account (request code, verify code) |
| `/reset-password` | Password reset (request code, verify and set new password) |
| `/account` | User dashboard: licenses, machines, BSAFE Manager connection keys, upgrade, emergency token, profile, password, delete account |
| `/alerts` | Alerts (renewals, payment failures, security, maintenance); members only |
| `/support` | Contact support form; members only |
| `/downloads` | Agent and Manager installers; members only |
| `/reseller-signup` | Reseller program application form |
| `/reseller-faq` | Reseller FAQ |
| `/nonprofit-signup` | Nonprofit application form |
| `/oops` | Generic error page (config/validation failures redirect here) |
| `/admin` | Admin panel (admin role required) |
| `/coming-soon` | Placeholder/coming soon page |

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
| GET | `/api/account/overview` | Licenses, machines, upgrade options |
| GET | `/api/account/manager-tokens` | List manager connections (`appPublicId`, labels, dates; no secrets) |
| POST | `/api/account/manager-tokens` | Create pair; response includes `appId` and `token` once (CSRF) |
| DELETE | `/api/account/manager-tokens/:id` | Revoke a connection (CSRF) |
| POST | `/api/account/profile` | Update profile (CSRF) |
| POST | `/api/account/password` | Change password (CSRF) |
| POST | `/api/account/delete` | Delete account (CSRF) |
| POST | `/api/account/emergency-token` | Generate and download `bsafe-emergency.token` (octet-stream). Body: `licenseId`, `repoPath`. CSRF when no Bearer; Bearer = portal JWT or Manager key + `X-BSAFE-Manager-App-Id`. Optional PE preload (`license-load-emergency`); not normal desktop activate. |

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
| GET | `/api/store/locale` | Currency detection and FX rates (no auth) |
| GET | `/api/store/billing` | Whether Stripe/PayPal configured (auth optional) |
| POST | `/api/store/create-checkout` | Create Stripe or PayPal checkout (CSRF, auth; body: planId, seats, paymentMethod, purchaseType, currency) |
| POST | `/api/store/create-upgrade-checkout` | Create checkout for license upgrade (CSRF, auth; body: licenseId, newPlanId, newType, seats, paymentMethod, currency) |
| GET | `/api/store/complete-session` | Complete Stripe session (success-page fallback; query session_id) |
| GET | `/api/store/paypal/return` | PayPal return URL (token in path; completes order and creates license) |
| POST | `/api/store/webhook` | Stripe webhook (signature verification; checkout.session.completed) |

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
| POST | `/api/licenses/revoke` | Revoke machine (CSRF + account Bearer JWT; body: `licenseKey`, `machineId`) |
| POST | `/api/licenses/emergency-token/upload` | Optional server-side archive: validates license key + machine activation, stores base64 token in `lic-data` (not used by shipped Agent/Manager; prefer `POST /api/account/emergency-token`) |

### Updates (agent)

| Method | Path | Description |
|--------|------|-------------|
| POST | `/api/updates/check` | Update check (contract updates.check.v1) |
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
| POST | `/api/admin/logs/clear-oops` | Clear oops dump log (CSRF) |
| POST | `/api/admin/logs/clear-app-errors` | Clear application errors log (CSRF) |

Admin panel also uses form POSTs to `admin.php` (e.g. add release, publish, delete release, save SMTP, send test email, save site settings, save billing, create reseller, regenerate reseller key, save product pricing). See Admin panel sections below.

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
| **Site** | Site URL, staging gate (require sign-in), **maintenance mode** (file-based: creates `lic-data/maintenance.on`; all visitors see maintenance page, no login; delete or rename the file via FTP/file manager to resume), session timeout, admin secret (CLI/cron), blocked users/IPs, post maintenance alert. **Billing** sub: Stripe secret key, webhook secret, PayPal client ID/secret/mode/brand, Stripe appearance (logo, colors, font), save billing settings |
| **Email** | SMTP settings (host, port, encryption, user, password, from); send test email (saves when password provided); email templates; last cron run (activity-alerts, license-expiry) |
| **Logs** | Activity log (requests, attacks, errors, downloads; includes failed login attempts); Oops dump; Application errors; clear buttons |
| **Resellers** | Reseller applications (approve/create account); reseller accounts (API key, regenerate key, pricing overrides) |
| **Intrusion** | Auth log (all auth events: success, failed login, rate limited); rate limit config (window, max per key); blocked list; unblock by email or IP; blocklist. Login obeys rate limits (per IP and per email); excess attempts return 429 and are logged. |
| **Products** | Plan names and descriptions; base pricing (subscription/perpetual cents); reseller price calculator |
| **Analytics** | Sales summary, sales by country, recent payments (Stripe/PayPal) |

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
