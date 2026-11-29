# BSAFE security threat model

> **Status:** v1, published 2026-04-27 as audit residual W12.E.
> Owner: community maintainers of this repository.
> Next review: at every minor release, and on any change to the
> components in section 1.
>
> Audience: contributors and external researchers reporting through
> [SECURITY.md](../SECURITY.md).
>
> **Community note:** this public tree ships the standalone agent /
> recovery components only. Manager fleet product and any license
> portal / SaaS rows below are historical context from the original
> audit model; they are **not** present in this repository.

This document is the public, top-level threat model for BSAFE. It is
deliberately short. Component-specific deep dives (e.g. licensing
machine attestation, scheduler DST, recovery ISO persistence) live
under [`docs/developer/`](developer/) and are linked from the relevant
section.

The model uses STRIDE only as a checklist; the audit
([`AUDIT_2026_04.md`](AUDIT_2026_04.md)) is the canonical findings
register and weeks W1 through W12 in the git history are the
remediation log.

---

## 1. System under model

BSAFE is a Windows backup and recovery product with five binaries plus
two ISOs and one PHP licensing portal:

| Trust zone | Component | Binary | Privilege | Network |
|------------|-----------|--------|-----------|---------|
| **Endpoint, kernel-adjacent** | Agent service | `bsafe_service.exe` | `LocalSystem` | None inbound; outbound to manager + license API |
| **Endpoint, user** | Agent UI | `bsafe_ui.exe` | Interactive user | Loopback IPC only |
| **Endpoint, helper** | Agent CLI | `bsafe.exe` | Caller | Loopback IPC only |
| **Operator network** | Manager | `bsafe_manager.exe` | Local service / `LocalSystem` | HTTPS dashboard, WS to agents, HTTPS to license API |
| **Recovery boot** | Recovery WinPE | `bsafe.exe` (Recovery flavor) | `LocalSystem` (PE) | Local network if operator configures it |
| **Recovery boot** | Recovery Linux | `bsafe_recovery_linux` | `root` (live ISO) | Local network if operator configures it |
| **SaaS** | Licensing portal | `licensing-php/` | `www-data` | HTTPS public, Stripe webhooks |
| **SaaS** | Update channel | files served by `licensing-php/` | n/a | HTTPS to agents |

Trust zones, in order of trust:

1. The licensing portal's signing key (the "publisher root").
2. The licensing portal's database row that says "this license is real".
3. The manager's API key (a per-fleet shared secret).
4. The agent's pairing token (issued at install time, machine-bound).
5. The operator user account on the manager.
6. The local user on a managed endpoint.
7. The network in between.
8. Anything else (the internet, USB sticks, recovery media).

We trust 1 and 2 absolutely; if either is compromised the product is
done. Everything else is defended in depth.

---

## 2. Assets we are protecting

In rough order of "how loud the customer screams when this leaks":

| # | Asset | Where it lives | What an attacker gets |
|---|-------|----------------|-----------------------|
| A1 | **Customer backup contents** (file data, disk images) | Pack files in the configured destination (local, NAS, or SMB share) | Full read of every file the customer ever backed up. AES-256-GCM encryption is on by default per audit W5.4. |
| A2 | **Backup destination credentials** (NAS username/password, SMB creds, S3 keys) | Per-destination, in `bsafe_settings` registry hive (DPAPI-encrypted) | Pivot from one machine to the customer's storage tier. |
| A3 | **License key + machine ID binding** | Local: `bsafe_license` registry. Server: `licensing-php` DB | Free use of paid SKUs, plan upgrade abuse. |
| A4 | **Manager admin credentials** | `bsafe_manager` JSON store, hashed | Fleet-wide command execution. |
| A5 | **Manager API key** (operator → agent) | `bsafe_manager` JSON store, in clear (it IS the secret) | Mint agent tokens, push commands, push updates. |
| A6 | **Agent pairing token** | `bsafe_service` registry | Impersonate a specific agent to the manager. |
| A7 | **Update channel signing artifacts** | Release workflow secrets (`SIGNING_CERTIFICATE_*`) | Push a malicious update to every agent. |
| A8 | **Stripe webhook secret + Stripe API key** | `licensing-php/config/secrets.php` | Issue licenses without payment, see customer payment metadata. |

---

## 3. Adversaries we model

