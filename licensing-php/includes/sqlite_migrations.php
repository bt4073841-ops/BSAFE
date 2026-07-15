<?php
/**
 * Single source of truth for SQLite schema migrations after baseline schema.sql.
 * Used by api.php, admin.php, and index.php (staging gate) so API-first and page-first
 * boots apply the same DDL (avoids missing activity_log, alerts, etc.).
 */
declare(strict_types=1);

/**
 * @param PDO    $pdo     Open PDO with ERRMODE_EXCEPTION; WAL pragma should already be set by caller when used.
 * @param string $appRoot Absolute path to licensing-php root (directory containing migrations/).
 */
function bsafe_sqlite_apply_pending_migrations(PDO $pdo, string $appRoot): void {
    $root = rtrim($appRoot, '/\\');
    $m = $root . DIRECTORY_SEPARATOR . 'migrations' . DIRECTORY_SEPARATOR;

    $mig9Path = $m . 'migration_9_product_type.sql';
    if (is_file($mig9Path)) {
        $hasProductType = false;
        $info = [];
        try {
            $info = $pdo->query('PRAGMA table_info(releases)')->fetchAll(PDO::FETCH_ASSOC);
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'product_type') {
                    $hasProductType = true;
                    break;
                }
            }
        } catch (Throwable $e) {
            /* no releases table */
        }
        if (!$hasProductType && $info !== []) {
            $pdo->exec(file_get_contents($mig9Path) ?: '');
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(9, datetime('now'))");
        }
    }

    $migActivityPath = $m . 'migration_activity.sql';
    if (is_file($migActivityPath)) {
        try {
            $pdo->query('SELECT 1 FROM activity_log LIMIT 1');
        } catch (Throwable $e) {
            $pdo->exec(file_get_contents($migActivityPath) ?: '');
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(12, datetime('now'))");
        }
    }

    $migAlertsPath = $m . 'migration_13_alerts.sql';
    if (is_file($migAlertsPath)) {
        try {
            $pdo->query('SELECT 1 FROM alerts LIMIT 1');
        } catch (Throwable $e) {
            $pdo->exec(file_get_contents($migAlertsPath) ?: '');
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(13, datetime('now'))");
        }
    }

    $mig14Path = $m . 'migration_14_user_profile_timezone.sql';
    if (is_file($mig14Path)) {
        try {
            $info = $pdo->query('PRAGMA table_info(user_profiles)')->fetchAll(PDO::FETCH_ASSOC);
            $hasTz = false;
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'timezone') {
                    $hasTz = true;
                    break;
                }
            }
            if (!$hasTz) {
                $pdo->exec(file_get_contents($mig14Path) ?: '');
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(14, datetime('now'))");
            }
        } catch (Throwable $e) {
            /* user_profiles may not exist yet; skip migration */
        }
    }

    $mig15Path = $m . 'migration_15_user_type.sql';
    if (is_file($mig15Path)) {
        try {
            $info = $pdo->query('PRAGMA table_info(users)')->fetchAll(PDO::FETCH_ASSOC);
            $hasUserType = false;
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'user_type') {
                    $hasUserType = true;
                    break;
                }
            }
            if (!$hasUserType) {
                $pdo->exec(file_get_contents($mig15Path) ?: '');
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(15, datetime('now'))");
            }
        } catch (Throwable $e) {
            /* users table may not exist yet; skip migration */
        }
    }

    $mig16Path = $m . 'migration_16_must_change_password.sql';
    if (is_file($mig16Path)) {
        try {
            $info = $pdo->query('PRAGMA table_info(user_profiles)')->fetchAll(PDO::FETCH_ASSOC);
            $hasMustChange = false;
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'must_change_password') {
                    $hasMustChange = true;
                    break;
                }
            }
            if (!$hasMustChange) {
                $pdo->exec(file_get_contents($mig16Path) ?: '');
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(16, datetime('now'))");
            }
        } catch (Throwable $e) {
            /* user_profiles may not exist yet; skip migration */
        }
    }

    $mig17Path = $m . 'migration_17_sessions.sql';
    if (is_file($mig17Path)) {
        try {
            $pdo->query('SELECT 1 FROM sessions LIMIT 1');
        } catch (Throwable $e) {
            $pdo->exec(file_get_contents($mig17Path) ?: '');
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(17, datetime('now'))");
        }
    }

    $mig22Path = $m . 'migration_22_payments_unique_provider_id.sql';
    if (is_file($mig22Path)) {
        try {
            $idx = $pdo->query("SELECT 1 FROM sqlite_master WHERE type = 'index' AND name = 'idx_payments_provider_paymentid_unique' LIMIT 1")->fetch();
            if (!$idx) {
                // De-dupe any pre-existing duplicate rows so the unique index
                // creation does not fail on legacy installs. Keep the oldest row
                // (smallest rowid) per (provider, provider_payment_id).
                $pdo->exec("DELETE FROM payments WHERE rowid NOT IN (SELECT MIN(rowid) FROM payments GROUP BY provider, provider_payment_id)");
                $pdo->exec(file_get_contents($mig22Path) ?: '');
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(22, datetime('now'))");
            }
        } catch (Throwable $e) {
            error_log('[BSAFE migration 22 payments unique index] ' . $e->getMessage());
        }
    }

    $mig23Path = $m . 'migration_23_unique_trial_per_user.sql';
    if (is_file($mig23Path)) {
        try {
            $idx = $pdo->query("SELECT 1 FROM sqlite_master WHERE type = 'index' AND name = 'idx_licenses_user_trial_unique' LIMIT 1")->fetch();
            if (!$idx) {
                // De-dupe any pre-existing duplicate trial rows for the same
                // user_id (a side effect of the bug we are fixing). Keep the
                // oldest row (smallest rowid) so the customer keeps their
                // original expiry, drop the rest, then create the unique
                // partial index.
                $pdo->exec("DELETE FROM licenses WHERE plan_id = 'trial' AND rowid NOT IN (SELECT MIN(rowid) FROM licenses WHERE plan_id = 'trial' GROUP BY user_id)");
                $pdo->exec(file_get_contents($mig23Path) ?: '');
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(23, datetime('now'))");
            }
        } catch (Throwable $e) {
            error_log('[BSAFE migration 23 unique trial per user] ' . $e->getMessage());
        }
    }

    $mig24Path = $m . 'migration_24_totp.sql';
    if (is_file($mig24Path)) {
        try {
            $info = $pdo->query('PRAGMA table_info(user_profiles)')->fetchAll(PDO::FETCH_ASSOC);
            $hasTotp = false;
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'totp_enabled') {
                    $hasTotp = true;
                    break;
                }
            }
            if (!$hasTotp && $info !== []) {
                $pdo->exec(file_get_contents($mig24Path) ?: '');
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(24, datetime('now'))");
            }
        } catch (Throwable $e) {
            error_log('[BSAFE migration 24 totp] ' . $e->getMessage());
        }
    }
}
