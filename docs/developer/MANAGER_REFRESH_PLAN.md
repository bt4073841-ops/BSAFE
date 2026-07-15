# BSAFE Manager Complete Refresh Plan

A plan to modernize the BSAFE Manager dashboard so it matches the BSAFE design language (licensing site, GUI), adds full fleet management capabilities, and ensures solid WebSocket handling with consistent global error handling.

---

## 1. Current State Summary

### What Exists Today

| Area | Status | Notes |
|------|--------|-------|
| **Backend** | Single `main.cpp` (~6400+ lines) | C++ HTTPS server, Schannel TLS, WinHTTP-like HTTP handling, RFC 6455 WebSocket |
| **API endpoints** | Implemented | `/api/heartbeat`, `/api/commands/*`, `/api/agents`, `/api/reports`, `/api/groups`, `/api/updates/check|download`, `/api/activity`, `/api/machines/*`, `/api/fleet/probe`, `/auth/*` |
| **Fleet status sync** | Implemented | `POST /api/fleet/probe` (operator role) + debounced dashboard-open probe nudge every agent to push heartbeat/activity/last-run. WS agents get a `{type:"sync_status"}` frame; poll-only agents get a one-shot `sync_status:true` on their next heartbeat response. Reports are deduped by (machine, operation, plan, finished) so re-pushes replace instead of duplicate. |
| **WebSocket** | `/ws/agent` | Agent connect with X-Machine, X-Api-Key; heartbeat, command, ack, result, ping/pong |
| **Auth** | Basic | Session cookie, password hash (PBKDF2), roles (readonly, auditor, operator, user, admin, superadmin), scope (machines/groups) |
| **UI** | Embedded HTML/JS in C++ | Dashboard, Scheduled Jobs, Users, Machine detail, Login. Inline CSS different from licensing site |
| **Data** | JSON files on disk | Agents, reports, activities, commands, groups, users, join key |
| **Protocol** | Aligned | Matches HTTP_REMOTE_PROTOCOL, PROTOCOL_MESSAGING; same message semantics as licensing site where relevant |

### Gaps and Pain Points

1. **Visual inconsistency**: Manager uses `--bg:#101224`, `--surface:#161a2e`; licensing site uses `#0b0f19`, `#111827`, `#1f2937`, radial gradients, hero styling. GUI WPF has its own dark theme. No shared design system.
2. **Missing fleet features**: No bulk actions, no fleet-wide policy, no update rollout control, no alerting rules, no audit log UI, no backup retention policy view, no license compliance dashboard.
3. **Formatting/layout**: Cramped, inconsistent spacing, no responsive grid improvements, no sidebar nav like licensing admin.
4. **WebSocket robustness**: No reconnect logic on client (agent) side documented; server has ping/pong but no explicit close handling; no backpressure or message queue limits.
5. **Error handling**: Inconsistent. Some API routes return generic JSON errors; others leak details. No global error boundary or toast system like licensing site's `bsafe-toast-container`. JavaScript `reportUiError` only updates `refreshInfo`.
6. **Settings vs server config**: The dashboard has a **Settings** panel (licensing portal link, read-only overview, join guidance). **Server** options (bind address, port, API key, data directory, TLS certificate) remain **CLI-only** when starting `bsafe_manager.exe`.

---

## 2. Design Language and Layout

### Design System (Shared Across Manager, Licensing, GUI)

Adopt the licensing site as the canonical reference and extend it for the Manager:

| Token | Value | Usage |
|-------|-------|-------|
| `--bg` | `#0b0f19` | Page background |
| `--surface` | `#111827` | Cards, panels |
| `--surface2` | `#1f2937` | Headers, table headers |
| `--border` | `#1f2937` / `#374151` | Borders |
| `--text` | `#f9fafb` / `#e5e7eb` | Primary text |
| `--muted` | `#9ca3af` | Secondary text |
| `--accent` | `#3b82f6` / `#60a5fa` | Links, primary actions |
| `--success` | `#16a34a` | Success badges, OK status |
| `--warning` | `#f59e0b` | Warnings |
| `--error` | `#dc2626` | Failures, delete actions |
| `--font` | `'Segoe UI', system-ui, sans-serif` | Typography |

**Layout patterns**:
- Nav bar: same structure as licensing (brand left, nav links, user right)
- Cards: `background: var(--surface)`, `border: 1px solid var(--border)`, `border-radius: .75rem`
- Tables: `th` with `--surface2`, `td` with `--border` row dividers
- Forms: same input/button styling as licensing
- Toasts: reuse `bsafe-toast-container` pattern for success/error/info

