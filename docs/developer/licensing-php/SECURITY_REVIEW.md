# Security review (Licensing PHP)

Quick reference for security-relevant behavior and recent hardening.

## Authentication and passwords

- **Password verification**: `auth_verify_password()` uses `hash_equals()` for constant-time comparison. PBKDF2 with configurable iterations.
- **Gate (staging)**: When "Require sign-in" is on, the gate accepts only **portal users** (email + account password). No separate gate password. CSRF required on the gate form.
- **Maintenance mode**: File-based. If `lic-data/maintenance.on` exists, the app serves the maintenance page for **all** paths (no bypass for `/login` or `/admin`). No one can log in. Remove the file to resume.
- **Gate hardening**: Gate email is validated with `validation_email()`; invalid or empty email does not hit the DB. Gate password length capped at 256 chars. Failed gate attempts are rate-limited using the same `login_ip` rule as the main login (configurable in Admin > Intrusion).

## Input validation and output encoding

- **Redirects**: `validation_redirect_path()` and `validation_gate_redirect_path()` allowlist the first path segment; no `//`, `\`, or `:` to prevent open redirects.
- **Admin `$_GET['msg']`**: Capped at 500 chars before display; output with `htmlspecialchars($message)`.
- **Activity log (Admin > Logs)**: `activity_type` from GET is allowlisted (`attack`, `download`, `error`, `account_created`, `account_deleted`). `activity_q` search string capped at 200 chars. Both passed as bound parameters to storage.
- **Stored queries**: Activity log, payments, and audit use PDO prepared statements / bound parameters; no raw concatenation of user input into SQL.

## CSRF and rate limiting

- **CSRF**: State-changing API and admin forms require CSRF (session token). Gate form uses `csrf_field()` and `csrf_validate()`.
- **Rate limits**: Login (and gate), signup, password reset, admin access, checkout, support, etc. use `rate_limit()` / `rate_limit_by_id()` with configurable window/max in Admin > Intrusion. Failed gate attempts count toward the same IP limit as main login.

## Other

- **Checkout and license issuance**: See **`PAYMENT_AND_CHECKOUT_SECURITY.md`** (complete-session auth, no license keys in browser JSON, webhook-first).
- **Unsafe URL check**: `check_unsafe_urls()` scans GET/POST for `javascript:`, `data:`, etc. and returns 400 + rate limits the IP.
- **Blocklist**: IP and email blocklist checked before rate limit. Admin area unauthenticated access uses `admin_access_ip` (default 0 = instant block).
- **Secrets**: `auth_secret` and `admin_secret` resolved from store/config; no gate or admin password in config anymore.

## Changelog (recent)

- **Payments**: `GET /api/store/complete-session` requires portal auth and matches Stripe session `metadata.userId`; response must not include `licenseKey`. Duplicate `createLicenseAndPaymentIfNew` rows do not return existing keys unless `returnExistingLicenseKey` (server-only, reseller API). See `PAYMENT_AND_CHECKOUT_SECURITY.md`.
- **Updates**: `POST /api/updates/check` returns release metadata (`version`, `downloadUrl`, `sha256`, `notes`, `updateAvailable`) only when `licenseKey` + `machineId` match an active, non-expired activation. Cron JSON errors omit exception text (details in logs only). `index.php` `?debug` is localhost-only.
- Gate: added email validation and rate limiting on failed attempt; password length cap 256.
- Admin: `$_GET['msg']` length cap 500; activity log filter allowlist and `activity_q` cap 200.
- Alerts page: alert id escaped for CSS attribute selector in `markRead` (prevents selector injection); null checks for DOM elements in load().
