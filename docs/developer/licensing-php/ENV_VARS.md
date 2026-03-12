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
| `BSAFE_DISABLE_LIVE_RATES` | If set, disables Frankfurter live rates; store uses the built-in static table. Leave unset to use live rates (recommended). | unset |
| `BSAFE_DEBUG` | Allow `bsafebugs.php` from non-localhost when set to `1`. | unset |

Config values in `config.php` and settings saved in Admin (e.g. SMTP, site_url) override these when set. Store/database settings take precedence over env and config.

## Maintenance mode (file-based)

Maintenance is **not** an env var. When enabled from Admin > Site > Site access (checkbox "Maintenance mode"), the app creates the file `lic-data/maintenance.on`. While this file exists, **all** requests (including `/login` and `/admin`) see the maintenance page; no one can log in. To resume normal operation, **delete or rename** `lic-data/maintenance.on` via FTP, SSH, or your host's file manager. The checkbox in Admin only works when you can already access Admin (so turn maintenance on from Admin, then use the file to turn it off when you cannot log in).

## Store pricing and currency

The store shows prices in the user's currency (from Accept-Language and IP) and lets them switch currency. **The same FX rate source is used for display and for the payment** (Stripe/PayPal): when a customer checks out in e.g. GBP, the charged amount in GBP is the store price converted at that same rate, so the invoice matches what they saw.

**Frankfurter (api.frankfurter.dev):** Free, no API key, no rate limits. Data is updated **once per day around 16:00 CET**. The app only probes **after 15:00 UTC** (16:00 CET). It then probes every 5 min until the API returns that day's date; once we have today's rates we stop and do not hit the API again until the next day's window. So we never hammer Frankfurter; we only request during the short window after their refresh until we have the new data.

**Where rates come from (in order):**
1. **Override** – If you define `LOCALE_USD_RATES_OVERRIDE` in `config.php`, that is used.
2. **Live (default)** – If you do *not* set `BSAFE_DISABLE_LIVE_RATES`, the app uses **Frankfurter**. Cache stores the API `date`; we only fetch after 15:00 UTC and until we have today's date. When Frankfurter fails we use the last cached file.
3. **Static** – Only if `BSAFE_DISABLE_LIVE_RATES=1` or Frankfurter is unreachable and no cache file exists (e.g. first run).

Schedule the cron every 5 min: `*/5 * * * * curl -s "https://yoursite.com/api/cron/refresh-rates?token=YOUR_CRON_TOKEN"`. The endpoint skips work when we already have today's rates or when it's before 15:00 UTC. To lock rates on purpose, use `LOCALE_USD_RATES_OVERRIDE`.
