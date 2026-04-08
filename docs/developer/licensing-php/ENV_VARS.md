# Production environment variables (BSAFE Licensing PHP)

All `BSAFE_*` environment variables used by the licensing server. See also [GO_LIVE_CHECKLIST.md](GO_LIVE_CHECKLIST.md).

## Required for production

| Variable | Purpose | Example |
|----------|---------|---------|
| `BSAFE_AUTH_SECRET` | JWT signing secret (portal sessions). Optional: if unset, the app auto-generates and saves a strong secret to the store on first use. | `openssl rand -hex 32` (or omit) |

## Strongly recommended

| Variable | Purpose | Example |
|----------|---------|---------|
| `BSAFE_SITE_URL` | Public base URL (HTTPS). Used in emails and redirects. | `https://license.example.com` |
| `BSAFE_SECRET_STORE_KEY` | 32-byte key for encrypting OAuth client secrets at rest. Accepts base64 (preferred) or 64-char hex. If unset, the app can generate and save a key to site settings on first OAuth save (Admin shows readiness on Site settings). | base64 random 32 bytes (or omit) |
| `BSAFE_SMTP_HOST` | SMTP server host. | `smtp.example.com` |
| `BSAFE_SMTP_USER` | SMTP username. | `noreply@example.com` |
| `BSAFE_SMTP_PASS` | SMTP password. Required for signup and transactional emails. | (secret) |
| `BSAFE_SMTP_FROM` | From address for outgoing email. | `noreply@example.com` |
| `BSAFE_CRON_TOKEN` | Token for `/api/cron/activity-alerts`, `/api/cron/license-expiry`, and `/api/cron/refresh-rates`. Or use Admin > Site admin_secret. | Random token |

## Optional

| Variable | Purpose | Default |
|----------|---------|---------|
| `BSAFE_SKIP_CONFIG_CHECK` | Set to `1` to bypass production config checks (dev only). | unset |
| `BSAFE_SMTP_PORT` | SMTP port. | 587 |
| `BSAFE_SMTP_ENCRYPTION` | `starttls`, `ssl`, or `none`. | `starttls` |
| `BSAFE_DISABLE_LIVE_RATES` | If set, disables Frankfurter live fetches in the locale/rates helper used by `/api/cron/refresh-rates` (not used by the USD-only public store locale). | unset |
| `BSAFE_DEBUG` | Allow `bsafebugs.php` from non-localhost when set to `1`. Does **not** enable `?debug` HTML error output in `index.php` (that is **localhost only**). | unset |
| `BSAFE_OAUTH_GOOGLE_ENABLED` | Fallback enable flag for Google sign-in (Admin site settings override this). | unset / `0` |
| `BSAFE_OAUTH_GOOGLE_CLIENT_ID` | Google OAuth client ID fallback. | unset |
| `BSAFE_OAUTH_GOOGLE_CLIENT_SECRET` | Google OAuth client secret fallback. | unset |
| `BSAFE_OAUTH_MICROSOFT_ENABLED` | Fallback enable flag for Microsoft sign-in (Admin site settings override this). | unset / `0` |
| `BSAFE_OAUTH_MICROSOFT_CLIENT_ID` | Microsoft OAuth client ID fallback. | unset |
| `BSAFE_OAUTH_MICROSOFT_CLIENT_SECRET` | Microsoft OAuth client secret fallback. | unset |
| `BSAFE_OAUTH_MICROSOFT_TENANT` | Microsoft authority tenant fallback (`common` or tenant GUID). | `common` |

Config values in `config.php` and settings saved in Admin (e.g. SMTP, site_url) override these when set. Store/database settings take precedence over env and config.

## Maintenance mode (file-based)

Maintenance is **not** an env var. When enabled from Admin > Site > Site access (checkbox "Maintenance mode"), the app creates the file `lic-data/maintenance.on`. While this file exists, **all** requests (including `/login` and `/admin`) see the maintenance page; no one can log in. To resume normal operation, **delete or rename** `lic-data/maintenance.on` via FTP, SSH, or your host's file manager. The checkbox in Admin only works when you can already access Admin (so turn maintenance on from Admin, then use the file to turn it off when you cannot log in).

## Store pricing and currency

**Public store API is USD only.** `GET /api/store/locale` always returns `currency: "USD"`, `rates: { "USD": 1.0 }`, and `ratesSource: "usd_only"`. The store UI and checkout (Stripe and PayPal) charge in **USD**; there is no customer currency switcher on the current portal.

**Frankfurter / `refresh-rates` cron (optional):** The codebase still includes `GET /api/cron/refresh-rates` and helpers in `includes/locale_detect.php` that probe **Frankfurter** (api.frankfurter.dev) into a temp cache file for live USD conversion tables. That path is **not** used by the public store locale endpoint anymore. You can schedule `*/5 * * * * curl -s "https://yoursite.com/api/cron/refresh-rates?token=YOUR_CRON_TOKEN"` if you rely on those helpers elsewhere; otherwise it is optional. Behavior when probed: data updates once per day around 16:00 CET; the cron only does work after 15:00 UTC until it has that day's date. Override static rates with `LOCALE_USD_RATES_OVERRIDE` in `config.php` if needed. Set `BSAFE_DISABLE_LIVE_RATES=1` to skip live fetches in that subsystem.
