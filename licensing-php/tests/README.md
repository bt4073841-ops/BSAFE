# BSAFE Licensing PHP Tests

Run all unit tests (from `licensing-php` directory or repo root):

```
php licensing-php/tests/run_all.php
```

Or on Windows:

```
run-tests.bat
```

Individual tests (from the `licensing-php` directory):

```
php tests/validation_test.php
php tests/auth_test.php
php tests/totp_test.php
php tests/qr_test.php
php tests/mfa_login_test.php
php tests/schema_migrations_test.php
```

Exit code 0 = all passed, 1 = failures.

## MFA / authenticator coverage

| File | What it checks |
|------|----------------|
| `totp_test.php` | RFC 6238 vectors, Base32, backup codes, otpauth URIs |
| `qr_test.php` | QR matrix + SVG generation for provisioning URIs |
| `mfa_login_test.php` | Method resolution, TOTP verify, encrypted secrets, challenge begin |
| `schema_migrations_test.php` | SQLite migrations including TOTP columns on `user_profiles` |
