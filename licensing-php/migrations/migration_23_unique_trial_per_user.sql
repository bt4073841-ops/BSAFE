-- migration_23_unique_trial_per_user.sql
-- W2.1: enforce one trial license per user_id at the database layer so two
-- concurrent POSTs to /api/store/checkout cannot both insert a trial license
-- for the same account. Server-side code in api.php now wraps the claim in a
-- transaction; this index is the authoritative race guard.
--
-- SQLite supports partial unique indexes which is exactly what we want
-- (uniqueness only matters when plan_id = 'trial', not for paid plans).
CREATE UNIQUE INDEX IF NOT EXISTS idx_licenses_user_trial_unique
  ON licenses(user_id) WHERE plan_id = 'trial';
