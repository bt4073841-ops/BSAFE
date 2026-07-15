# Portal `/docs` and shipped product documentation

The PHP licensing portal serves **in-app documentation** at `/docs` (see `licensing-php/pages/docs.php`). That content is a **user-facing summary** for Agent, Manager, and portal workflows. It is maintained next to the PHP code so operators who only deploy the portal still get accurate guidance.

## Canonical technical references (BSAFE repository)

The **full** command line, IPC, and on-disk formats live under the main BSAFE repo `docs/` tree, not in the portal:

| Topic | Location in repo |
|--------|------------------|
| Snapshot list text lines (`ENTRY`, `DISK`, `VOL`), source vs backup size semantics | [`docs/developer/bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html`](../bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html) |
| Local service IPC verbs (`list_snapshots`, `list_disk_volumes`, `recover_self_probe`, …) | [`docs/developer/protocol/IPC_LOCAL_PROTOCOL.html`](../protocol/IPC_LOCAL_PROTOCOL.html) |
| Agent command reference (`list`, `list-disk-volumes`, …) | [`docs/user/DOCUMENTATION.html`](../../user/DOCUMENTATION.html) |
| BSAFE Flashback (Explorer previous versions) | [`docs/user/USER_FLASHBACK.html`](../../user/USER_FLASHBACK.html) · [`docs/developer/bsafe/FLASHBACK.html`](../bsafe/FLASHBACK.html) · portal `/docs/flashback` |
| Manager Recover UI | [`docs/user/USER_MANAGER_RECOVER_REMOTE.html`](../../user/USER_MANAGER_RECOVER_REMOTE.html) |

When product behavior changes (for example new snapshot table columns), update **both**:

1. Shipped HTML/Markdown under `docs/` (source of truth for integrators and MSI doc packages).
2. Portal strings in `licensing-php/pages/docs.php` so `/docs` stays aligned for customers who read help only on the website.

## Regenerating embedded Manager assets

The Manager executable can embed `bsafe_manager/static/` JavaScript. After editing `manager.js`, run `bsafe_manager/generate_embedded.ps1` before release builds so the binary matches the repo (see `docs/user/DOCUMENTATION_SERVER.html`).
