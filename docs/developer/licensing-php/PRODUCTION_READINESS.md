# Production readiness (Licensing PHP)

Architectural review and gaps before production.

## In good shape

- **Security**: CSRF on state-changing API and admin; rate limiting on signup/login/checkout; PBKDF2 password hashing; JWT sessions; admin secret for CLI/cron; security headers (HSTS etc.).
- **Structure**: Single entrypoint (`api.php`), shared includes (auth, email, validation, store), clear route ordering.
- **Email**: Central `get_email_cfg()`; templating with logo and legal footer; SMTP errors logged to Application errors; signup and admin flows use same config (save SMTP in Admin > Email).
- **Operations**: Health check at `GET /api/health` and `GET /api/healthz` (no config/store); cron runs and failures logged to site_settings and Application errors; "Last cron run" shown in Admin > Email.
- **Docs**: ENV_VARS.md, GO_LIVE_CHECKLIST.md, API_AND_FEATURES.md (full endpoint and admin reference), runbook updated (backup, staging gate, maintenance mode, env links).
- **Maintenance**: File-based (`lic-data/maintenance.on`); when present, all visitors see maintenance page. Delete file to resume (no login required).

## Must-have before go-live

- Env and config checklist: site_url, SMTP, cron token (see GO_LIVE_CHECKLIST.md). auth_secret is optional (auto-generated if not set).
- Back up `lic-data/` (and config if not env-only); test restore.
- Confirm SMTP saved in Admin > Email so signup and test email use the same config.
- Turn off staging gate in Admin > Site for public production unless you want a closed site.

## Should-have

- Required env vars documented in ENV_VARS.md (and linked from runbook).
- Diagnostic script `bsafebugs.php`: localhost-only (or BSAFE_DEBUG=1); use for doc root, config, data dir, storage, PHP version.

## Nice-to-have

- More tests: auth helpers, get_email_cfg, rate limits, signup path with mocked email.
- CI: run full test suite including schema/migrations on fresh DB (see licensing-php-tests workflow).
- Cron run/failure logging and "last run" in Admin (implemented: last_cron_activity_alerts, last_cron_license_expiry in site_settings; Admin > Email shows last run).

## Optional

- Reseller and non-profit flows: reuse same email and config patterns when those features are added.
