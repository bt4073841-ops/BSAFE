-- OAuth-only portal accounts use a random placeholder password hash.
-- local_password_auth = 0 hides password change in My Account and uses email confirmation for self-delete.
ALTER TABLE users ADD COLUMN local_password_auth INTEGER NOT NULL DEFAULT 1;

-- Accounts created by OAuth before this column existed get DEFAULT 1. For a known OAuth-only user, run:
-- UPDATE users SET local_password_auth=0 WHERE lower(email)='user@example.com';
