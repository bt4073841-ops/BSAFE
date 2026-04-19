-- BSAFE Licensing DB schema (migrations 1-8)
CREATE TABLE IF NOT EXISTS users(
  id TEXT PRIMARY KEY,
  email TEXT NOT NULL,
  password_hash TEXT NOT NULL,
  created_at TEXT NOT NULL,
  terms_accepted_at TEXT NOT NULL DEFAULT '',
  terms_version TEXT NOT NULL DEFAULT '',
  account_status TEXT NOT NULL DEFAULT 'active'
);
CREATE TABLE IF NOT EXISTS licenses(
  id TEXT PRIMARY KEY,
  license_key TEXT NOT NULL UNIQUE,
  user_id TEXT NOT NULL,
  plan_id TEXT NOT NULL,
  status TEXT NOT NULL,
  seat_limit INTEGER NOT NULL,
  created_at TEXT NOT NULL,
  expires_at TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS activations(
  id TEXT PRIMARY KEY,
  license_id TEXT NOT NULL,
  machine_id TEXT NOT NULL,
  machine_name TEXT NOT NULL,
  created_at TEXT NOT NULL,
  last_seen_at TEXT NOT NULL,
  UNIQUE(license_id, machine_id)
);
CREATE TABLE IF NOT EXISTS audit_log(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  created_at TEXT NOT NULL,
  event_type TEXT NOT NULL,
  detail TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS external_identities(
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  provider TEXT NOT NULL,
  provider_sub TEXT NOT NULL,
  email TEXT NOT NULL,
  created_at TEXT NOT NULL,
  last_login_at TEXT NOT NULL,
  UNIQUE(provider, provider_sub)
);
CREATE TABLE IF NOT EXISTS user_profiles(
  user_id TEXT PRIMARY KEY,
  full_name TEXT NOT NULL DEFAULT '',
  company_name TEXT NOT NULL DEFAULT '',
  mfa_email_enabled INTEGER NOT NULL DEFAULT 0,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS signup_pending(
  ticket TEXT PRIMARY KEY,
  email TEXT NOT NULL,
  password_hash TEXT NOT NULL,
  full_name TEXT NOT NULL DEFAULT '',
  expires_epoch INTEGER NOT NULL,
  created_at TEXT NOT NULL,
  terms_accepted INTEGER NOT NULL DEFAULT 0,
  terms_version TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS email_challenges(
  id TEXT PRIMARY KEY,
  ticket TEXT NOT NULL,
  purpose TEXT NOT NULL,
  email TEXT NOT NULL,
  user_id TEXT NOT NULL DEFAULT '',
  code_hash TEXT NOT NULL,
  expires_epoch INTEGER NOT NULL,
  created_at TEXT NOT NULL,
  consumed INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS payments(
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  provider TEXT NOT NULL,
  provider_payment_id TEXT NOT NULL,
  amount_cents INTEGER NOT NULL,
  currency TEXT NOT NULL,
  status TEXT NOT NULL,
  plan_id TEXT NOT NULL,
  license_id TEXT NOT NULL,
  metadata_json TEXT NOT NULL DEFAULT '{}',
  created_at TEXT NOT NULL,
  UNIQUE(provider, provider_payment_id)
);
CREATE TABLE IF NOT EXISTS machine_inventory(
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  license_id TEXT NOT NULL,
  machine_id TEXT NOT NULL,
  machine_name TEXT NOT NULL,
  first_seen_at TEXT NOT NULL,
  last_seen_at TEXT NOT NULL,
  status TEXT NOT NULL,
  UNIQUE(license_id, machine_id)
);
CREATE TABLE IF NOT EXISTS trial_used_emails(
  email TEXT PRIMARY KEY,
  used_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS admin_users(
  user_id TEXT PRIMARY KEY,
  granted_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS site_settings(
  key TEXT PRIMARY KEY,
  value TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS payout_accounts(
  id TEXT PRIMARY KEY,
  provider TEXT NOT NULL,
  account_name TEXT NOT NULL,
  account_ref TEXT NOT NULL,
  currency TEXT NOT NULL,
  is_active INTEGER NOT NULL DEFAULT 1,
  notes TEXT NOT NULL DEFAULT '',
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS schema_version(
  version INTEGER PRIMARY KEY,
  applied_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS rate_limits(
  key TEXT PRIMARY KEY,
  window_sec INTEGER NOT NULL,
  max_hits INTEGER NOT NULL,
  window_start INTEGER NOT NULL,
  hit_count INTEGER NOT NULL,
  updated_epoch INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS releases(
  id TEXT PRIMARY KEY,
  version TEXT NOT NULL,
  channel TEXT NOT NULL,
  product_type TEXT NOT NULL DEFAULT 'agent',
  download_url TEXT NOT NULL,
  sha256 TEXT NOT NULL,
  notes TEXT NOT NULL DEFAULT '',
  min_version TEXT NOT NULL DEFAULT '',
  rollout_percent INTEGER NOT NULL DEFAULT 100,
  published INTEGER NOT NULL DEFAULT 0,
  created_at TEXT NOT NULL,
  published_at TEXT NOT NULL DEFAULT '',
  UNIQUE(version, channel, product_type)
);
CREATE TABLE IF NOT EXISTS update_events(
  id TEXT PRIMARY KEY,
  license_id TEXT NOT NULL DEFAULT '',
  machine_id TEXT NOT NULL,
  event_type TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT '',
  from_version TEXT NOT NULL DEFAULT '',
  to_version TEXT NOT NULL DEFAULT '',
  correlation_id TEXT NOT NULL DEFAULT '',
  error_code TEXT NOT NULL DEFAULT '',
  error_message TEXT NOT NULL DEFAULT '',
  detail_json TEXT NOT NULL DEFAULT '{}',
  created_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS renewal_reminders(
  license_id TEXT NOT NULL,
  reminder_type TEXT NOT NULL,
  sent_at TEXT NOT NULL,
  PRIMARY KEY(license_id, reminder_type)
);
CREATE INDEX IF NOT EXISTS idx_licenses_user_id ON licenses(user_id);
CREATE INDEX IF NOT EXISTS idx_licenses_status ON licenses(status);
-- One trial license per user, enforced at the DB layer so concurrent trial
-- POSTs cannot both succeed (W2.1).
CREATE UNIQUE INDEX IF NOT EXISTS idx_licenses_user_trial_unique
  ON licenses(user_id) WHERE plan_id = 'trial';
CREATE INDEX IF NOT EXISTS idx_activations_license_id ON activations(license_id);
CREATE INDEX IF NOT EXISTS idx_releases_channel_product_published ON releases(channel, product_type, published, published_at);
CREATE INDEX IF NOT EXISTS idx_update_events_created ON update_events(created_at);
CREATE TABLE IF NOT EXISTS alerts(
  id TEXT PRIMARY KEY,
  user_id TEXT,
  scope TEXT NOT NULL DEFAULT 'user',
  type TEXT NOT NULL,
  severity TEXT NOT NULL DEFAULT 'warning',
  title TEXT NOT NULL,
  message TEXT NOT NULL DEFAULT '',
  detail_json TEXT NOT NULL DEFAULT '{}',
  created_at TEXT NOT NULL,
  read_at TEXT,
  expires_at TEXT
);
CREATE INDEX IF NOT EXISTS idx_alerts_user ON alerts(user_id);
CREATE INDEX IF NOT EXISTS idx_alerts_scope ON alerts(scope);
CREATE INDEX IF NOT EXISTS idx_alerts_created ON alerts(created_at);
CREATE TABLE IF NOT EXISTS sessions(
  id TEXT PRIMARY KEY,
  data TEXT NOT NULL,
  access_time INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_sessions_access ON sessions(access_time);
CREATE TABLE IF NOT EXISTS manager_connection_tokens(
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  label TEXT NOT NULL,
  token_hash TEXT NOT NULL UNIQUE,
  created_at TEXT NOT NULL,
  last_used_at TEXT,
  app_public_id TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS idx_manager_connection_tokens_user ON manager_connection_tokens(user_id);
