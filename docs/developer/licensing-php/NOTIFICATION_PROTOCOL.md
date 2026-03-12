# User notification protocol

Feedback (success, error, info) must be visible **where the user is looking**, without scrolling. The portal uses a fixed toast for all user-facing notifications.

## Standard: fixed toast

- **Position**: Fixed at top of viewport (`top: 1rem`), centered horizontally. Always in view.
- **Trigger**: Any action that needs to tell the user something (save, error, copy, etc.) should use the shared API below.
- **Dismiss**: Auto-dismiss after 5 seconds; click to dismiss immediately.
- **Types**: `success` (green), `error` (red), `info` (blue), `warning` (amber).

## API (portal pages)

Available globally after layout loads:

- **`window.setMsg(text, type)`**  
  Show a toast. `type` is `'success'`, `'error'`, `'info'`, or `'warning'` (defaults to `'info'`).

- **`window.bsafeToast(text, type)`**  
  Same as `setMsg`. Use either name.

- **`window.clearMsg()`**  
  No-op (toasts replace each other; call for compatibility only).

Examples:

```javascript
window.setMsg('Profile saved.', 'success');
window.setMsg('Something went wrong.', 'error');
window.bsafeToast('Verification code sent. Check your email.', 'info');
```

## Where it is used

- **Account**: Profile save, password change, MFA toggle, machine remove, license copy, account delete. No inline `#msg` div; toast only.
- **Store**: Purchase result, checkout errors, plans load error, contact/info hints. No inline `#msg`; failed plans load also shows toast.
- **Support**: Send result, validation errors. Toast only.
- **Login (MFA)**: After password is accepted and MFA is required, a success toast ("Check your email for the verification code.") is shown, then redirect to the MFA code page after 1.5s so the user sees the notification. Errors (e.g. could not send code) use the same generic message as signup and are logged server-side.
- **Signup / Reset password**: Code sent, errors, redirects. Signup keeps a local loading state in the form area ("Attempting to send email..."); success/error go to toast. Reset password: toast only, no inline `#msg`.
- **Nonprofit / Reseller signup**: Application submitted or errors via `setMsg` (toast). No inline `#msg`.
- **Alerts**: Mark read errors use global `setMsg` when available (toast).
- **Admin**: Session flash messages (e.g. "SMTP settings saved") shown as toast on load. License copy, CSRF/error helpers, test email result, release upload errors, and all Logs/Activity fail/clear messages use `bsafeToast` (with `alert` fallback if toast not loaded). No reliance on scrolling to see `#admin-msg`.
- **Analytics**: Errors/status use `bsafeToast` when available (admin uses same layout and toast).
- **app.js**: Does not override `setMsg`/`clearMsg`; layout toast is the single source. Admin form validation (password match, create-admin, reset-password) uses `window.setMsg` for errors when available.

## Markup and CSS

- **Container**: `#bsafe-toast-container` in `includes/layout.php` (portal) and shared layout for admin.
- **Styles**: `.bsafe-toast`, `.bsafe-toast-success`, `.bsafe-toast-error`, `.bsafe-toast-info`, `.bsafe-toast-warning` in `public/css/style.css`.

New pages that need to show feedback should call `window.setMsg(message, type)` and must not rely on an inline message div at the bottom of the page.