**Manager-specific nav**:
- Dashboard | Agents | Reports | Commands | Groups | Settings | Audit (admin only) | Users (admin only)
- Breadcrumbs for drill-down (e.g. Dashboard > Agent MACHINE01)

---

## 3. Feature Set: Complete Fleet Management

### Phase 1: Core Refresh (MVP)

| Feature | Description |
|---------|-------------|
| Design alignment | Apply licensing-site CSS tokens, nav layout, card/table styles |
| Global error handling | Central `fetch` wrapper with 401→redirect, 403→toast, 5xx→retry toast; toast container for all success/error |
| Responsive layout | Sidebar collapse on small screens; grid breakpoints |
| Join-key display | Show join command + copy button prominently on Dashboard when no agents |

### Phase 2: Fleet Operations

| Feature | Description |
|---------|-------------|
| Bulk commands | Multi-select agents, run command (backup, status, license-refresh) on all selected |
| Bulk disconnect | Multi-select, disconnect with scope (machine vs plan) |
| Fleet filters | Filter by: online/offline, license state, group, OS, version, last backup |
| Fleet status view | Table: machine, plan, last backup, result, license, version, groups, actions |
| Export reports | CSV/JSON export of filtered reports |

### Phase 3: Policy and Compliance

| Feature | Description |
|---------|-------------|
| License compliance | Dashboard widget: licensed vs unlicensed, expired, grace-period counts; link to license server |
| Backup health | Per-machine SLA: expected backup frequency vs last backup age; red/amber/green |
| Retention policy view | Per plan: keepDays, last GC; fleet-wide retention summary |
| Alert rules | Configurable: "alert when machine offline > N hours", "alert on backup failure" (stored in Manager, future: webhook/email) |
| Update policy | Override: defer updates, force update, rollout percent; sync with licensing site concepts |

### Phase 4: Administration and Audit

| Feature | Description |
|---------|-------------|
| Settings panel | Web UI for: join key, API key visibility, licensing server override URL, data dir (read-only), update policy |
| Audit log UI | Table of `audit_events`: user, action, target, timestamp, details; filter by user/action/date |
| User management improvements | Bulk import, role templates, last-login display |
| Machine notes | Free-text notes per machine, visible in agent card and machine detail |

### Phase 5: Advanced

| Feature | Description |
|---------|-------------|
| Live activity stream | Dedicated view of real-time activity with filters |
| Command templates | Save command+args as template, run with one click |
| Dashboard widgets | Configurable: which cards, order; save layout per user |
| Dark/light theme toggle | Optional; default dark to match licensing site |

---

## 4. WebSocket Robustness

### Server-Side (bsafe_manager)

| Area | Current | Target |
|------|---------|--------|
| Frame limits | 1 MB per frame | Keep; add configurable max |
| Ping interval | 30s | Keep |
| Stale disconnect | 90s no pong | Keep; log disconnect reason |
| Close handling | Generic | Send close frame with code (1000 normal, 1008 policy) before TCP close |
| Backpressure | None | If `outbox` exceeds N messages, drop oldest or close with 1008 |
| Multiple machines | One WS per machine (X-Machine) | Keep; document that plan-level is same machine |
| Error logging | `runtime_log` | Add structured fields: machine, reason, duration |

### Client-Side (Agent / bsafe_service)

| Area | Current | Target |
|------|---------|--------|
| Reconnect | ? | Exponential backoff: 5s, 10s, 30s, 60s, max 5 min; reset on success |
| Fallback | HTTP heartbeat + poll | Keep; use when WS fails 3 times in a row |
| Message ordering | FIFO | Preserve; ack before result |
| Connection state | ? | Report in heartbeat: `ws_connected: true|false` for UI |

### Protocol Alignment

- Ensure WebSocket and HTTP fallback produce identical server-side state (heartbeats, commands, ack, result).
- Document that Manager never persists "WebSocket connected" as agent state; only `last_seen` from heartbeat.

---

## 5. Error Handling Strategy

### Global Approach

1. **Central API wrapper** (JavaScript):
   - `apiGet(path)`, `apiPost(path, body)`, `apiDelete(path)` return `{ ok, data, error, status }`
   - On 401: clear session, redirect to `/login`
   - On 403: show toast "Permission denied"
   - On 404: show toast "Not found" (or context-specific)
   - On 5xx: show toast "Server error, retrying..."; optional retry (1x after 2s)
   - On network error: show toast "Connection failed"
2. **Toast container**: Fixed top-center, same as licensing `bsafe-toast-container`; success (green), error (red), info (blue), warning (amber).
3. **Form validation**: Client-side before submit; server-side always validates and returns 400 with `{ error: "message", field?: "name" }`.
4. **Server-side**: Never return stack traces or internal paths to client. Log full detail server-side. Use consistent JSON shape: `{ status: "error", errorCode: "...", message: "..." }`.

