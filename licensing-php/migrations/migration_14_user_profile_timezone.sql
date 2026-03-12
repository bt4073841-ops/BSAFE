-- Add timezone and date_locale to user_profiles for localized date display
ALTER TABLE user_profiles ADD COLUMN timezone TEXT NOT NULL DEFAULT 'UTC';
ALTER TABLE user_profiles ADD COLUMN date_locale TEXT NOT NULL DEFAULT '';
