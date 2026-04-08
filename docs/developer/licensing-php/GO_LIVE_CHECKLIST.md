# Go-live checklist (Licensing PHP)

Use this before making the licensing server public.

**Merged view:** [Customer launch checklist](../../operations/CUSTOMER_LAUNCH_CHECKLIST.md) combines this file with agent release readiness and commercial gates.

- [ ] **Env and config**: Set `BSAFE_SITE_URL` to your public HTTPS URL. `BSAFE_AUTH_SECRET` (or `auth_secret` in config) is optional; if unset, the app auto-generates and saves it to the store on first use.
- [ ] **SMTP**: Configure SMTP in Admin > Email and click **Save SMTP**. Signup and "Send test email" use the same saved values. If signup fails with "cannot send email", ensure the password is saved and check Admin > Logs > Application errors.
- [ ] **Cron**: Set `BSAFE_CRON_TOKEN` or Admin > Site > Admin secret. Schedule `/api/cron/activity-alerts` (hourly) and `/api/cron/license-expiry` (daily). Optional: `/api/cron/refresh-rates` every 5 min (legacy Frankfurter cache; the public store uses USD-only locale, so this is not required for checkout display).
- [ ] **Stripe (if you sell paid plans)**: In Stripe Dashboard, enable **Customer portal** (test and live). Add webhook endpoint `https://your-public-origin/api/store/webhook` (include your URL subdirectory prefix if the app is not at the domain root) with events: `checkout.session.completed`, `invoice.paid`, `customer.subscription.updated`, `customer.subscription.deleted`, `invoice.payment_failed`. Paste signing secret and live/test secret keys in **Admin → Products → Billing** (see [STRIPE_SETUP.md](STRIPE_SETUP.md)).
- [ ] **Backup**: Back up `lic-data/` (and `config.php` if you store secrets there). Test a restore once.
- [ ] **Staging gate**: For a public site, turn **off** "Require sign-in" in Admin > Site so anyone can reach signup and store.
- [ ] **Maintenance mode**: File-based. When Admin > Site > "Maintenance mode" is checked and saved, the app creates `lic-data/maintenance.on`; all visitors (including `/login`) then see the maintenance page. To resume: delete or rename `lic-data/maintenance.on` via FTP or file manager (no login required).
- [ ] **HTTPS**: Use HTTPS in production. Ensure `site_url` matches your public URL.
- [ ] **Secrets**: Do not commit `config.php`. Keep backup of secrets secure.

After go-live: confirm signup flow and test email; confirm cron runs in Admin > Email; monitor Application errors log.
