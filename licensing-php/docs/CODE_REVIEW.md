# Licensing PHP Code Review

Comprehensive line-by-line review of the licensing server codebase. Last updated after deep security review.

## Summary

| Area | Status | Notes |
|------|--------|-------|
| config_validate.php | OK | Production checks for admin_secret, site_url. auth_secret not checked (auto-generated on first use). |
| security_headers.php | OK | HSTS when HTTPS detected |
| rate_limit.php | OK | IP-based rate limiting with file locking |
| rate_limit_unblock.php | OK | Config, unblock by email/IP, list blocked |
| validation.php | OK | Release upload, path_under, password, email, etc. |
| admin_handlers.php | FIXED | Rate limit keys, path traversal fix |
| admin_views.php | FIXED | Rate limit UI shows all rules |
| api.php | FIXED | Path traversal fix for download |
| public/router.php | FIXED | Path traversal fix for static files |

## Issues Found and Fixed

### 1. Rate limit settings not saved (FIXED)
- **admin_handlers.php** save-rate-limit-settings: The `$keys` array was missing `pw_reset_ip`, `emergency_token`, `emergency_token_upload`, `account_pw_change`. Settings for these would never be persisted.
- **admin_views.php** rate-limits tab: The `$rlKeys` map was missing the same keys.
- **Fix**: Added all keys to both arrays.

### 2. Path traversal via realpath prefix (FIXED)
- **api.php** download: `strpos($realFile, $realData) !== 0` allowed "D:\data" to match "D:\data2\..." (sibling directory).
- **admin_handlers.php** delete-release, clean-old-release-files: Same vulnerability.
- **public/router.php** static file check: Same pattern.
- **Fix**: Added `validation_path_under($realFile, $realDir)` which requires the character after `$realDir` to be `/` or `\`, preventing "D:\data" from matching "D:\data2\...".

## Minor Inconsistencies (Not Fixed)

### 2. Some rate limits use hardcoded values
These endpoints use hardcoded window/max instead of `rate_limit_config()`:
- `rate_limit_checkout()`: 60, 10
- `support_ip`: 60, 10
- `support_user`: 3600, 5
- `emergency_token`: 60, 10
- `emergency_token_upload`: 60, 20

They match RATE_LIMIT_FILES defaults. To make them configurable from Admin > Intrusion, they would need to call `rate_limit_config($store, $key)` and pass the store. Low priority.

### 3. reseller_purchase not in RATE_LIMIT_FILES
`reseller_purchase` and `reseller_purchase_reseller` are used in api.php but not in RATE_LIMIT_FILES. They cannot be unblocked or configured from the admin UI. Intentional (internal limits).

## Security Checklist

- [x] CSRF on all admin POSTs and state-changing API
- [x] XSS: htmlspecialchars, json_encode for JS strings
- [x] SQL: PDO prepared statements
- [x] Rate limiting: login, signup, pw reset, admin, etc.
- [x] Blocklist before rate limit
- [x] Password validation (server + client)
- [x] Redirect path validation
- [x] Release upload: extension allowlist, size limit, filename validation
- [x] Config validation for production
- [x] HSTS when HTTPS

## File-by-File Notes

### config_validate.php
- Line 10: `strpos($configPath, 'config.sample')` - handles sample config
- auth_secret: not validated; app auto-generates and saves to store on first use (bsafe_resolve_auth_secret)
- admin_secret when set must be 32+ chars, not weak
- site_url when set should use https://

### security_headers.php
- Line 8-10: HTTPS detection includes X-Forwarded-Proto for proxies
- Line 11: headers_sent() check before sending

### rate_limit.php
- Line 13: Key sanitized with preg_replace for filename safety
- Line 15-16: On fopen/lock failure, returns true (fail open) to avoid blocking on disk issues
- Line 21-22: Expired entries pruned before check

### rate_limit_unblock.php
- Line 11: getSiteSetting falls back to RATE_LIMIT_FILES defaults
- Line 105-106: idType 'email' uses specific baseKeys for email hash lookup
- Line 116-126: idType 'user' resolves userId hash to email for unblock
- Line 195: ipBasedFiles must include all IP-based rate limit keys for unblock to work

### validation.php
- Line 58-59: validation_release_upload checks error, filename (null, .., slashes), extension, size
- Line 66: pathinfo can return empty for "file." - we require non-empty ext
- Line 70: Size 0 rejected (empty upload)

### admin_handlers.php add-release
- Line 336-341: uploadError blocks save when file validation fails
- Line 363-366: uploadError === null required before upsertRelease
- When move_uploaded_file fails, we still save (with default URL). Message warns user.

### api.php
- Login: rate_limit IP then email, only on failed attempt
- pw reset: pw_reset_ip then pw_reset_email
- account password change: uses rate_limit_config for account_pw_change
- Download: validation_path_under ensures file is under dataDir (symlink-safe)

## Deep Review Findings

### Storage (storage_pdo.php, storage_json.php)
- All queries use PDO prepared statements or parameterized JSON. No SQL injection.
- JsonStore uses flock on .lock for consistency. Table names from allowlist only.

### Blocklist (blocklist.php)
- blocklist_load + blocklist_save: No locking on load. Concurrent write could corrupt. Low risk for single-server.
- blocklist_add_ip: Validates IP length (45), no whitespace. Reason truncated to 200 chars.
- blocklist_warning_add_ip: Migrates old string format to array format in-place.

### Email (email.php)
- bsafe_send_email: $to comes from caller (validation_email in api). Code and site_name escaped for HTML.
- SMTP credentials from config. No user input in headers.

### CSRF (csrf.php)
- hash_equals for constant-time comparison. Token from session, 32 bytes random.

### Auth (auth.php)
- auth_verify_password: hash_equals, iteration count bounded 1000-10000000 (DoS prevention).
- auth_hash_password: random salt, PBKDF2.

### Session JWT (session_jwt.php)
- HMAC-SHA256. Exp checked. Signature verified with hash_equals.

### Downloads page (pages/downloads.php)
- downloads_safe_href: Rejects javascript:, data:, vbscript:. Allows https?:// and relative /.
- Protocol-relative (//evil.com) would pass preg_match. URLs are admin-controlled from releases.

### Error handler (error_handler.php)
- bsafe_oops_dump: Logs path, query, referer. No sensitive data in user-facing output.
- bsafe_oops_html: $msg escaped with htmlspecialchars.
