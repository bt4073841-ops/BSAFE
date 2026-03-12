-- Database-backed sessions for shared hosting (PHP 7.4+)
CREATE TABLE IF NOT EXISTS sessions(
  id TEXT PRIMARY KEY,
  data TEXT NOT NULL,
  access_time INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_sessions_access ON sessions(access_time);
