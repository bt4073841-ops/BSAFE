# BSAFE Licensing Server (PHP)

PHP implementation of the BSAFE licensing server. API, admin panel, and portal.

## Setup

1. Copy `config.sample.php` to `config.php`
2. Set SMTP (in config or Admin panel). `auth_secret` is optional (auto-generated and saved to the store on first use).
3. Ensure `lic-data/` is writable

## Password rules

Configure in `config.php` under `password_rules` (optional). Defaults: min 8 chars, uppercase, lowercase, digit.

## Tests (in repo: offline/licensing-php-tests/)

Tests live in the **offline** folder and are not deployed to the live site. Run from repo root:

```bash
php offline/licensing-php-tests/run_all.php
```

Or individual tests: `php offline/licensing-php-tests/validation_test.php`, `auth_test.php`, `email_config_test.php`, `rate_limit_test.php`, `schema_migrations_test.php`. Exit 0 = pass, 1 = fail.

## Documentation (in repo: offline/licensing-php-docs/)

Docs live in the **offline** folder and are not deployed to the live site. From the repo:

- **API and features:** [offline/licensing-php-docs/API_AND_FEATURES.md](../offline/licensing-php-docs/API_AND_FEATURES.md)
- **User notifications:** [offline/licensing-php-docs/NOTIFICATION_PROTOCOL.md](../offline/licensing-php-docs/NOTIFICATION_PROTOCOL.md)
- **Go-live:** [offline/licensing-php-docs/GO_LIVE_CHECKLIST.md](../offline/licensing-php-docs/GO_LIVE_CHECKLIST.md)
- **Environment variables:** [offline/licensing-php-docs/ENV_VARS.md](../offline/licensing-php-docs/ENV_VARS.md)

## Production / what to upload

Upload the **licensing-php** folder to your live server, but **do not upload** the repo root **offline/** folder. Everything under `offline/` (docs, licensing-php-docs, licensing-php-tests) is for local use and CI only.

- `BSAFE_AUTH_SECRET` optional (auto-generated if unset). Configure SMTP in Admin > Email and click Save SMTP.
- Use HTTPS. See offline/licensing-php-docs/GO_LIVE_CHECKLIST.md for cron, backup, staging gate, and maintenance mode (file `lic-data/maintenance.on`).