| ID | Adversary | Capability | What we do about it |
|----|-----------|------------|---------------------|
| T1 | **Internet-only attacker** | Knows our DNS, can hit any internet-facing endpoint. | Manager refuses `--no-tls` outside loopback (W1). License portal is TLS-only (host config). Webhook signatures verified (W2). |
| T2 | **Operator-key holder, malicious or compromised** | Has the manager API key (e.g. an MSP rogue tech). | Pairing secret on first agent enrol (W2.8). API key is masked in `/api/manager/config` to other operators (W6). |
| T3 | **Local low-priv user on a managed endpoint** | Can run code as a normal user. | Pipe DACL is Administrators + service SID (W1.3). Trust check uses impersonation + token group, not exe path (W1.3). Settings on disk are DPAPI-machine-scoped. |
| T4 | **Local admin on a managed endpoint** | Already won. | We do not defend against this; the threat we mitigate is "admin makes a mistake", not "admin is hostile". Restore-time DHR is loud about 0 drivers injected (W11.3). |
| T5 | **Backup destination operator** | Owns the NAS / S3 bucket / SMB share that holds the packs. | A1 is encrypted by default with a customer-held key (W5.4). The destination operator sees pack files, not file names or contents. |
| T6 | **Update channel attacker** | Replaces a payload during update fetch. | TLS to update host. Authenticode verification on every update (default, W3). SHA-256 of payload checked against the manifest. |
| T7 | **Researcher / pentester** | Authorised. | Disclosure policy in [SECURITY.md](../SECURITY.md). Triage SLA published. |
| T8 | **Recovery USB attacker** | Hands the customer a malicious USB stick. | Recovery ISO is read-only and stateless by default (W10.3). Operator must explicitly opt in to a persistence partition. |
| T9 | **Stripe attacker** | Can signed-replay a webhook. | Idempotency by event ID, replay window enforced, idempotency exception path now fails 500 so Stripe retries (W2). |

---

## 4. STRIDE walk

For each STRIDE category, the table lists the most material threats and
where they are mitigated.

### Spoofing

- **License portal pretending to be the agent's user** -> machine-bound
  license install, see
  [`docs/developer/licensing-php/MACHINE_ID_THREAT_MODEL.md`](developer/licensing-php/MACHINE_ID_THREAT_MODEL.md).
- **Operator pretending to be an agent** -> pairing secret on first
  enrolment (W2.8). Without the pairing secret the manager refuses to
  mint agent tokens.
- **Random WS connection pretending to be the manager** -> agent
  pre-shared API key + TLS pinning option.

### Tampering

- **Pack-file tampering on a NAS** -> AES-GCM authenticated encryption
  per chunk (W5.4); HMAC trailer per pack; index CRC and full-pack
  SHA-256 trailer; verify-on-restore.
- **Manifest tampering** -> two-phase commit with `FlushFileBuffers`
  and `MOVEFILE_WRITE_THROUGH` rename (W5.1, W11.1). Manifest rename
  cannot complete until pack and index are durable.
- **Update payload tampering** -> Authenticode + SHA-256 (W3); release
  workflow signs every shippable PE/MSI before publishing.
- **Stripe webhook tampering** -> signature + replay window (W2).

### Repudiation

- **Operator action without audit** -> manager pushes activity events
  to the agent's local log + the license portal's audit table (W9
  audit visibility).
- **License-bypass without trace** -> license issuance and refresh both
  log to the licensing-portal audit table; failed refresh emits a
  visible WARN in the agent UI (W2.7 trial CTA).

### Information disclosure

- **Backup contents on destination** -> default-on encryption (W5.4).
- **Sensitive fields in IPC payloads** -> redacted in WPF UI logs and
  in service logs (W1, W6).
- **`apiKey` leaked through `/api/manager/config`** -> masked in
  responses (W6).
- **`initial_admin_credentials.txt`** -> deleted, replaced by one-time
  bootstrap token printed once on first install (W1).
- **Trial / paid license keys** -> stored DPAPI-machine; UI redacts on
  screen.

### Denial of service

- **Pipe flood** -> response-size cap (`MaxResponseBytes` 2 MiB) +
  per-connection IO timeout. Fixed-window scan in
  `ReadUntilMessageEndAsync` is O(n) since W6.8.
- **Manager flood** -> rate-limit per IP on dashboard auth.
- **License-server outage** -> agents have a configurable offline
  grace period; trial enforcement stays on the agent so a portal
  outage does not turn into an "everyone's free" event.

