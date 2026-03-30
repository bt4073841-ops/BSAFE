# CSRF Audit - licensing-php

## Summary

CSRF tokens protect against cross-site request forgery when a user is tricked into submitting a request from a malicious site while authenticated.

## CSRF implementation

- **Session token**: `$_SESSION['_csrf']` via `csrf_token()`, `csrf_field()`, `csrf_validate()`
- **Form field**: `<input type="hidden" name="_csrf" value="...">` (from `csrf_field()`)
- **API header**: `X-CSRF-Token` (from `meta[name="csrf-token"]`)
- **Validation**: `csrf_validate()` checks `$_POST['_csrf']` or `$_SERVER['HTTP_X_CSRF_TOKEN']`

## API endpoints (api.php)

| Endpoint | Has api_require_csrf | Called via | Status |
|----------|---------------------|------------|--------|
| POST /api/auth/signup/request-code | Yes | window.api() | OK |
| POST /api/auth/signup/verify-code | Yes | window.api() | OK |
| POST /api/auth/login | Yes | window.api() | OK |
| POST /api/auth/mfa/verify | Yes | window.api() | OK |
| POST /api/auth/mfa/toggle | Yes | window.api() | OK |
| POST /api/auth/logout | Yes | fetch (fixed) | OK |
| POST /api/auth/reset-password/request | Yes | window.api() | OK |
| POST /api/auth/reset-password/verify | Yes | window.api() | OK |
| POST /api/account/profile | Yes | window.api() | OK |
| POST /api/account/password | Yes | window.api() | OK |
| POST /api/account/emergency-token | If no `Authorization: Bearer` | browser: raw fetch + CSRF; Manager: Bearer, no CSRF | OK |
| POST /api/support/send | Yes | window.api() | OK |
| POST /api/alerts/read-all | Yes | window.api() | OK |
| POST /api/alerts/:id/read | Yes | window.api() | OK |
| POST /api/licenses/revoke | Yes | window.api() | OK |
| POST /api/store/create-checkout | Yes | window.api() | OK |
| POST /api/store/create-upgrade-checkout | Yes | window.api() | OK |
| POST /api/account/billing-portal | Yes | window.api() | OK |
| POST /api/account/manager-tokens | Yes | window.api() | OK |
| PATCH /api/account/manager-tokens/:id | If no `Authorization: Bearer` | window.api(); Manager: Bearer renames connection | OK |
| DELETE /api/account/manager-tokens/:id | Yes | window.api() | OK |
| POST /api/admin/activity/clear-all | Yes | fetch + X-CSRF-Token | OK |
| POST /api/admin/activity/reset-summary | Yes | fetch + X-CSRF-Token | OK |
| POST /api/admin/unblock-rate-limit | Yes | form (Admin > Intrusion) | OK |
| POST /api/admin/logs/clear-oops | Yes | fetch + X-CSRF-Token | OK |
| POST /api/admin/logs/clear-app-errors | Yes | fetch + X-CSRF-Token | OK |

**Exempt (different auth / not browser-initiated):**
- api/store/webhook - Stripe signature
- api/licenses/activate, refresh - license key auth
- api/updates/check, report - license key auth
- api/reseller/apply - public form, rate limited
- api/reseller/purchase - API key auth
- api/licenses/emergency-token/upload - no session; validates license key + activation (optional server archive; not primary product flow)

## Forms

| Form | Has csrf_field | Status |
|------|----------------|--------|
| Gate page (staging) | Yes | OK |
| Admin login | admin_csrf (session) | OK |
| Admin forms (all) | Yes (csrf_field) | OK |

## JavaScript fetch

| Call | Sends CSRF | Status |
|------|------------|--------|
| window.api() | Yes (X-CSRF-Token) | OK |
| window.logout() | Yes (fixed) | OK |
| account.php generateEmergencyToken | Yes (X-CSRF-Token) | OK |
| admin_views test-smtp, send-test-email | Via FormData (csrf_field in form) | OK |
| admin_views activity reset/clear | Yes (X-CSRF-Token) | OK |
| admin_views clear-oops, clear-app-errors | Yes (X-CSRF-Token) | OK |
