-- Authenticator app (TOTP) fields on user_profiles.
ALTER TABLE user_profiles ADD COLUMN totp_secret TEXT DEFAULT '';
ALTER TABLE user_profiles ADD COLUMN totp_enabled INTEGER DEFAULT 0;
ALTER TABLE user_profiles ADD COLUMN totp_backup_codes TEXT DEFAULT '';
