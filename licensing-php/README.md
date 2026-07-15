# BSAFE licensing portal (PHP)

Customer-facing site: store, account, downloads, and **in-app documentation** at `/docs`.

## Documentation

- **Portal help pages** are rendered from `pages/docs.php` (sections: Overview, Agent, Manager, Portal, Licensing, FAQ).
- **Full product and protocol documentation** ships in the main BSAFE repository under `docs/`. For snapshot lists, IPC line formats, and **source vs backup size** semantics, see:

  `docs/developer/bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html`

- **Developer guide** for this PHP app (API, env vars, go-live): `docs/developer/licensing-php/` in the BSAFE repo (`API_AND_FEATURES.md`, `PORTAL_DOCS_AND_PRODUCT_PARITY.md`, etc.).

## Quick run (development)

Copy `config.sample.php` to `config.php` and set `site_url` (https). `data_dir` defaults to `lic-data/`. Portal secrets (`auth_secret`, `admin_secret`, `secret_store_key`) are saved into site settings on first request. After the first page load, read `lic-data/initial_admin_credentials.txt` for the bootstrap admin password.
