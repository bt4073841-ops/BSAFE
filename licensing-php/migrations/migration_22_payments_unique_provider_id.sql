-- migration_22_payments_unique_provider_id.sql
-- B3: enforce uniqueness on (provider, provider_payment_id) so the same Stripe
-- session/PayPal capture cannot create duplicate licenses if the webhook fires
-- twice or the success page fallback races the webhook.
--
-- SQLite cannot ADD CONSTRAINT to an existing table, so we use a unique index
-- which is functionally equivalent and supported on legacy installs.
CREATE UNIQUE INDEX IF NOT EXISTS idx_payments_provider_paymentid_unique
  ON payments(provider, provider_payment_id);