### Elevation of privilege

- **Local user -> SYSTEM via IPC** -> pipe DACL Admins + service SID
  (W1.3); impersonation + token-group check (W1.3); IPC verb
  allowlist enforced by both manager and agent and tested for drift
  (W6.4, W10.2).
- **Operator -> agent SYSTEM** -> manager relay only forwards verbs in
  the shared allowlist (`bsafe_service_common/ipc_verbs.h`).
  Privileged verbs (`shutdown_service`, `run_cli`,
  `update_apply` etc.) are local-pipe only and the drift test forces
  this to stay true (W10.2).
- **Recovery ISO write to wrong disk** -> NVMe parent-disk guard in
  `write-usb.sh` (W4); two-stage confirm prompts in the recovery web
  UI.

---

## 5. Cryptographic primitives we rely on

| Use | Primitive | Notes |
|-----|-----------|-------|
| Pack content encryption | AES-256-GCM | Random 96-bit IV per chunk, GCM tag verified on decrypt. |
| Pack integrity (whole pack) | SHA-256 | Trailer; verified in `verify --quick` sample and `verify` full mode. |
| Index integrity | CRC-32 per record + SHA-256 of the index file | The CRC catches torn writes; the SHA-256 detects tampering after a clean shutdown. |
| Password-based key derivation | PBKDF2-HMAC-SHA256, 600k iters | Configurable via `bsafe_crypto`. Argon2id is on the backlog (audit "next quarter"). |
| Local secret storage (Windows) | DPAPI-machine | For `bsafe_settings` and `bsafe_license`. |
| Manager session tokens | HS256 JWT, key in manager state | Rotated per-process; revocation table for explicit logouts. |
| Update channel | RSA Authenticode (cert in release-signing Environment) + SHA-256 of payload | Both checks must pass; "manifest match only" is rejected by default in Release. |
| TLS | OS-provided (Schannel on Windows) | Loopback fallback only with `--no-tls` (refused outside loopback since W1). |

We do not roll our own crypto. Block-cipher constructions live in
`bsafe_crypto.cpp` and call into the OS providers (BCrypt /
CryptographyAPI:NextGen). The PHP side uses libsodium for password
hashing.

---

## 6. Known residual risks

These are documented because security teams will ask, and because
hiding them is worse than naming them.

1. **Authenticode signing requires manual cert provisioning.** The
   release workflow scaffolding is wired (W3, W12.C) but a signing
   cert is not yet attached to the `release-signing` Environment. Until
   it is, public releases are unsigned and we say so loudly in the
   release notes.
2. **No SOC2 / ISO 27001 yet.** This is on the commercial roadmap, not
   the engineering one. We will not pretend otherwise in RFPs.
3. **`machineId` on the licensing portal is client-supplied.** The
   threat model and mitigations are in
   [`docs/developer/licensing-php/MACHINE_ID_THREAT_MODEL.md`](developer/licensing-php/MACHINE_ID_THREAT_MODEL.md).
   Stronger device attestation (TPM-backed) is planned for the
   "enterprise" plan.
4. **Linux recovery ISO is stateless by design.** Wi-Fi credentials
   and notes vanish on reboot; rationale and manual persistence
   procedure are in
   [`docs/developer/bsafe/RECOVERY_LINUX_PERSISTENCE.md`](developer/bsafe/RECOVERY_LINUX_PERSISTENCE.md).
5. **No formal SLA for the licensing API.** Customers depend on the
   portal for refresh; an outage triggers refresh failures (which the
   agent now warns the user about, W2.7). We commit to status-page
   transparency but not to a contractual uptime number until the SaaS
   tier ships.

If a security team finds a residual risk that is not on this list and
materially changes the picture, please report it through
[SECURITY.md](../SECURITY.md) and we will treat it as a finding.

---

## 7. Cross-references

- [Audit 2026-04](AUDIT_2026_04.md) (canonical findings + remediation register)
- [Disclosure policy](../SECURITY.md)
- [Machine-ID threat model](developer/licensing-php/MACHINE_ID_THREAT_MODEL.md)
- [Linux recovery persistence rationale](developer/bsafe/RECOVERY_LINUX_PERSISTENCE.md)
- [Release readiness checklist](developer/RELEASE_READINESS.md)
