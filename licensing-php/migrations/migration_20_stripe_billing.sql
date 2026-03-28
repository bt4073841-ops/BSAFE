-- Stripe subscription billing metadata (auto-applied by PdoStore::ensureStripeBillingSchema on first use; run this for manual upgrades or non-PHP tooling)
-- SQLite: if a column already exists, skip that line (error is harmless when using ensureStripeBillingSchema).

ALTER TABLE licenses ADD COLUMN stripe_customer_id TEXT DEFAULT '';
ALTER TABLE licenses ADD COLUMN stripe_subscription_id TEXT DEFAULT '';
ALTER TABLE licenses ADD COLUMN subscription_status TEXT DEFAULT '';
ALTER TABLE licenses ADD COLUMN subscription_cancel_at_period_end INTEGER DEFAULT 0;

ALTER TABLE user_profiles ADD COLUMN stripe_customer_id TEXT DEFAULT '';