### Existing Patterns to Align

- `json_error(400, "Bad Request", "message")` → keep
- `json_error(403, "Forbidden", "...")` → keep
- `json_error(404, "Not Found", "...")` → keep
- Ensure all catch blocks use `json_error` or equivalent, not raw exception text.

---

## 6. Security and Protocol Fit

### Authentication

- Keep session-based auth; session cookie HttpOnly, Secure when TLS.
- Add CSRF token for state-changing requests (POST, DELETE) if not already present.
- Role checks: `role_can_operate_agents`, `role_can_manage_groups`, etc. — keep and extend for new features.

### API Key (Agent Auth)

- Required for agent endpoints when `--api-key` set.
- WebSocket: `X-Api-Key` header; same validation.
- No change to protocol.

### Licensing Site Integration

- Manager does not call licensing site today (except in managed mode for update proxy). Keep that.
- Option: Manager can display "Licensing server: https://www.bsafesoft.com" and link to portal; no server-side call needed.
- Future: optional webhook from licensing site on license revoke to notify Manager (out of scope for refresh).

### Protocol Compatibility

- Agent heartbeat, command, ack, result formats stay as in PROTOCOL_MESSAGING and HTTP_REMOTE_PROTOCOL.
- New Manager API routes (e.g. bulk commands) can extend; agents do not need to change for Phase 1–2.

---

## 7. Implementation Approach

### Option A: Keep Embedded HTML, Refactor

- Extract HTML/CSS/JS into separate files in `bsafe_manager/static/` (or `bsafe-server-data/`).
- Serve via `load_static_file_prefer_datadir` like `dashboard.html`.
- Replace inline styles with shared `manager.css` that uses design tokens from licensing `style.css` (or a minimal copy).
- Pros: Minimal backend change. Cons: Still one monolith; harder to iterate on frontend.

### Option B: Split Frontend (Static Site)

- Build Manager UI as a small SPA (e.g. vanilla JS + shared CSS, or Vue/Preact) in `bsafe_manager/frontend/` (optional; current build embeds static assets).
- Compile to static HTML/JS/CSS; serve from Manager data dir.
- Manager C++ only serves API and static files.
- Pros: Clear separation; can share design system with licensing. Cons: Build step; more moving parts.

### Option C: Hybrid

- Use shared `manager.css` (tokens + components) and separate `manager.js` for app logic.
- HTML stays as template strings or single `dashboard.html` with all panels; JS fetches data and renders.
- Pros: Incremental; no new framework. Cons: Still large single-page JS.

**Recommendation**: Start with Option A or C: extract CSS to a file matching licensing tokens, extract JS to `manager.js`, keep HTML as one or few template files. Move to Option B if the team wants a full SPA later.

### File Layout (Example)

```
bsafe_manager/
  static/           # or bsafe-server-data/ served as static
    css/
      manager.css   # design tokens + Manager-specific
    js/
      manager.js    # dashboard app logic
      login.js      # login + forced password change (loaded by login.html; embedded in exe)
    login.html
    dashboard.html
  src/
    main.cpp        # HTTP/WS server, routes, no HTML strings
```

### Phased Rollout

1. **Phase 1** (2–3 weeks): Design tokens, global error handling, toast, nav layout, responsive grid.
2. **Phase 2** (2–3 weeks): Bulk actions, fleet filters, export.
3. **Phase 3** (2 weeks): License compliance, backup health, retention view.
4. **Phase 4** (1–2 weeks): Settings panel, audit log UI.
5. **Phase 5** (ongoing): Live stream, templates, dashboard config.

---

## 8. WebSocket Error Handling Checklist

- [ ] Server sends close frame (code + reason) before closing connection
- [ ] Server logs disconnect with machine, reason, uptime
- [ ] Server applies outbox size limit (e.g. 100 messages); drop or close on overflow
- [ ] Client (agent) implements reconnect with backoff
- [ ] Client reports `ws_connected` in heartbeat for UI
- [ ] HTTP fallback used when WS fails repeatedly
- [ ] Docs updated: PROTOCOL_MESSAGING, any Manager runbook

---

## 9. References

- `docs/developer/protocol/HTTP_REMOTE_PROTOCOL.html`
- `docs/developer/protocol/PROTOCOL_MESSAGING.html`
- `docs/developer/protocol/UPDATES_DESIGN.html`
- `licensing-php/public/css/style.css`
- `bsafe_manager/src/main.cpp` (current implementation)
- `bsafe_ui` (visual reference for desktop consistency)
