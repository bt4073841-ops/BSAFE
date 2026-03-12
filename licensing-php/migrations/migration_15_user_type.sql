-- Add user_type to users: 'user' | 'reseller' | 'nonprofit'. Admin is separate (admin_users).
ALTER TABLE users ADD COLUMN user_type TEXT NOT NULL DEFAULT 'user';
