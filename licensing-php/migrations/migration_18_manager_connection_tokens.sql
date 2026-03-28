-- BSAFE Manager connection keys (hashed at rest; Bearer bsm_... for API)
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
