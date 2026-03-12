-- Migration 9: Add product_type to releases (Agent, Manager, Rescue, Other)
CREATE TABLE releases_new(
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
INSERT INTO releases_new SELECT id, version, channel, 'agent', download_url, sha256, notes, min_version, rollout_percent, published, created_at, published_at FROM releases;
DROP TABLE releases;
ALTER TABLE releases_new RENAME TO releases;
CREATE INDEX IF NOT EXISTS idx_releases_channel_product_published ON releases(channel, product_type, published, published_at);
