# Audit: Incomplete or Unexpected Behavior (Licensing PHP)

Findings from a pass over the site. Items are **fixed**, **documented**, or **recommended** for follow-up.

---

## Fixed in this pass

- **Docs default section**: `/docs` with no segment used default `getting-started`, which has no tab in the docs UI, so the Overview tab was not active. Default is now `overview` so the first tab is correctly highlighted.
- **API_AND_FEATURES.md**: Route listed as `/coming_soon`; corrected to `/coming-soon` (actual path).
- **Alerts page**: Added null checks for `noauth`, `authed`, `listEl`, `emptyEl` before DOM access; error path now uses `listEl` with null check. `markRead` selector escape: alert id is now escaped for CSS attribute selector (backslash and double-quote) via `escCssAttrVal()` to avoid broken or injectable selectors.
- **api.php**: Removed duplicate `rate_limit_by_id` definition and redundant `require_once` for `rate_limit.php` (second block was dead code; the function is defined once near the top of the file).

---

## Documentation / config mismatches

- **Storage default**: Code treats `storage` as “use JSON unless explicitly `'sqlite'`” (so `null` or `''` → JSON). Some docs say “null = auto-choose (SQLite if available, else JSON)”. In practice there is no auto-choose; only `'sqlite'` selects SQLite. If you want that documented clearly, add a note in `config.sample.php` and STORAGE.html: e.g. “Set `'storage' => 'sqlite'` for SQLite; omit or use anything else for JSON.”

---

## Optional / nice-to-have

- **Reseller / nonprofit applications**: Submissions are stored and shown in Admin; no automatic “we received your application” email is sent to the applicant. If you want that, add a call to `bsafe_send_email()` (or a dedicated template) after saving the application, using the same pattern as signup.
- **Support email**: Support form returns 503 “Support is not configured” only if both store and branding support email are empty. Branding defaults to `support@bsafesoft.com`, so in practice support is only “off” if you explicitly clear it. No change needed unless you want support to be off by default until the admin sets it in Site settings.
- **Password rules**: Server uses `config.php` `password_rules`; client rules come from `GET /api/auth/password-rules`. If you change rules in config, ensure the client (signup, reset, account password) fetches rules so validation messages stay in sync. Already wired; just something to keep in mind when editing config.

---

## Working as intended (no change)

- **bsafebugs.php**: Restricted to localhost or `BSAFE_DEBUG=1`; returns 403 otherwise. Safe.
- **USER_AGREEMENT.txt**: Checked at `licensing-php/docs/legal/USER_AGREEMENT.txt` and repo root `docs/legal/`; user-agreement page uses it when present.
- **Static assets**: Index serves both `/css/` and `/public/css/` (and images/js). Checkout error pages in api.php use `$basePath . '/public/css/style.css'`; that path is handled. Layout uses `$basePath . '/css/style.css'`; both work with current rewrite/static handling.
- **Invalid page names**: Unknown page names from the URL end up in the generic “Not found” body; no file include with user-controlled names.
- **Support page when not signed in**: Shows “Not signed in” and sign-in link; no crash.
- **Admin area rate limit**: Default 0 attempts (instant block) for unauthenticated `/admin`; UI hints “0 = instant block (recommended)”.

---

## Suggested follow-up (not bugs)

- **GO_LIVE_CHECKLIST**: Add “Set support email in Admin > Site (or env) so the Support form works” if you want it called out explicitly.
- **Cron**: If you use FX conversion, ensure `/api/cron/refresh-rates` is scheduled every 5 minutes; otherwise locale pricing may use stale or static rates.
- **Backup**: Checklist already says to back up `lic-data/` and test restore; worth doing before go-live.

---

## Summary

No critical broken flows were found. The two code/docs fixes above (docs default section and coming-soon path) are applied. The rest are doc/config clarity, optional features (e.g. reseller/nonprofit confirmation email), and reminders that are already in GO_LIVE_CHECKLIST or ENV_VARS.
