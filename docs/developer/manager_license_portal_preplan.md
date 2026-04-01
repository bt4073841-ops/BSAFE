# Pre-plan: Manager connection to BSAFE website (licenses & purchases)

This is a design checkpoint only, not a commitment to implementation order.

## Goals

- Let an on-prem or self-hosted **BSAFE Manager** obtain and refresh **licenses** without manual key juggling where possible.
- Optionally support **purchases** or **subscription upgrades** initiated from the manager UI (or deep-linked to the website).
- Keep **secrets** (API keys, payment tokens) off the browser where practical; prefer server-side exchange on the Manager process.

## Architectural options

### A. Manager as OAuth / SSO client (recommended direction)

1. Operator clicks **Connect account** or **Sign in to BSAFE** in Manager settings.
2. Browser opens the website authorization URL (or embedded web view later); user approves.
3. Website redirects to a **registered callback** on the Manager (e.g. `https://manager.example:8443/oauth/callback`) with an auth code.
4. Manager exchanges the code for **refresh + access tokens** (server-side), stores refresh token **encrypted at rest** in manager state.
5. Manager uses access token to call **website APIs**: list entitlements, download license blobs, open checkout session URLs.

**Pros:** Standard pattern, no long-lived passwords in the manager DB, revocable access.  
**Cons:** Requires HTTPS on the Manager callback endpoint, redirect URL allowlist on the website, token lifecycle handling.

### B. API key / organization token (simpler, weaker UX)

1. Admin copies an **org API token** from the website dashboard.
2. Pastes into Manager settings; Manager stores it encrypted and calls website APIs with `Authorization: Bearer …`.

**Pros:** Fast to ship, no redirect flow.  
**Cons:** Shared secret distribution, rotation story is manual unless you add key versioning on the website.

### C. Hybrid

- OAuth for interactive “my organization” flows.
- Optional API token for automation / air-gapped-style uploads (license file only, no live purchase).

## Purchase flow (sketch)

- **Hosted checkout:** Manager requests `checkout_session_url` from website API; UI opens URL in new tab; website notifies Manager via **webhook** (server-to-server) or user clicks **“I finished purchase”** and Manager **polls** entitlements. Webhook needs a stable public URL or outbound-only polling to avoid opening inbound firewall holes.
- **Invoice / PO:** Same as today (manual); website marks org entitled; Manager refreshes entitlements.

## License delivery to agents

- Unchanged high-level model: **agents** already talk to a license server or use files; Manager might:
  - **Relay** entitlements (if product allows Manager-mediated activation), or
  - **Download** license package from website and operator **applies** via existing `license_activate` / file paths (minimal change).
- Align with **recovery** paths (WinPE restore, `--recovery-mode` backup into an existing repo) so cloud outage does not brick operations; recovery workflows in the Manager do not depend on a separate recovery token file from the portal.

## Security notes

- All website calls from Manager over **TLS**; pin or use proper CA bundle.
- **Never** log raw tokens; store encrypted; rotate on reconnect.
- **CSRF** on Manager if it exposes OAuth callback GET handlers.
- **Scope** website tokens to least privilege: `entitlements:read`, `checkout:create`, not full account admin unless required.

## Work breakdown (when you implement)

1. Website: OAuth2/OIDC or PAT issuance, REST endpoints for entitlements + checkout session creation.
2. Manager (`main.cpp` / config): secure token storage, settings UI fields, background refresh job.
3. Dashboard: **Settings → BSAFE account** (or License tab subsection): connect, disconnect, status, “Open billing”.
4. Docs: operator runbook for firewall, callback URL, and token rotation.

## Open decisions

- Single global BSAFE cloud vs customer-specific website base URL (config: `license_portal_base_url`).
- Whether purchases are **in-app** or **browser-only** for PCI and maintenance reasons (browser-only is usually simpler).

## Phase 1 (implemented in Manager)

Read-only link to the public licensing site using `Authorization: Bearer …` with either:

1. **Recommended:** a **manager app ID** (`bsapp_…`) plus one-time **manager key** (`bsm_…`) from the portal (**My account → BSAFE Manager connection**). The secret is stored hashed; the app id is public and listed in the account UI. Up to 20 pairs per user.
2. **Legacy:** a short-lived **session JWT** from browser login (same as the website cookie token), or old manager keys with no `app_public_id` (bearer only, no `X-BSAFE-Manager-App-Id`).

Portal APIs: `GET /api/account/manager-tokens`, `POST /api/account/manager-tokens`, `DELETE /api/account/manager-tokens/<id>` (see licensing-php docs page). Manager API calls use `Authorization: Bearer <bsm_…>` and `X-BSAFE-Manager-App-Id: <bsapp_…>` when the key row has an app id.

- **Storage:** `<data-dir>/portal_account.json` with `portalBaseUrl`, `managerAppId`, and `managerKey` (or legacy `portalJwt` for the secret). Default effective base URL when empty: `https://www.bsafesoft.com`.
- **GET `/api/settings`** (operator+): includes `portalBaseUrl`, `managerAppId`, `portalJwtConfigured`, `portalJwtHint` (last four characters of the secret when configured).
- **POST `/api/settings`** (operator+, CSRF): body may include `portalBaseUrl`, `managerAppId`, `managerKey` (or legacy `portalJwt`), or `clearPortalJwt: true` to remove stored credentials. Rejects a body with no recognized keys.
- **GET `/api/licensing/portal-overview`** (operator+): server-side `GET {portalBaseUrl}/api/account/overview` with `Authorization: Bearer <credential>`; returns portal JSON on success or **502** on transport or non-200 HTTP status.
