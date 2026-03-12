# BSAFE Licensing PHP Tests

Run all unit tests (from `licensing-php` directory or repo root):

```
php licensing-php/tests/run_all.php
```

Or run individual tests from the `licensing-php` directory:

```
php tests/validation_test.php
php tests/auth_test.php
php tests/email_config_test.php
php tests/rate_limit_test.php
php tests/schema_migrations_test.php
```

Exit code 0 = all passed, 1 = failures.
