-- Public manager app id (bsapp_…) paired with secret key (bsm_…); legacy rows keep empty app_public_id
ALTER TABLE manager_connection_tokens ADD COLUMN app_public_id TEXT NOT NULL DEFAULT '';
