-- Add must_change_password to user_profiles for forced password reset on next login
ALTER TABLE user_profiles ADD COLUMN must_change_password INTEGER NOT NULL DEFAULT 0;
