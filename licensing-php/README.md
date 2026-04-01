# BSAFE licensing portal (PHP)

Customer-facing site: store, account, downloads, and **in-app documentation** at `/docs`.

## Documentation

- **Portal help pages** are rendered from `pages/docs.php` (sections: Overview, Agent, Manager, Portal, Licensing, FAQ).
- **Full product and protocol documentation** ships in the main BSAFE repository under `docs/`. For snapshot lists, IPC line formats, and **source vs backup size** semantics, see:

  `docs/developer/bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html`

- **Developer guide** for this PHP app (API, env vars, go-live): `docs/developer/licensing-php/` in the BSAFE repo (`API_AND_FEATURES.md`, `PORTAL_DOCS_AND_PRODUCT_PARITY.md`, etc.).

## Quick run (development)

Copy `config.sample.php` to `config.php`, set secrets and data paths, point a vhost or `php -S` at `public/` or project root per your layout. See `docs/developer/licensing-php/GO_LIVE_CHECKLIST.md` for production.
