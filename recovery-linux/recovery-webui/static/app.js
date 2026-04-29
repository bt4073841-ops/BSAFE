/* global fetch */

const API = "/api/v1/run";

const tabs = [
  { id: "recover", label: "Recover" },
  { id: "commandline", label: "Command line" },
  { id: "diagnostics", label: "Diagnostics" },
  { id: "network", label: "Network" },
  { id: "logs", label: "Logs" },
  { id: "about", label: "About" },
];

/** @type {"browse"|"image"|"baremetal"|null} */
let recoverFlowKind = null;

/** @type {ReturnType<typeof setInterval> | null} */
let networkWifiPoll = null;

/**
 * @typedef {{ ssid: string, secure: boolean, controller: AbortController, stepTimer: ReturnType<typeof setInterval> | null }} WifiConnectInflight
 * @type {WifiConnectInflight | null}
 */
let netWifiInflight = null;

let netWifiPendingSsid = "";
let netWifiPendingSecure = false;
/** @type {{ station?: string|null, connected_ssid?: string|null, ip_addresses?: string[] } | null} */
let netWifiLastSnapshot = null;

/** Wizard manifest state: "latest" or "manifest" */
let wizardManifestMode = "latest";
/** Wizard manifest value (filename when mode is "manifest") */
let wizardManifestValue = "";

function recoveryShowHome() {
  recoverFlowKind = null;
  wizardManifestMode = "latest";
  wizardManifestValue = "";
  const home = el("recover-view-home");
  const work = el("recover-view-work");
  if (home) home.classList.remove("hidden");
  if (work) work.classList.add("hidden");
  el("recover-step-1")?.classList.remove("hidden");
  el("recover-step-2")?.classList.add("hidden");
  el("recover-s1-foot")?.classList.add("hidden");
  const crumb = el("recoverCrumb");
  if (crumb) crumb.innerHTML = '<span class="bc-current">Recover</span>';
}

/** @param {"browse"|"image"|"baremetal"} kind */
function recoveryShowWork(kind) {
  if (kind !== "browse" && kind !== "image" && kind !== "baremetal") return;
  recoverFlowKind = kind;
  wizardManifestMode = "latest";
  wizardManifestValue = "";
  const home = el("recover-view-home");
  const work = el("recover-view-work");
  if (home) home.classList.add("hidden");
  if (work) work.classList.remove("hidden");
  el("recover-step-1")?.classList.remove("hidden");
  el("recover-step-2")?.classList.add("hidden");
  const flowLabel =
    kind === "baremetal" ? "Bare metal recovery" : kind === "image" ? "Restore to image" : "Browse files";
  const s1Title = el("recover-s1-title");
  if (s1Title) s1Title.textContent = flowLabel;
  const crumb = el("recoverCrumb");
  if (crumb) {
    crumb.innerHTML =
      `<button type="button" class="bc-link" id="recover-crumb-home">Recover</button>` +
      `<span class="bc-sep">&gt;</span><span class="bc-current">${escapeHtml(flowLabel)}</span>`;
    el("recover-crumb-home")?.addEventListener("click", recoveryShowHome);
  }
}

/** Advance from step 1 to step 2: show the right action form and auto-load snapshots. */
async function recoverWizGoToStep2() {
  const repo = el("recover-backup-path")?.value.trim() || "";
  if (!repo) {
    showMessage({
      kind: "warn",
      title: "Backup path needed",
      body: '<p style="margin:0">Enter or browse for a backup path before continuing.</p>',
    });
    return;
  }
  el("recover-step-1")?.classList.add("hidden");
  el("recover-step-2")?.classList.remove("hidden");

  // Show the backup path in step-2 header bar.
  const pathDisplay = el("recover-s2-path");
  if (pathDisplay) pathDisplay.textContent = repo;

  // Show the right action form and configure for the flow.
  el("recover-s2-browse-form")?.classList.toggle("hidden", recoverFlowKind !== "browse");
  el("recover-s2-restore-form")?.classList.toggle("hidden", recoverFlowKind === "browse");
  const restoreTitle = el("recover-restore-form-title");
  if (restoreTitle)
    restoreTitle.textContent = recoverFlowKind === "baremetal" ? "Bare metal restore" : "Restore to image";
  el("recover-baremetal-callout")?.classList.toggle("hidden", recoverFlowKind !== "baremetal");
  el("restore-danger-zone")?.classList.toggle("hidden", recoverFlowKind !== "baremetal");
  const diskPickerSection = el("restore-disk-picker-section");
  if (diskPickerSection) {
    diskPickerSection.classList.toggle("hidden", recoverFlowKind !== "baremetal");
    if (recoverFlowKind === "baremetal") void loadRestoreDiskPicker();
  }
  // Update the output field label and placeholder to match the current flow.
  const outLabel = document.querySelector('label[for="restore-out"]');
  const outInput = el("restore-out");
  if (outLabel) outLabel.textContent = recoverFlowKind === "baremetal" ? "Target disk (auto-filled above)" : "Output file path";
  if (outInput) outInput.placeholder = recoverFlowKind === "baremetal" ? "/dev/sda" : "/mnt/backup/restored.img";
  // Clear stale values from any previous use of this form.
  if (outInput) outInput.value = "";
  const pwInp = el("restore-pw");
  if (pwInp) pwInp.value = "";
  const cbErase = el("restore-erase");
  if (cbErase) cbErase.checked = false;
  const cbConfirm = el("restore-erase-confirm");
  if (cbConfirm) cbConfirm.checked = false;

  // Sync wizard manifest checkbox.
  const useLatestCb = el("recover-use-latest");
  if (useLatestCb) useLatestCb.checked = wizardManifestMode === "latest";
  el("recover-manifest-row")?.classList.toggle("hidden", wizardManifestMode === "latest");

  // Update breadcrumb.
  const flowLabel =
    recoverFlowKind === "baremetal" ? "Bare metal recovery" : recoverFlowKind === "image" ? "Restore to image" : "Browse files";
  const crumb = el("recoverCrumb");
  if (crumb) {
    crumb.innerHTML =
      `<button type="button" class="bc-link" id="recover-crumb-home">Recover</button>` +
      `<span class="bc-sep">&gt;</span>` +
      `<button type="button" class="bc-link" id="recover-crumb-flow">${escapeHtml(flowLabel)}</button>` +
      `<span class="bc-sep">&gt;</span><span class="bc-current">Snapshot</span>`;
    el("recover-crumb-home")?.addEventListener("click", recoveryShowHome);
    el("recover-crumb-flow")?.addEventListener("click", () => {
      el("recover-step-2")?.classList.add("hidden");
      el("recover-step-1")?.classList.remove("hidden");
      const s1Title = el("recover-s1-title");
      if (s1Title) s1Title.textContent = flowLabel;
    });
  }

  await loadSnapshotList(repo);
}

/** Auto-run `list --repo <repo>` and render the output as clickable snapshot rows. */
async function loadSnapshotList(repo) {
  const outEl = el("recover-snap-output");
  if (!outEl) return;
  outEl.innerHTML = '<p style="margin:0;color:var(--muted)">Loading snapshots&#8230;</p>';
  try {
    const j = await postRun({ op: "list", params: { repo } });
    const text = ((j.stdout || "") + (j.stderr || "")).trim();
    if (!j.ok) {
      const errMsg = j.error || j.stderr || j.stdout || "List failed";
      outEl.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(errMsg)}</p>`;
      return;
    }
    if (!text) {
      outEl.innerHTML = '<p style="margin:0;color:var(--muted)">No snapshots found in this repository.</p>';
      return;
    }
    const snaps = parseSnapshotListText(text);
    outEl.innerHTML = "";
    if (snaps.length > 0) {
      outEl.appendChild(renderSnapshotRows(snaps));
    } else {
      // Fallback: show raw text if parsing found no structured rows.
      const pre = document.createElement("pre");
      pre.className = "mono-block mono-block--scaled";
      pre.style.fontSize = "0.82rem";
      pre.textContent = text;
      outEl.appendChild(pre);
    }
  } catch (e) {
    outEl.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(String(e && e.message ? e.message : e))}</p>`;
  }
}

/**
 * Parse `bsafe-recovery list` stdout into structured snapshot objects.
 * Expected columns: ts  machine  volume  mode  fs  source_size  backup_stored  file
 */
function parseSnapshotListText(text) {
  // CLI outputs TSV when stdout is not a TTY (subprocess always):
  //   ts<TAB>machine<TAB>volume<TAB>mode<TAB>fs<TAB>source_size<TAB>backup_stored<TAB>file
  const results = [];
  for (const line of text.split("\n")) {
    const t = line.replace(/\r$/, "");
    if (!t.trim()) continue;
    // Skip section headers and the column-name row.
    if (/^(MANIFESTS?$|DISK MANIFESTS?$|ts\t|#)/.test(t)) continue;
    // Split on TAB (the actual TSV separator).
    const parts = t.split("\t");
    if (parts.length < 3) continue;
    const file = parts[parts.length - 1].trim();
    // Only manifest files are valid.
    if (!/\.(bsm|bdm)$/i.test(file)) continue;
    const ts = parts[0] || "";
    const machine = parts[1] || "";
    const volume = parts[2] || "";
    const mode = parts[3] || "";
    const fs = parts[4] || "";
    const sourceSizeRaw = parseInt(parts[5] || "0", 10) || 0;
    results.push({ ts, machine, volume, mode, fs, sourceSizeRaw, file });
  }
  return results;
}

/** Format a raw byte count as a human-readable string. */
function formatSnapshotBytes(n) {
  if (!n || n <= 0) return "";
  if (n >= 1e12) return (n / 1e12).toFixed(1) + " TB";
  if (n >= 1e9)  return (n / 1e9).toFixed(1)  + " GB";
  if (n >= 1e6)  return (n / 1e6).toFixed(1)  + " MB";
  return (n / 1024).toFixed(0) + " KB";
}

/** Format a ts string into "YYYY-MM-DD  HH:MM".
 *  Handles both the dash-time form ("2026-04-09T08-01Z"),
 *  full ISO form ("2026-04-09T08:01:00Z"), and the pretty-printed
 *  form from the CLI ("2026-04-09 08:01:00"). */
function formatSnapshotTs(ts) {
  if (!ts || ts === "-") return ts;
  // Dash-time: 2026-04-09T08-01Z or 2026-04-09T08-01-00Z
  const md = ts.match(/^(\d{4}-\d{2}-\d{2})T(\d{2})-(\d{2})(?:-\d{2})?Z?$/);
  if (md) return md[1] + "  " + md[2] + ":" + md[3];
  // Full ISO: 2026-04-09T08:01:00Z or 2026-04-09T08:01Z
  const mi = ts.match(/^(\d{4}-\d{2}-\d{2})T(\d{2}):(\d{2})(?::\d{2})?Z?$/);
  if (mi) return mi[1] + "  " + mi[2] + ":" + mi[3];
  // Pretty CLI format: "2026-04-09 08:01:00"
  const mp = ts.match(/^(\d{4}-\d{2}-\d{2})\s+(\d{2}):(\d{2})/);
  if (mp) return mp[1] + "  " + mp[2] + ":" + mp[3];
  return ts;
}

/** Build the clickable snapshot row list. */
function renderSnapshotRows(snaps) {
  const list = document.createElement("div");
  list.className = "snap-list";
  for (const s of snaps) {
    const row = document.createElement("button");
    row.type = "button";
    row.className = "snap-row";
    // Shorten volume: strip leading underscores, replace _ with space for display.
    const volDisplay = s.volume.replace(/^_+/, "").replace(/_/g, " ").slice(0, 30) || s.volume;
    const size = formatSnapshotBytes(s.sourceSizeRaw);
    const tsDisplay = formatSnapshotTs(s.ts);
    row.innerHTML =
      `<span class="snap-row__ts">${escapeHtml(tsDisplay)}</span>` +
      `<span class="snap-row__machine">${escapeHtml(s.machine)}</span>` +
      `<span class="snap-row__fs">${escapeHtml(s.fs)}</span>` +
      (size ? `<span class="snap-row__size">${escapeHtml(size)}</span>` : "") +
      `<span class="snap-row__file" title="${escapeHtml(s.file)}">${escapeHtml(s.file)}</span>`;
    row.addEventListener("click", () => {
      // Select: uncheck "Use latest", fill manifest input.
      const cb = el("recover-use-latest");
      const inp = el("recover-manifest-val");
      const manifestRow = el("recover-manifest-row");
      if (cb) { cb.checked = false; wizardManifestMode = "manifest"; }
      if (inp) { inp.value = s.file; wizardManifestValue = s.file; }
      if (manifestRow) manifestRow.classList.remove("hidden");
      // Highlight selected row, clear others.
      list.querySelectorAll(".snap-row").forEach((r) => r.classList.remove("snap-row--selected"));
      row.classList.add("snap-row--selected");
      // For browse flow: immediately open the snapshot root directory.
      if (recoverFlowKind === "browse") {
        void autoBrowseSnapshot(s.file);
      }
    });
    list.appendChild(row);
  }
  return list;
}

/**
 * For the browse flow: immediately list the root directory of the selected
 * snapshot so the user sees the file tree straight away (same as WinPE).
 * Output goes into the inline #recover-browse-output area.
 */
async function autoBrowseSnapshot(manifestFile) {
  const outEl = el("recover-browse-output");
  if (!outEl) return;
  outEl.innerHTML = '<p style="margin:0;color:var(--muted)">Opening snapshot&#8230;</p>';
  // Ensure browse-path is empty (we want the root).
  const pathInp = el("browse-path");
  if (pathInp) pathInp.value = "";
  const repo = el("browse-repo")?.value.trim() || "";
  if (!repo) {
    outEl.innerHTML = '<p style="margin:0;color:var(--muted)">Set a backup path first.</p>';
    return;
  }
  const browseParams = { repo, manifest: manifestFile };
  try {
    const j = await postRun({ op: "browse_list_dir", params: browseParams });
    outEl.innerHTML = "";
    if (j.ok) {
      outEl.appendChild(renderBrowseListDirResult(j.stdout, browseParams));
    } else {
      const msg = j.error || j.stderr || j.stdout || "Browse failed";
      outEl.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(msg)}</p>`;
    }
  } catch (e) {
    outEl.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(String(e && e.message ? e.message : e))}</p>`;
  }
}

/**
 * Load the list of physical disks from /api/v1/system/drives and render them
 * as clickable rows inside #restore-disk-picker (bare metal flow only).
 * Selecting a row populates restore-out and pre-ticks restore-erase.
 */
async function loadRestoreDiskPicker() {
  const pickerEl = el("restore-disk-picker");
  if (!pickerEl) return;
  pickerEl.innerHTML = '<p style="margin:0;color:var(--muted)">Loading disks&#8230;</p>';
  try {
    const r = await fetch("/api/v1/system/drives");
    const j = await r.json().catch(() => ({}));
    const tree = j.lsblk && j.lsblk.blockdevices;
    if (!tree || !Array.isArray(tree)) {
      pickerEl.innerHTML = '<p style="margin:0;color:var(--muted)">Could not read disk list.</p>';
      return;
    }
    const disks = tree.filter((n) => (n.type || "").toLowerCase() === "disk");
    if (disks.length === 0) {
      pickerEl.innerHTML = '<p style="margin:0;color:var(--muted)">No physical disks found.</p>';
      return;
    }

    // Recursively collect all non-swap mountpoints under a node subtree.
    function collectMounts(nodes) {
      const mps = [];
      for (const n of nodes || []) {
        const raw = Array.isArray(n.mountpoints) ? n.mountpoints : (n.mountpoint ? [n.mountpoint] : []);
        for (const m of raw) { if (m && m !== "[SWAP]") mps.push(m); }
        const child = collectMounts(n.children);
        for (const m of child) mps.push(m);
      }
      return mps;
    }

    const list = document.createElement("div");
    list.className = "disk-picker__list";

    for (const disk of disks) {
      // lsblk without -p gives short names like "sda"; ensure full /dev/ path.
      const rawName = disk.name || disk.path || "";
      if (!rawName) continue;
      const devPath = rawName.startsWith("/") ? rawName : "/dev/" + rawName;
      const mountedParts = collectMounts(disk.children);
      const isBoot = mountedParts.some((m) => m === "/" || m.startsWith("/boot"));
      const model = (disk.model || "").trim();
      const size = disk.size || "";

      const row = document.createElement("button");
      row.type = "button";
      row.className = "disk-picker__row";
      if (isBoot) row.classList.add("disk-picker__row--boot");
      row.dataset.dev = devPath;
      row.innerHTML =
        `<span class="disk-picker__icon" aria-hidden="true">${isBoot ? "&#9888;&#65039;" : "&#128189;"}</span>` +
        `<span class="disk-picker__info">` +
          `<span class="disk-picker__dev">${escapeHtml(devPath)}</span>` +
          (model ? `<span class="disk-picker__model">${escapeHtml(model)}</span>` : "") +
          (isBoot ? `<span class="disk-picker__warn">Boot disk &mdash; selecting this will erase the running system</span>` : "") +
        `</span>` +
        `<span class="disk-picker__size">${escapeHtml(size)}</span>`;

      row.addEventListener("click", () => {
        list.querySelectorAll(".disk-picker__row").forEach((r2) => r2.classList.remove("disk-picker__row--selected"));
        row.classList.add("disk-picker__row--selected");
        const outInp = el("restore-out");
        if (outInp) outInp.value = devPath;
        // Pre-tick the "whole disk" checkbox; user still must tick "I understand" manually.
        const cbErase = el("restore-erase");
        if (cbErase) cbErase.checked = true;
        // Scroll the confirm checkbox into view so the user sees what they need to tick.
        el("restore-erase-confirm")?.scrollIntoView({ behavior: "smooth", block: "nearest" });
      });
      list.appendChild(row);
    }

    pickerEl.innerHTML = "";
    pickerEl.appendChild(list);
  } catch (e) {
    pickerEl.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(String(e && e.message ? e.message : e))}</p>`;
  }
}

/** @type {{ mountToLetter: Record<string,string>, letters: Record<string,string>, loaded: boolean }} */
const drives = {
  mountToLetter: {},
  letters: {},
  loaded: false,
};

function el(id) {
  return document.getElementById(id);
}

/** Strip localhost recovery URLs so result bodies never look like a browser page. */
function scrubRecoveryConsoleUrls(text) {
  if (text == null || text === "") return text;
  return String(text).replace(/https?:\/\/127\.0\.0\.1:8765\b\/?/gi, "");
}

/** Build monospace detail text for collapsed "Technical details" (result cards + message dialog). */
function buildCliDetailsText(parts) {
  if (!parts) return "";
  const lines = [];
  if (parts.argv && parts.argv.length) {
    lines.push("$ " + parts.argv.join(" "));
  }
  if (parts.stdout) {
    if (lines.length) lines.push("");
    lines.push(scrubRecoveryConsoleUrls(parts.stdout).trimEnd());
  }
  if (parts.stderr) {
    if (lines.length) lines.push("");
    lines.push("stderr:");
    lines.push(scrubRecoveryConsoleUrls(parts.stderr).trimEnd());
  }
  if (parts.error) {
    if (lines.length) lines.push("");
    lines.push("error: " + scrubRecoveryConsoleUrls(String(parts.error)));
  }
  if (parts.extra) {
    if (lines.length) lines.push("");
    lines.push(parts.extra);
  }
  return lines.join("\n").trim();
}

/* =====================================================================
 * Results engine: small helper that draws inline result cards under each
 * panel instead of dumping CLI output into the old terminal footer.
 * ===================================================================== */

const RESULT_PANEL_BY_TAB = {
  recover: "recover-results",
  diagnostics: "diagnostics-results",
  network: "network-results",
  logs: "logs-results",
  about: "about-results",
};

const STATUS_BADGE_LABELS = {
  running: "Running",
  ok: "Done",
  warn: "Warning",
  error: "Failed",
  info: "Info",
};

/** @type {Map<string, HTMLElement>} key → result card element */
const resultCards = new Map();

function resultPanel(panelKey) {
  const id = RESULT_PANEL_BY_TAB[panelKey] || panelKey;
  return el(id);
}

function statusBadge(kind, labelOverride) {
  const safeKind = ["running", "ok", "warn", "error", "info"].includes(kind) ? kind : "info";
  const label = labelOverride || STATUS_BADGE_LABELS[safeKind] || safeKind;
  const span = document.createElement("span");
  span.className = `status-badge status-badge--${safeKind}`;
  span.innerHTML = `<span class="status-badge__dot" aria-hidden="true"></span><span>${escapeHtml(label)}</span>`;
  return span;
}

function formatDurationSeconds(s) {
  if (!Number.isFinite(s) || s < 0) return "";
  if (s < 1) return `${Math.round(s * 1000)} ms`;
  if (s < 60) return `${s.toFixed(1)} s`;
  const m = Math.floor(s / 60);
  const r = Math.round(s - m * 60);
  return r ? `${m}m ${r}s` : `${m}m`;
}

/**
 * Create or reuse a result card under the given panel.
 *
 * @param {string} panelKey  panel identifier (recover/diagnostics/...)
 * @param {string} title     visible card title
 * @param {object} [opts]
 * @param {string} [opts.key] re-use an existing card with this key (so repeated
 *                            list/verify clicks update the same card instead of
 *                            stacking infinitely).
 * @returns {{ root: HTMLElement, setStatus(kind:string,label?:string):void,
 *             setBody(content:Node|string|null):void,
 *             setDetails(parts:{argv?:string[]|null,stdout?:string|null,stderr?:string|null,error?:string|null,extra?:string|null}|null):void,
 *             dismiss():void, finish(elapsedSeconds:number):void }}
 */
function createResultCard(panelKey, title, opts) {
  const panel = resultPanel(panelKey);
  if (!panel) {
    return {
      root: null,
      setStatus() {},
      setBody() {},
      setDetails() {},
      dismiss() {},
      finish() {},
    };
  }

  const key = opts && opts.key;
  let root = key ? resultCards.get(`${panelKey}/${key}`) : null;
  if (!root || !root.isConnected) {
    root = document.createElement("article");
    root.className = "result-card";
    root.innerHTML = `
      <header class="result-card__head">
        <h3 class="result-card__title"></h3>
        <span class="result-card__status"></span>
        <span class="result-card__meta"></span>
        <button type="button" class="btn ghost small result-card__close" aria-label="Dismiss">Dismiss</button>
      </header>
      <div class="result-card__body"></div>
      <details class="result-card__details hidden">
        <summary>Show CLI details</summary>
        <pre></pre>
      </details>
    `;
    panel.appendChild(root);
    if (key) resultCards.set(`${panelKey}/${key}`, root);
    root.querySelector(".result-card__close").addEventListener("click", () => {
      if (key) resultCards.delete(`${panelKey}/${key}`);
      root.remove();
    });
  } else {
    panel.appendChild(root);
    const det = root.querySelector(".result-card__details");
    if (det) {
      det.classList.add("hidden");
      const pre = det.querySelector("pre");
      if (pre) pre.textContent = "";
    }
  }

  const titleEl = root.querySelector(".result-card__title");
  if (titleEl) titleEl.textContent = title;

  const startedAt = Date.now();
  const handle = {
    root,
    setStatus(kind, label) {
      const slot = root.querySelector(".result-card__status");
      if (!slot) return;
      slot.innerHTML = "";
      slot.appendChild(statusBadge(kind, label));
    },
    setBody(content) {
      const body = root.querySelector(".result-card__body");
      if (!body) return;
      body.innerHTML = "";
      if (content == null) return;
      if (typeof content === "string") {
        body.innerHTML = content;
      } else if (content instanceof Node) {
        body.appendChild(content);
      }
    },
    setDetails(parts) {
      const det = root.querySelector(".result-card__details");
      const pre = det ? det.querySelector("pre") : null;
      if (!det || !pre) return;
      if (!parts) {
        det.classList.add("hidden");
        pre.textContent = "";
        return;
      }
      const text = buildCliDetailsText(parts);
      if (!text) {
        det.classList.add("hidden");
        pre.textContent = "";
        return;
      }
      pre.textContent = text;
      det.classList.remove("hidden");
    },
    dismiss() {
      if (key) resultCards.delete(`${panelKey}/${key}`);
      root.remove();
    },
    finish(elapsedSeconds) {
      const meta = root.querySelector(".result-card__meta");
      if (!meta) return;
      const sec = elapsedSeconds == null ? (Date.now() - startedAt) / 1000 : elapsedSeconds;
      const dur = formatDurationSeconds(sec);
      meta.textContent = dur;
    },
  };

  handle.setStatus("running");

  return handle;
}

/**
 * Modal user messages (validation, API errors, SMB hints). Substantive CLI
 * success output still uses panel result cards.
 *
 * @param {object} opts
 * @param {"error"|"warn"|"info"|"ok"|"pending"} opts.kind  pending uses running-style badge
 * @param {string} opts.title
 * @param {string} [opts.subtitle]  status line (e.g. "Need a path")
 * @param {string|HTMLElement|null} [opts.body]
 * @param {object|null} [opts.details]  argv/stdout/stderr/error/extra
 * @param {Array<{label:string, variant?:"primary"|"ghost", onClick?:function():void}>|null} [opts.actions]  footer buttons; default single OK
 */
function showMessage(opts) {
  opts = opts || {};
  const dlg = el("message-dialog");
  if (!dlg) return;
  const kind = ["error", "warn", "info", "ok", "pending"].includes(opts.kind) ? opts.kind : "info";
  dlg.className = `info-dialog message-dialog message-dialog--${kind}`;

  const badgeSlot = el("message-dialog-badge-slot");
  if (badgeSlot) {
    badgeSlot.innerHTML = "";
    const badgeKind = kind === "pending" ? "running" : kind;
    badgeSlot.appendChild(statusBadge(badgeKind, opts.subtitle));
  }

  const titleEl = el("message-dialog-title");
  if (titleEl) titleEl.textContent = opts.title || "Message";

  const bodyEl = el("message-dialog-body");
  if (bodyEl) {
    bodyEl.innerHTML = "";
    const b = opts.body;
    if (b == null) {
      /* empty */
    } else if (typeof b === "string") {
      bodyEl.innerHTML = b;
    } else if (b instanceof Node) {
      bodyEl.appendChild(b);
    }
  }

  const det = el("message-dialog-details");
  const pre = el("message-dialog-details-pre");
  const text = buildCliDetailsText(opts.details || null);
  if (det && pre) {
    if (text) {
      pre.textContent = text;
      det.classList.remove("hidden");
      det.open = false;
    } else {
      pre.textContent = "";
      det.classList.add("hidden");
    }
  }

  populateMessageFooter(opts.actions);

  if (typeof dlg.showModal === "function") {
    try {
      dlg.showModal();
    } catch {
      dlg.setAttribute("open", "");
    }
  } else {
    dlg.setAttribute("open", "");
  }
}

function populateMessageFooter(actions) {
  const host = el("message-dialog-foot-host");
  if (!host) return;
  host.innerHTML = "";
  const specs = Array.isArray(actions) && actions.length ? actions : [{ label: "OK", variant: "primary" }];
  for (const a of specs) {
    if (!a || typeof a !== "object") continue;
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "btn small " + (a.variant === "primary" ? "primary" : "ghost");
    btn.textContent = a.label || "OK";
    const cb = a.onClick;
    btn.addEventListener("click", () => {
      closeMessageDialog();
      if (typeof cb === "function") cb();
    });
    host.appendChild(btn);
  }
}

/** Back-compat: short messages always use the central dialog, not a panel card. */
function showSimpleResult(panelKey, opts) {
  void panelKey;
  const status = opts.status || "info";
  const kind = status === "error" ? "error" : status === "warn" ? "warn" : status === "ok" ? "ok" : "info";
  showMessage({
    kind,
    title: opts.title || "Result",
    subtitle: opts.statusLabel,
    body: opts.body != null ? opts.body : null,
    details: opts.details || null,
  });
}

/** Resolve which results region the active tab uses. */
function activePanelKey() {
  const sel = document.querySelector(".tab[aria-selected='true']");
  if (!sel) return "recover";
  const id = sel.dataset.tab || "recover";
  return RESULT_PANEL_BY_TAB[id] ? id : "recover";
}

/** Optional collapsed CLI log under version/help modals. */
function appendCliTechnicalDetails(container, j) {
  const text = buildCliDetailsText({
    argv: formatArgvDisplay(j.argv),
    stdout: j.stdout,
    stderr: j.stderr,
    error: j.error,
  });
  if (!text) return;
  const det = document.createElement("details");
  det.className = "advanced-details";
  det.style.marginTop = "0.75rem";
  det.innerHTML = "<summary>CLI details</summary>";
  const pre = document.createElement("pre");
  pre.style.cssText =
    "margin:0.45rem 0 0;padding:0.55rem 0.65rem;background:var(--bg);border:1px solid var(--border);border-radius:6px;font-family:var(--mono);font-size:0.78rem;white-space:pre-wrap;word-break:break-word;";
  pre.textContent = text;
  det.appendChild(pre);
  container.appendChild(det);
}

/** Open the central info dialog with the supplied HTML body. */
function showInfoDialog(title, content) {
  const dlg = el("info-dialog");
  if (!dlg) return;
  const t = el("info-dialog-title");
  const b = el("info-dialog-body");
  if (t) t.textContent = title || "Details";
  if (b) {
    b.innerHTML = "";
    if (content instanceof Node) b.appendChild(content);
    else if (typeof content === "string") b.innerHTML = content;
  }
  if (typeof dlg.showModal === "function") {
    try {
      dlg.showModal();
    } catch {
      dlg.setAttribute("open", "");
    }
  } else {
    dlg.setAttribute("open", "");
  }
}

const infoDialogCloseBtn = el("info-dialog-close");
if (infoDialogCloseBtn) {
  infoDialogCloseBtn.addEventListener("click", () => {
    const dlg = el("info-dialog");
    if (dlg && typeof dlg.close === "function") dlg.close();
    else if (dlg) dlg.removeAttribute("open");
  });
}

function closeMessageDialog() {
  const dlg = el("message-dialog");
  if (dlg && typeof dlg.close === "function") dlg.close();
  else if (dlg) dlg.removeAttribute("open");
}

async function postRun(body) {
  const r = await fetch(API, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  const j = await r.json().catch(() => ({ ok: false, error: "Invalid JSON response" }));
  if (!r.ok && j.error == null) {
    j.ok = false;
    j.error = `HTTP ${r.status}`;
  }
  return j;
}

/**
 * Audit W4.18: stream NDJSON output from /api/v1/run-stream so the operator
 * sees restore/verify progress lines in real time instead of a frozen
 * "Running..." for hours. onLine receives one decoded JSON object per chunk
 * (events: "start", "line", "done"). Resolves with the final {ok, code, argv}
 * after the server emits "done" (or with {ok:false,error:"..."} on failure).
 */
async function postRunStream(body, onLine, opts) {
  const url = (opts && opts.url) || "/api/v1/run-stream";
  const signal = opts && opts.signal;
  let r;
  try {
    r = await fetch(url, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
      signal,
    });
  } catch (e) {
    if (signal && signal.aborted) return { ok: false, cancelled: true, error: "cancelled" };
    return { ok: false, error: String(e && e.message ? e.message : e) };
  }
  if (!r.ok) {
    let err = `HTTP ${r.status}`;
    try {
      const j = await r.json();
      if (j && j.error) err = String(j.error);
    } catch (_e) {
      /* ignore */
    }
    return { ok: false, error: err };
  }
  const ctype = (r.headers.get("Content-Type") || "").toLowerCase();
  if (!ctype.startsWith("application/x-ndjson")) {
    try {
      const j = await r.json();
      if (j && typeof j === "object") return j;
    } catch (_e) {
      /* ignore */
    }
    return { ok: false, error: `unexpected response type: ${ctype || "(none)"}` };
  }
  if (!r.body || !r.body.getReader) {
    return { ok: false, error: "streaming not supported in this browser" };
  }
  const reader = r.body.getReader();
  const dec = new TextDecoder("utf-8");
  let buf = "";
  let argv = null;
  let done = null;
  try {
    for (;;) {
      const { value, done: streamDone } = await reader.read();
      if (value) buf += dec.decode(value, { stream: true });
      let nl = buf.indexOf("\n");
      while (nl !== -1) {
        const raw = buf.slice(0, nl);
        buf = buf.slice(nl + 1);
        nl = buf.indexOf("\n");
        const trimmed = raw.replace(/\r$/, "");
        if (trimmed === "") continue;
        let obj;
        try {
          obj = JSON.parse(trimmed);
        } catch (_e) {
          continue;
        }
        if (obj && obj.event === "start" && Array.isArray(obj.argv)) argv = obj.argv;
        if (obj && obj.event === "done") done = obj;
        try {
          onLine(obj);
        } catch (_e) {
          /* ignore handler errors */
        }
      }
      if (streamDone) break;
    }
  } catch (e) {
    if (signal && signal.aborted) {
      try { reader.cancel(); } catch (_e) { /* ignore */ }
      return { ok: false, cancelled: true, error: "cancelled", argv };
    }
    throw e;
  }
  if (done) return { ok: !!done.ok, code: done.code, argv };
  return { ok: false, error: "stream ended without 'done' event", argv };
}

/** Map Linux mount path to Windows-style drive letter for display (live session volumes). */
function linuxToWinDisplay(p) {
  if (p == null || p === "" || !drives.mountToLetter) return p;
  if (typeof p === "string" && p.includes("\\")) {
    const unixish = p.replace(/\\/g, "/");
    // Only treat as Linux paths; keep D:\… and UNC //… unchanged for the mapping loop.
    if (unixish.startsWith("/") && !unixish.startsWith("//")) {
      p = unixish;
    }
  }
  let best = "";
  let letter = "";
  for (const [mnt, L] of Object.entries(drives.mountToLetter)) {
    if (p === mnt || p.startsWith(mnt + "/")) {
      if (mnt.length >= best.length) {
        best = mnt;
        letter = L;
      }
    }
  }
  if (!letter) return p;
  const rest = best === "/" ? p : p.slice(best.length);
  const tail = rest.replace(/^\//, "").split("/").join("\\");
  if (!tail) return letter.endsWith(":") ? letter + "\\" : letter + ":\\";
  return (letter.endsWith(":") ? letter : letter + ":") + "\\" + tail;
}

/** Snapshot paths are volume-relative (\\Users\\…). Show as C:\\Users\\… for Windows operators. */
function displaySnapshotPath(s) {
  if (s == null || s === "") return s;
  let x = String(s).replace(/\//g, "\\");
  if (x.startsWith("\\\\")) {
    return x;
  }
  if (x.startsWith("\\")) {
    return "C:" + x;
  }
  return x;
}

/** Turn //server/share into \\server\share for a path string (not URLs). */
function forwardSlashUncToBackslash(s) {
  if (s.startsWith("//")) {
    return "\\\\" + s.slice(2).replace(/\//g, "\\");
  }
  return s;
}

/** First path segment after root for backslash paths that are Linux host trees (not NTFS snapshot paths). */
const LINUX_TOP_SEGMENTS = new Set([
  "bin",
  "boot",
  "dev",
  "etc",
  "home",
  "lib",
  "lib64",
  "lost+found",
  "media",
  "mnt",
  "opt",
  "proc",
  "root",
  "run",
  "sbin",
  "srv",
  "sys",
  "tmp",
  "usr",
  "var",
]);

/**
 * If no drive letter is assigned, still show a POSIX path with backslashes (Windows style).
 */
function linuxAbsToWinSlashes(path) {
  if (!path || path[0] !== "/") return path;
  const body = path.split("/").filter(Boolean).join("\\");
  return body ? "\\" + body : "\\";
}

/**
 * Apply drive mapping or fallback slash style to one captured Linux absolute path.
 */
function transformCapturedLinuxPathToken(path) {
  const mapped = linuxToWinDisplay(path);
  if (mapped !== path) return mapped;
  return linuxAbsToWinSlashes(path);
}

/**
 * Windows visual interceptor: only rewrite path-like segments (UNC + Linux absolute paths).
 * Does not touch http(s), ftp, smb, nfs, file, mailto URLs, or arbitrary non-path text.
 */
function applyWindowsPathVisual(text) {
  if (text == null || text === "") return text;
  const chunks = [];
  // Keep common URL schemes intact (not only http(s)); avoid mangling // in smb:, etc.
  const re =
    /(?:https?|ftp|smb|nfs|wss?):\/\/[^\s"'<>[\]()]+|file:\/\/[^\s"'<>[\]()]+|mailto:[^\s"'<>[\]()]+/gi;
  let last = 0;
  let m;
  while ((m = re.exec(text)) !== null) {
    if (m.index > last) {
      chunks.push({ plain: true, s: text.slice(last, m.index) });
    }
    chunks.push({ plain: false, s: m[0] });
    last = m.index + m[0].length;
  }
  if (last < text.length) {
    chunks.push({ plain: true, s: text.slice(last) });
  }
  if (chunks.length === 0) {
    chunks.push({ plain: true, s: text });
  }
  return chunks
    .map((c) => {
      if (!c.plain) return c.s;
      return transformPlainPathSegments(c.s);
    })
    .join("");
}

function transformBackslashPathToken(path) {
  if (path == null || path === "" || path[0] !== "\\") return path;
  if (path.startsWith("\\\\")) return path;
  const segMatch = /^\\([^\\/]+)/.exec(path);
  const seg = segMatch ? segMatch[1].toLowerCase() : "";
  if (LINUX_TOP_SEGMENTS.has(seg)) {
    const unix = path.replace(/\\/g, "/");
    return transformCapturedLinuxPathToken(unix);
  }
  return displaySnapshotPath(path);
}

function transformPlainPathSegments(s) {
  // UNC: //server/share/... → \\server\share\... (needs at least //host/one-more-segment)
  s = s.replace(
    /(^|[\s"'([{,=:>])(\/\/[^\s/"'<>)}\],]+(?:\/[^\s"'<>)}\],]+)+)/g,
    (_, pre, unc) => {
      const tail = unc.slice(2).replace(/\//g, "\\");
      return pre + "\\\\" + tail;
    },
  );
  // Linux absolute paths: /mnt/..., /media/..., /tmp/foo, /dev/sda, etc.
  s = s.replace(
    /(^|[\s"'([{,=:>])(\/[a-zA-Z0-9@._+~-][a-zA-Z0-9@._+~-]*(?:\/[a-zA-Z0-9@._+~-]*)*)(?=[\s"'')\]},<]|$)/g,
    (full, pre, path) => pre + transformCapturedLinuxPathToken(path),
  );
  // Catalog / volume-relative paths with leading \ (stderr, etc.). Omit ":" from prefix so "D:\..."
  // is not split into ":" + "\..." after the Linux pass already added a drive letter.
  s = s.replace(
    /(^|[\s"'([{,=>])(\\[a-zA-Z0-9@._+~-]+(?:\\[a-zA-Z0-9@._+~-]*)*)(?=[\s"'')\]},<]|$)/g,
    (full, pre, path) => pre + transformBackslashPathToken(path),
  );
  return s;
}

function formatBrowseStdout(stdout) {
  if (!stdout) return stdout;
  const lines = stdout.split("\n");
  const out = [];
  for (const line of lines) {
    if (!line.startsWith("DIR\t")) {
      out.push(applyWindowsPathVisual(line));
      continue;
    }
    const cols = line.split("\t");
    if (cols.length >= 3) {
      let fp = cols[2];
      if (fp.startsWith("//")) {
        fp = forwardSlashUncToBackslash(fp);
      } else {
        fp = fp.replace(/\//g, "\\");
      }
      cols[2] = displaySnapshotPath(fp);
    }
    out.push(cols.join("\t"));
  }
  return out.join("\n");
}

function formatCliText(op, stdout, stderr) {
  let a = stdout || "";
  let b = stderr || "";
  if (op === "browse_list_dir") {
    a = formatBrowseStdout(a);
  } else {
    a = applyWindowsPathVisual(a);
    b = applyWindowsPathVisual(b);
  }
  return { stdout: a, stderr: b };
}

function formatArgvDisplay(argv) {
  if (!argv || !Array.isArray(argv)) return argv;
  const copy = argv.slice();
  for (let i = 0; i < copy.length - 1; i++) {
    const k = copy[i];
    const v = copy[i + 1];
    if (v == null || String(v).startsWith("[")) continue;
    if (k === "--repo" || k === "--out") {
      copy[i + 1] = linuxToWinDisplay(v) || v;
    }
    if (k === "--path") {
      copy[i + 1] = displaySnapshotPath(v);
    }
  }
  return copy;
}

async function loadDriveMap() {
  try {
    const r = await fetch("/api/v1/system/drives");
    const j = await r.json().catch(() => ({}));
    if (j.mountToLetter && typeof j.mountToLetter === "object") {
      drives.mountToLetter = j.mountToLetter;
      drives.letters = j.letters || {};
      drives.loaded = true;
      const hint = el("drive-map-hint");
      if (hint) {
        const parts = Object.entries(drives.letters).map(([L, m]) => `${L} → ${m}`);
        hint.textContent = parts.length ? `Volumes: ${parts.join(" · ")}` : "";
      }
    }
  } catch {
    drives.loaded = false;
  }
}

function manifestParams(modeInput, manifestId, atId) {
  // When the wizard is active, use the global wizard manifest state instead of
  // the old per-card radio buttons (which no longer exist in the DOM).
  if (recoverFlowKind != null) {
    if (wizardManifestMode === "latest") return { use_latest: true };
    const v = wizardManifestValue.trim();
    return v ? { manifest: v } : { use_latest: true };
  }
  // Legacy path: read from radio buttons (used by the Command line tab or any
  // direct caller outside the wizard flow).
  const mode = document.querySelector(`input[name="${modeInput}"]:checked`)?.value || "manifest";
  if (mode === "latest") return { use_latest: true };
  if (mode === "at") {
    const p = el(atId)?.value.trim() || "";
    return { at_prefix: p };
  }
  return { manifest: el(manifestId)?.value.trim() || "" };
}

function wireManifestRadios(modeName, manifestId, atId) {
  document.querySelectorAll(`input[name="${modeName}"]`).forEach((r) => {
    r.addEventListener("change", () => {
      const m = document.querySelector(`input[name="${modeName}"]:checked`)?.value;
      el(manifestId).classList.toggle("hidden", m !== "manifest");
      el(atId).classList.toggle("hidden", m !== "at");
    });
  });
}

// Long-running ops route through /api/v1/run-stream so progress is visible
// in real time instead of buffering until exit (Audit W4.18).
function isStreamingOp(op, params) {
  if (op === "restore") return true;
  if (op === "verify" && !(params && params.quick)) return true;
  return false;
}

const OP_TITLES = {
  list: "List backups",
  repo_preview: "Repository preview",
  browse_list_dir: "Directory listing",
  get: "Extract file",
  restore: "Restore",
  verify: "Verify",
  version: "BSAFE version",
  help: "BSAFE CLI help",
};

function opTitle(op) {
  return OP_TITLES[op] || op;
}

/** "Modal-like" ops that look better in a popup than a result card. */
const OP_MODAL = new Set(["version", "help"]);

async function runCli(op, params) {
  if (OP_MODAL.has(op)) {
    return runCliModal(op, params);
  }
  if (isStreamingOp(op, params)) {
    return runCliStreaming(op, params);
  }
  const card = createResultCard("recover", opTitle(op), { key: op });
  card.setBody(renderRunningPlaceholder(op));
  const started = Date.now();
  let j;
  try {
    j = await postRun({ op, params });
  } catch (e) {
    card.dismiss();
    showMessage({
      kind: "error",
      title: opTitle(op),
      subtitle: "Failed",
      body: renderErrorBlock(String(e && e.message ? e.message : e)),
    });
    return;
  }
  const { stdout, stderr } = formatCliText(op, j.stdout, j.stderr);
  const elapsed = (Date.now() - started) / 1000;
  if (!j.ok) {
    card.dismiss();
    const msg = j.error || stderr || stdout || "Command failed.";
    showMessage({
      kind: "error",
      title: opTitle(op),
      subtitle: `Failed${typeof j.code === "number" ? ` (exit ${j.code})` : ""}`,
      body: renderErrorBlock(msg),
      details: { argv: formatArgvDisplay(j.argv), stdout: j.stdout, stderr: j.stderr, error: j.error },
    });
    return;
  }
  applyOpResult(card, op, params, j, stdout, stderr, elapsed);
}

/** Render version/help into a modal popup (no stub result card). */
async function runCliModal(op, params) {
  const started = Date.now();
  let j;
  try {
    j = await postRun({ op, params });
  } catch (e) {
    showMessage({
      kind: "error",
      title: opTitle(op),
      subtitle: "Failed",
      body: renderErrorBlock(String(e && e.message ? e.message : e)),
    });
    return;
  }
  if (!j.ok) {
    const msg = j.error || j.stderr || j.stdout || "Command failed.";
    showMessage({
      kind: "error",
      title: opTitle(op),
      subtitle: "Failed",
      body: renderErrorBlock(msg),
      details: { argv: formatArgvDisplay(j.argv), stdout: j.stdout, stderr: j.stderr, error: j.error },
    });
    return;
  }

  const text = scrubRecoveryConsoleUrls(j.stdout || j.stderr || j.error || "");
  if (op === "version") {
    const lines = String(text).split("\n").map((s) => s.trim()).filter(Boolean);
    const dl = document.createElement("dl");
    dl.className = "kv-grid";
    if (lines.length) {
      for (const line of lines) {
        const m = line.match(/^([^:=]+)[:=]\s*(.+)$/);
        const dt = document.createElement("dt");
        const dd = document.createElement("dd");
        if (m) {
          dt.textContent = m[1].trim();
          dd.textContent = m[2].trim();
        } else {
          dt.textContent = "info";
          dd.textContent = line;
        }
        dl.appendChild(dt);
        dl.appendChild(dd);
      }
    } else {
      const dt = document.createElement("dt");
      const dd = document.createElement("dd");
      dt.textContent = "version";
      dd.textContent = "(no output)";
      dl.appendChild(dt);
      dl.appendChild(dd);
    }
    const wrap = document.createElement("div");
    wrap.appendChild(dl);
    appendCliTechnicalDetails(wrap, j);
    showInfoDialog("BSAFE version", wrap);
  } else if (op === "help") {
    const pre = document.createElement("pre");
    pre.textContent = text || "(no help text)";
    const wrap = document.createElement("div");
    wrap.appendChild(pre);
    appendCliTechnicalDetails(wrap, j);
    showInfoDialog("BSAFE CLI help", wrap);
  }
}

async function runCliStreaming(op, params) {
  const card = createResultCard("recover", opTitle(op), { key: op });
  const progress = createProgressCardBody(op);
  card.setBody(progress.root);
  const started = Date.now();
  let lastBytes = 0;
  let lastTotal = 0;
  let lastPhase = "";
  let header = null;
  /** @type {string[]} */
  const lines = [];

  const result = await postRunStream({ op, params }, (msg) => {
    if (!msg || typeof msg !== "object") return;
    if (msg.event === "start") {
      header = formatArgvDisplay(msg.argv);
      progress.setPhase("Starting…");
      return;
    }
    if (msg.event === "line") {
      const t = String(msg.text == null ? "" : msg.text);
      lines.push(t);
      // Telemetry hooks.
      if (t.startsWith("PROGRESS\t")) {
        const f = t.split("\t");
        const cur = parseInt(f[1], 10);
        const tot = parseInt(f[2], 10);
        if (Number.isFinite(cur)) lastBytes = cur;
        if (Number.isFinite(tot)) lastTotal = tot;
        progress.setProgress(lastBytes, lastTotal);
      } else if (t.startsWith("PHASE\t")) {
        const f = t.split("\t");
        if (f[1]) {
          lastPhase = f[1];
          progress.setPhase(lastPhase);
        }
      } else if (t.startsWith("STATS2\t")) {
        const f = t.split("\t");
        const winBps = parseInt(f[2], 10);
        const etaSec = parseInt(f[3], 10);
        const etaHuman = f[5];
        progress.setStats({
          rate: Number.isFinite(winBps) ? winBps : null,
          eta: etaHuman || (Number.isFinite(etaSec) ? formatDurationSeconds(etaSec) : null),
        });
      } else if (t.startsWith("ERROR\t")) {
        progress.setError(t.slice(6));
      } else if (t.startsWith("Verified:") || t.startsWith("Rate:") || t.startsWith("Verify ") || t.startsWith("Pack ")) {
        // Verify mirrors progress to plain stdout for non-telemetry consumers.
        progress.setPhase(t);
      }
      return;
    }
    if (msg.event === "done") {
      // Final status set after stream completes (below).
    }
  });

  const elapsed = (Date.now() - started) / 1000;
  if (result.error) {
    card.dismiss();
    showMessage({
      kind: "error",
      title: opTitle(op),
      subtitle: "Failed",
      body: renderErrorBlock(result.error),
      details: {
        argv: header || formatArgvDisplay(result.argv),
        stdout: lines.join("\n"),
        error: result.error,
      },
    });
    return;
  }
  const ok = !!result.ok;
  card.setStatus(ok ? "ok" : "error", ok ? "Done" : `Failed (exit ${result.code ?? "?"})`);
  const stdout = lines.join("\n");
  if (op === "restore") {
    progress.setComplete(ok ? "Restore complete" : "Restore finished with errors", lastBytes, lastTotal);
  } else if (op === "verify") {
    // Replace the live progress card body with the structured summary so the
    // operator sees OK/BAD counts at a glance (KISS), not a raw progress bar
    // frozen at 100%.
    const structured = renderVerifyResult(stdout);
    if (structured) {
      card.setBody(structured);
      const summary = parseVerifyResult(stdout);
      if (summary && !summary.pass) {
        card.setStatus("warn", summary.headline);
      }
    } else {
      progress.setComplete(ok ? "Verify complete" : "Verify finished with errors", lastBytes, lastTotal);
    }
  }
  card.setDetails({
    argv: header || formatArgvDisplay(result.argv),
    stdout: stdout,
  });
  card.finish(elapsed);
}

/* =====================================================================
 * Per-op renderers. Each takes the parsed CLI output and returns DOM the
 * result card body should display. Unknown ops fall back to a clean
 * monospace text block (still inside a card, no longer the page footer).
 * ===================================================================== */

function applyOpResult(card, op, params, j, stdout, stderr, elapsedSeconds) {
  card.finish(elapsedSeconds);
  card.setDetails({ argv: formatArgvDisplay(j.argv), stdout: j.stdout, stderr: j.stderr, error: j.error });
  card.setStatus("ok", "Done");
  if (op === "list") {
    card.setBody(renderListResult(stdout) || renderTextBlock(stdout));
    return;
  }
  if (op === "repo_preview") {
    card.setBody(renderRepoPreviewResult(stdout) || renderTextBlock(stdout));
    return;
  }
  if (op === "browse_list_dir") {
    card.setBody(renderBrowseListDirResult(j.stdout, params));
    return;
  }
  if (op === "get") {
    card.setBody(renderGetResult(stdout, params, j));
    return;
  }
  if (op === "verify") {
    // Quick verify (non-streaming) lands here.
    card.setBody(renderVerifyResult(stdout) || renderTextBlock(stdout));
    return;
  }
  card.setBody(renderTextBlock(stdout || stderr || ""));
}

function renderRunningPlaceholder(op) {
  const wrap = document.createElement("p");
  wrap.style.color = "var(--muted)";
  wrap.style.fontSize = "0.85rem";
  wrap.style.margin = "0";
  wrap.textContent = `Running ${opTitle(op).toLowerCase()}…`;
  return wrap;
}

function renderTextBlock(text) {
  const t = scrubRecoveryConsoleUrls(text || "");
  if (!t.trim()) {
    const p = document.createElement("p");
    p.style.color = "var(--muted)";
    p.style.margin = "0";
    p.textContent = "(no output)";
    return p;
  }
  const pre = document.createElement("pre");
  pre.className = "mono-block mono-block--scaled";
  pre.style.fontSize = "0.82rem";
  pre.textContent = t;
  return pre;
}

function renderErrorBlock(msg) {
  const wrap = document.createElement("div");
  wrap.innerHTML = `<p>${escapeHtml(scrubRecoveryConsoleUrls(String(msg)))}</p>`;
  return wrap;
}

function bytesHuman(n) {
  if (!Number.isFinite(n) || n < 0) return "—";
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  if (n < 1024 * 1024 * 1024) return `${(n / (1024 * 1024)).toFixed(1)} MB`;
  if (n < 1024 ** 4) return `${(n / (1024 ** 3)).toFixed(2)} GB`;
  return `${(n / (1024 ** 4)).toFixed(2)} TB`;
}

function bytesPerSecHuman(n) {
  if (!Number.isFinite(n) || n <= 0) return "—";
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(0)} KB/s`;
  if (n < 1024 * 1024 * 1024) return `${(n / (1024 * 1024)).toFixed(1)} MB/s`;
  return `${(n / (1024 ** 3)).toFixed(2)} GB/s`;
}

/** Pretty timestamp "2026-02-16T22-49-32Z" → "2026-02-16 22:49:32 UTC" */
function prettyTimestamp(ts) {
  if (!ts || typeof ts !== "string") return ts || "";
  const m = ts.match(/^(\d{4}-\d{2}-\d{2})T(\d{2})-(\d{2})-(\d{2})Z?$/);
  if (m) return `${m[1]} ${m[2]}:${m[3]}:${m[4]} UTC`;
  return ts;
}

/** Parse `MANIFESTS\nts\tmachine\tvolume\tmode\tfs\tsource_size\tbackup_stored\tfile\n<rows>` */
function renderListResult(stdout) {
  if (!stdout) return null;
  const lines = String(stdout).split("\n");
  /** @type {Array<{ts:string,machine:string,volume:string,mode:string,fs:string,source:number,stored:number,file:string}>} */
  const rows = [];
  /** @type {Array<{file:string,stored:string}>} */
  const disks = [];
  let section = "";
  let sawHeader = false;
  for (const raw of lines) {
    const line = raw.replace(/\r$/, "");
    if (line === "") continue;
    if (line === "MANIFESTS") { section = "manifests"; sawHeader = false; continue; }
    if (line === "DISK MANIFESTS" || line.endsWith("DISK MANIFESTS")) { section = "disks"; continue; }
    if (section === "manifests") {
      if (!sawHeader && /^ts\tmachine\tvolume\tmode\tfs\t/.test(line)) {
        sawHeader = true;
        continue;
      }
      const f = line.split("\t");
      if (f.length >= 8) {
        rows.push({
          ts: f[0],
          machine: f[1],
          volume: f[2],
          mode: f[3],
          fs: f[4],
          source: parseInt(f[5], 10) || 0,
          stored: parseInt(f[6], 10) || 0,
          file: f[7],
        });
      }
    } else if (section === "disks") {
      const f = line.split("\t");
      if (f.length >= 2) disks.push({ file: f[0], stored: f[1] });
    }
  }

  if (rows.length === 0 && disks.length === 0) return null;

  const wrap = document.createElement("div");

  if (rows.length === 0) {
    const p = document.createElement("p");
    p.style.margin = "0";
    p.textContent = "No volume snapshots in this repository.";
    wrap.appendChild(p);
  } else {
    const tableWrap = document.createElement("div");
    tableWrap.className = "diag-table-wrap";
    const tbl = document.createElement("table");
    tbl.className = "data-table";
    tbl.innerHTML = `
      <thead><tr>
        <th>Date / time</th><th>Machine</th><th>Volume</th><th>Mode</th><th>FS</th>
        <th style="text-align:right">Source</th><th style="text-align:right">In repo</th>
        <th>Manifest file</th>
      </tr></thead>
      <tbody></tbody>
    `;
    const tbody = tbl.querySelector("tbody");
    for (const r of rows) {
      const tr = document.createElement("tr");
      tr.innerHTML = `
        <td>${escapeHtml(prettyTimestamp(r.ts))}</td>
        <td>${escapeHtml(r.machine)}</td>
        <td>${escapeHtml(r.volume)}</td>
        <td>${escapeHtml(r.mode)}</td>
        <td>${escapeHtml(r.fs)}</td>
        <td style="text-align:right">${escapeHtml(bytesHuman(r.source))}</td>
        <td style="text-align:right">${escapeHtml(bytesHuman(r.stored))}</td>
        <td class="mono-inline" style="word-break:break-all">${escapeHtml(r.file)}</td>
      `;
      tbody.appendChild(tr);
    }
    tableWrap.appendChild(tbl);
    wrap.appendChild(tableWrap);
  }

  if (disks.length) {
    const h = document.createElement("h4");
    h.style.cssText = "margin: 0.75rem 0 0.4rem; font-size: 0.95rem;";
    h.textContent = `Disk manifests (${disks.length})`;
    wrap.appendChild(h);
    const ul = document.createElement("ul");
    ul.style.cssText = "margin: 0; padding-left: 1.1rem; font-size: 0.85rem;";
    for (const d of disks) {
      const li = document.createElement("li");
      li.innerHTML = `<span class="mono-inline">${escapeHtml(d.file)}</span> <span class="path-muted">${escapeHtml(d.stored)}</span>`;
      ul.appendChild(li);
    }
    wrap.appendChild(ul);
  }
  return wrap;
}

const REPO_PREVIEW_LABELS = [
  ["computerName", "Machine name"],
  ["dnsHostName", "DNS hostname"],
  ["systemVolume", "System volume"],
  ["volumes", "Volumes"],
  ["captureTimeIso", "First captured"],
  ["latestTs", "Latest snapshot"],
  ["latestVolume", "Latest volume"],
  ["latestFs", "Latest fs"],
  ["latestMachine", "Latest machine"],
  ["latestManifestFile", "Latest manifest"],
  ["manifestCount", "Volume snapshots"],
  ["diskManifestCount", "Disk snapshots"],
  ["lastOp", "Last operation"],
  ["lastResult", "Last result"],
  ["lastStarted", "Last started (UTC)"],
  ["lastFinished", "Last finished (UTC)"],
  ["lastDuration", "Last duration (s)"],
  ["lastError", "Last error"],
];

function renderRepoPreviewResult(stdout) {
  if (!stdout) return null;
  let obj;
  try {
    obj = JSON.parse(stdout.trim());
  } catch {
    return null;
  }
  if (!obj || typeof obj !== "object") return null;
  if (obj.ok === false) {
    return renderErrorBlock(obj.error || "Repository preview failed.");
  }
  const dl = document.createElement("dl");
  dl.className = "kv-grid";
  let added = 0;
  for (const [key, label] of REPO_PREVIEW_LABELS) {
    const v = obj[key];
    if (v == null || v === "") continue;
    const dt = document.createElement("dt");
    const dd = document.createElement("dd");
    dt.textContent = label;
    dd.textContent = key === "latestTs" || key === "captureTimeIso"
      ? prettyTimestamp(String(v))
      : String(v);
    dl.appendChild(dt);
    dl.appendChild(dd);
    added += 1;
  }
  if (!added) {
    const p = document.createElement("p");
    p.textContent = "Repository is reachable but contains no snapshot metadata yet.";
    return p;
  }
  return dl;
}

function renderBrowseListDirResult(stdoutRaw, params) {
  const stdout = String(stdoutRaw || "");
  /** @type {Array<{name:string, path:string, isDir:boolean, size:number, mtime:string}>} */
  const entries = [];
  for (const raw of stdout.split("\n")) {
    const line = raw.replace(/\r$/, "");
    if (!line.startsWith("DIR\t")) continue;
    const f = line.split("\t");
    if (f.length < 6) continue;
    const isDir = f[3] === "1";
    let path = f[2];
    // Normalize forward slashes in the path display.
    if (path.startsWith("//")) path = forwardSlashUncToBackslash(path);
    else path = path.replace(/\//g, "\\");
    entries.push({
      name: f[1],
      path: displaySnapshotPath(path),
      isDir,
      size: parseInt(f[4], 10) || 0,
      mtime: f[5],
    });
  }

  const wrap = document.createElement("div");
  const target = (params && params.path && String(params.path).trim()) || "(root)";
  const sub = document.createElement("p");
  sub.style.cssText = "margin:0 0 0.5rem;color:var(--muted);font-size:0.82rem;";
  sub.innerHTML = `Path: <span class="mono-inline">${escapeHtml(displaySnapshotPath(target))}</span>`;
  wrap.appendChild(sub);

  if (entries.length === 0) {
    const empty = document.createElement("div");
    empty.className = "fs-list__empty";
    empty.textContent = "No entries in this folder.";
    const fs = document.createElement("div");
    fs.className = "fs-list";
    fs.appendChild(empty);
    wrap.appendChild(fs);
    return wrap;
  }

  const list = document.createElement("div");
  list.className = "fs-list";
  for (const e of entries) {
    const row = document.createElement("div");
    row.className = `fs-list__row fs-list__row--${e.isDir ? "dir" : "file"}`;
    row.innerHTML = `
      <div class="fs-list__icon" aria-hidden="true">${e.isDir ? "📁" : "📄"}</div>
      <div class="fs-list__name">${escapeHtml(e.name)}</div>
      <div class="fs-list__meta">${escapeHtml(e.isDir ? "Folder" : bytesHuman(e.size))}${e.mtime ? " · " + escapeHtml(e.mtime) : ""}</div>
    `;
    list.appendChild(row);
  }
  wrap.appendChild(list);
  const summary = document.createElement("p");
  summary.style.cssText = "margin:0.5rem 0 0;color:var(--muted);font-size:0.78rem;";
  const dirs = entries.filter((e) => e.isDir).length;
  const files = entries.length - dirs;
  summary.textContent = `${dirs} folder${dirs === 1 ? "" : "s"}, ${files} file${files === 1 ? "" : "s"}`;
  wrap.appendChild(summary);
  return wrap;
}

function renderGetResult(stdout, params, j) {
  const wrap = document.createElement("div");
  const out = (params && params.out) || "(unknown destination)";
  const path = (params && params.path) || "(unknown source)";
  const m = String(stdout || "").match(/Extract complete:\s*(.+)$/m);
  const saved = m ? m[1].trim() : out;
  wrap.innerHTML = `
    <p style="margin:0 0 0.4rem">Extracted <strong>${escapeHtml(displaySnapshotPath(path))}</strong>.</p>
    <p style="margin:0;color:var(--muted)">Saved to: <span class="mono-inline">${escapeHtml(linuxToWinDisplay(saved) || saved)}</span></p>
  `;
  return wrap;
}

/**
 * Parse "Verify complete. OK=N bad=M [seal=OK|MISMATCH] [sampled=K sample_bad=B]"
 * and "Pack verify complete. OK=N bad=M".
 */
function parseVerifyResult(stdout) {
  if (!stdout) return null;
  const verify = stdout.match(/Verify complete\.\s+OK=(\d+)\s+bad=(\d+)(?:\s+seal=(\w+))?(?:\s+sampled=(\d+)\s+sample_bad=(\d+))?/);
  if (verify) {
    const ok = parseInt(verify[1], 10);
    const bad = parseInt(verify[2], 10);
    const seal = verify[3] || null;
    const sampled = verify[4] ? parseInt(verify[4], 10) : null;
    const sampleBad = verify[5] ? parseInt(verify[5], 10) : null;
    const pass = bad === 0 && (!seal || seal === "OK") && (sampleBad === null || sampleBad === 0);
    const headline = pass
      ? "Verify passed"
      : (seal && seal !== "OK" ? `Seal mismatch (${bad} bad pack${bad === 1 ? "" : "s"})` : `${bad} bad pack${bad === 1 ? "" : "s"}`);
    return { ok, bad, seal, sampled, sampleBad, pass, headline };
  }
  const pack = stdout.match(/Pack verify complete\.\s+OK=(\d+)\s+bad=(\d+)/);
  if (pack) {
    const ok = parseInt(pack[1], 10);
    const bad = parseInt(pack[2], 10);
    const pass = bad === 0;
    return { ok, bad, seal: null, sampled: null, sampleBad: null, pass, headline: pass ? "Pack verify passed" : `${bad} bad pack${bad === 1 ? "" : "s"}` };
  }
  return null;
}

function renderVerifyResult(stdout) {
  const summary = parseVerifyResult(stdout);
  if (!summary) return null;
  const wrap = document.createElement("div");
  const dl = document.createElement("dl");
  dl.className = "kv-grid";
  const add = (k, v) => {
    const dt = document.createElement("dt");
    const dd = document.createElement("dd");
    dt.textContent = k;
    dd.textContent = String(v);
    dl.appendChild(dt);
    dl.appendChild(dd);
  };
  add("OK packs", summary.ok);
  add("Bad packs", summary.bad);
  if (summary.seal != null) add("Seal", summary.seal);
  if (summary.sampled != null) {
    add("Sampled", summary.sampled);
    add("Sampled bad", summary.sampleBad);
  }
  const head = document.createElement("p");
  head.style.cssText = "margin:0 0 0.4rem; font-size:0.95rem;";
  head.innerHTML = `<strong>${escapeHtml(summary.headline)}</strong>`;
  wrap.appendChild(head);
  wrap.appendChild(dl);
  return wrap;
}

/** Build a streaming progress card body with phase + bar + stats. */
function createProgressCardBody(op) {
  const root = document.createElement("div");
  root.className = "progress-card";
  root.innerHTML = `
    <div class="progress-card__phase" data-pc-phase>Starting…</div>
    <div class="progress-card__bar"><div class="progress-card__fill progress-card__fill--indeterminate" data-pc-fill></div></div>
    <div class="progress-card__stats" data-pc-stats></div>
  `;
  const phaseEl = root.querySelector("[data-pc-phase]");
  const fillEl = root.querySelector("[data-pc-fill]");
  const statsEl = root.querySelector("[data-pc-stats]");
  const state = { rate: null, eta: null, bytes: 0, total: 0 };

  const renderStats = () => {
    const parts = [];
    if (state.bytes || state.total) {
      parts.push(`<span><strong>${escapeHtml(bytesHuman(state.bytes))}</strong>${state.total ? " / " + escapeHtml(bytesHuman(state.total)) : ""}</span>`);
    }
    if (state.rate) parts.push(`<span>Rate: <strong>${escapeHtml(bytesPerSecHuman(state.rate))}</strong></span>`);
    if (state.eta) parts.push(`<span>ETA: <strong>${escapeHtml(state.eta)}</strong></span>`);
    statsEl.innerHTML = parts.join("");
  };

  return {
    root,
    setPhase(name) {
      phaseEl.textContent = name || "Working…";
    },
    setProgress(bytes, total) {
      state.bytes = bytes || 0;
      state.total = total || 0;
      if (total > 0 && bytes >= 0) {
        const pct = Math.max(0, Math.min(100, (bytes / total) * 100));
        fillEl.classList.remove("progress-card__fill--indeterminate");
        fillEl.style.width = `${pct.toFixed(2)}%`;
      }
      renderStats();
    },
    setStats({ rate, eta }) {
      if (rate != null) state.rate = rate;
      if (eta != null) state.eta = eta;
      renderStats();
    },
    setError(msg) {
      phaseEl.textContent = `Error: ${msg}`;
      fillEl.style.background = "linear-gradient(90deg, #dc2626, #f87171)";
    },
    setComplete(label, bytes, total) {
      phaseEl.textContent = label;
      fillEl.classList.remove("progress-card__fill--indeterminate");
      if (total > 0 && bytes >= 0) {
        fillEl.style.width = `${Math.max(0, Math.min(100, (bytes / total) * 100)).toFixed(2)}%`;
      } else {
        fillEl.style.width = "100%";
      }
    },
  };
}

document.getElementById("tabs").innerHTML = tabs
  .map(
    (t, i) =>
      `<button type="button" class="tab" role="tab" data-tab="${t.id}" aria-selected="${i === 0}">${t.label}</button>`,
  )
  .join("");

let diagLoaded = false;

function showTab(id) {
  if (id !== "recover") {
    recoveryShowHome();
  }
  if (networkWifiPoll != null) {
    clearInterval(networkWifiPoll);
    networkWifiPoll = null;
  }
  if (id !== "network") {
    // Cancel any in-flight connect attempt when leaving the Network panel.
    // Only close the message dialog if a Wi-Fi operation is actually in
    // progress; closing it unconditionally would dismiss unrelated dialogs
    // (e.g. an SMB error open on the Recover tab).
    if (netWifiInflight != null) {
      abortInflightWifiConnect();
      hideWifiProgress();
    }
  }
  document.querySelectorAll(".tab").forEach((b) => {
    b.setAttribute("aria-selected", b.dataset.tab === id);
  });
  document.querySelectorAll(".panel").forEach((p) => p.classList.add("hidden"));
  const p = el("panel-" + id);
  if (p) p.classList.remove("hidden");
  if (id === "diagnostics" && !diagLoaded) {
    diagLoaded = true;
    loadDiagnosticsPanels();
  }
  if (id === "network") {
    void loadWifiNetworks(true);
    networkWifiPoll = setInterval(() => {
      void loadWifiNetworks(false);
    }, 45000);
  }
}

/** lsblk FSTYPE to names familiar from Windows (Linux types get a short hint). */
function friendlyFilesystem(fst) {
  if (fst == null || fst === "") return "—";
  const f = String(fst).toLowerCase();
  const map = {
    ntfs: "NTFS",
    fuseblk: "NTFS / exFAT (FUSE)",
    ntfs3: "NTFS (kernel ntfs3)",
    vfat: "FAT32 / FAT",
    fat32: "FAT32",
    msdos: "FAT",
    fat16: "FAT16",
    exfat: "exFAT",
    ext2: "ext2 (Linux)",
    ext3: "ext3 (Linux)",
    ext4: "ext4 (Linux)",
    xfs: "XFS (Linux)",
    btrfs: "Btrfs (Linux)",
    squashfs: "Recovery image (read-only)",
    crypto_luks: "Encrypted (LUKS)",
    swap: "Swap",
    iso9660: "CD / DVD (ISO)",
    udf: "Optical (UDF)",
    lvm2_member: "LVM physical volume",
  };
  if (map[f]) return map[f];
  return escapeHtml(String(fst));
}

function windowsMediaType(n) {
  const t = (n.type || "").toLowerCase();
  const rm = n.rm === true || n.rm === "1";
  const hp = n.hotplug === true || n.hotplug === "1";
  if (t === "disk" || t === "loop") {
    if (rm || hp) return "Removable disk";
    return "Fixed disk";
  }
  if (t === "part") return "Partition";
  if (t === "crypt") return "Encrypted volume";
  if (t === "lvm") return "Logical volume";
  if (t === "rom") return "CD or DVD-ROM";
  if (t) return t.charAt(0).toUpperCase() + t.slice(1);
  return "—";
}

function partitionStyleLabel(n) {
  if ((n.type || "").toLowerCase() !== "disk") return "—";
  const p = (n.pttype || "").toLowerCase();
  if (p === "gpt") return "GPT";
  if (p === "dos") return "MBR";
  if (p) return escapeHtml(String(n.pttype).toUpperCase());
  return "—";
}

function diskVolumeLabelHtml(n) {
  const primary =
    n.win_label_primary != null && String(n.win_label_primary) !== ""
      ? String(n.win_label_primary)
      : String(n.name || "—");
  const secondary =
    n.win_label_secondary != null && String(n.win_label_secondary) !== ""
      ? String(n.win_label_secondary)
      : "";
  let html = `<strong>${escapeHtml(primary)}</strong>`;
  if (secondary) html += `<br /><span class="path-muted">${escapeHtml(secondary)}</span>`;
  if (n.name && (n.type || "").toLowerCase() === "disk") {
    html += `<br /><span class="mono-inline path-muted">${escapeHtml(n.name)}</span>`;
  }
  return html;
}

function formatWindowsDriveAndPathHtml(mps, mtl) {
  const bits = [];
  for (const m of mps.filter(Boolean)) {
    const letter = mtl[m];
    const pvis = applyWindowsPathVisual(m);
    if (letter) {
      bits.push(
        `<span class="drive-letter-cell"><strong>${escapeHtml(letter)}</strong> <span class="path-muted">${escapeHtml(pvis)}</span></span>`,
      );
    } else {
      bits.push(`<span class="path-muted">${escapeHtml(pvis)}</span>`);
    }
  }
  return bits.length ? bits.join("<br />") : '<span class="path-muted">Not mounted</span>';
}

async function loadIpPanel() {
  const ipEl = el("diag-ip-panel");
  if (!ipEl) return;
  ipEl.innerHTML = '<p class="hint">Loading…</p>';
  try {
    const r = await fetch("/api/v1/system/ip-addrs");
    const j = await r.json().catch(() => ({}));
    if (j.format === "json" && Array.isArray(j.interfaces)) {
      if (j.interfaces.length === 0) {
        ipEl.innerHTML = "<p class=\"hint\">No addresses reported.</p>";
      } else {
        const rows = j.interfaces
          .map(
            (it) =>
              `<tr><td>${escapeHtml(it.interface)}</td><td>${escapeHtml(it.family)}</td><td>${escapeHtml(it.address)}</td><td>${escapeHtml(String(it.prefixlen ?? ""))}</td></tr>`,
          )
          .join("");
        ipEl.innerHTML = `<table class="data-table"><thead><tr><th>Interface</th><th>Family</th><th>Address</th><th>Prefix</th></tr></thead><tbody>${rows}</tbody></table>`;
      }
    } else {
      ipEl.innerHTML = `<pre class="mono-block">${escapeHtml(j.stdout || j.error || "—")}</pre>`;
    }
  } catch (e) {
    ipEl.innerHTML = `<p class="hint">Could not load IP data: ${escapeHtml(String(e))}</p>`;
  }
}

async function loadDrivesPanel() {
  const diskEl = el("diag-drives-panel");
  if (!diskEl) return;
  diskEl.innerHTML = '<p class="hint">Loading…</p>';
  try {
    const r2 = await fetch("/api/v1/system/drives");
    const j2 = await r2.json().catch(() => ({}));
    const mtl = j2.mountToLetter || {};
    const tree = j2.lsblk && j2.lsblk.blockdevices;
    if (!tree || !Array.isArray(tree)) {
      diskEl.innerHTML = "<p class=\"hint\">Could not read disk layout (lsblk).</p>";
      return;
    }
    const rows = [];
    const walk = (nodes, depth) => {
      for (const n of nodes || []) {
        const size = escapeHtml(n.size || "—");
        let mps = n.mountpoints;
        if (!Array.isArray(mps)) mps = n.mountpoint ? [n.mountpoint] : [];
        const labelCell = diskVolumeLabelHtml(n);
        const fsCell = friendlyFilesystem(n.fstype);
        const partCell = partitionStyleLabel(n);
        const mediaCell = escapeHtml(windowsMediaType(n));
        const volCell = formatWindowsDriveAndPathHtml(mps, mtl);
        rows.push(
          `<tr><td style="padding-left:${depth * 12}px">${labelCell}</td><td>${size}</td><td>${fsCell}</td><td>${partCell}</td><td>${mediaCell}</td><td class="volume-drive-cell">${volCell}</td></tr>`,
        );
        walk(n.children, depth + 1);
      }
    };
    walk(tree, 0);
    diskEl.innerHTML = `<table class="data-table"><thead><tr><th>Disk / volume</th><th>Size</th><th>File system</th><th>Partition style</th><th>Media type</th><th>Drive letter &amp; path</th></tr></thead><tbody>${rows.join("")}</tbody></table>`;
  } catch (e2) {
    diskEl.innerHTML = `<p class="hint">Could not load disks: ${escapeHtml(String(e2))}</p>`;
  }
}

async function loadDiagnosticsPanels() {
  await Promise.all([loadIpPanel(), loadDrivesPanel()]);
}

function escapeHtml(s) {
  return String(s)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

function wifiOpenLike(sec) {
  const s = String(sec || "").toLowerCase();
  return s === "open" || s === "none" || s === "owe";
}

function wifiSignalBars(sig) {
  const n = String(sig || "").replace(/[^*]/g, "").length;
  if (n <= 1) return "▂";
  if (n === 2) return "▂▃";
  if (n === 3) return "▂▃▅";
  return "▂▃▅▇";
}

function renderWifiNetworkList(networks) {
  const list = el("net-wifi-list");
  if (!list) return;
  list.innerHTML = "";
  if (!networks.length) {
    const p = document.createElement("p");
    p.className = "hint";
    p.style.margin = "0.5rem 0";
    p.textContent = "No SSIDs returned. Check the wireless switch, wait a few seconds, then Scan.";
    list.appendChild(p);
    return;
  }
  const sorted = [...networks].sort((a, b) => {
    if (a.connected && !b.connected) return -1;
    if (!a.connected && b.connected) return 1;
    return String(a.ssid).localeCompare(String(b.ssid), undefined, { sensitivity: "base" });
  });
  for (const n of sorted) {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "net-ssid-btn" + (n.connected ? " net-ssid-btn--connected" : "");
    btn.setAttribute("role", "listitem");
    btn.dataset.wifiSsid = n.ssid;
    btn.dataset.wifiSec = String(n.security || "");
    btn.dataset.wifiOpen = wifiOpenLike(n.security) ? "1" : "0";

    const g = document.createElement("span");
    g.className = "net-ssid-btn__glyph";
    g.setAttribute("aria-hidden", "true");
    g.textContent = wifiOpenLike(n.security) ? "◎" : "◆";

    const main = document.createElement("span");
    main.className = "net-ssid-btn__main";
    const name = document.createElement("span");
    name.className = "net-ssid-btn__name";
    name.textContent = n.ssid;
    const sub = document.createElement("span");
    sub.className = "net-ssid-btn__sub";
    sub.textContent = (n.security || "unknown") + (n.connected ? " · Current" : "");
    main.appendChild(name);
    main.appendChild(sub);

    const sig = document.createElement("span");
    sig.className = "net-ssid-btn__sig";
    sig.setAttribute("aria-hidden", "true");
    sig.textContent = wifiSignalBars(n.signal);

    btn.appendChild(g);
    btn.appendChild(main);
    btn.appendChild(sig);
    list.appendChild(btn);
  }
}

function setWifiMetaFromStatus(meta, snap, fallback) {
  if (!meta) return;
  if (!snap) {
    meta.textContent = fallback || "Loading…";
    return;
  }
  const sta = snap.station || "—";
  const iwd = snap.iwd_active ? "iwd running" : "iwd not active";
  let conn;
  if (snap.connected_ssid) {
    const ip = Array.isArray(snap.ip_addresses) && snap.ip_addresses.length > 0
      ? ` · ${snap.ip_addresses.join(", ")}`
      : "";
    conn = `Connected: ${snap.connected_ssid}${ip}`;
  } else {
    conn = "Not associated";
  }
  meta.textContent = `Interface ${sta} · ${iwd} · ${conn}`;
}

function setWifiDisconnectVisible(visible) {
  const btn = el("net-wifi-disconnect");
  if (!btn) return;
  btn.classList.toggle("hidden", !visible);
}

async function loadWifiNetworks(isManual) {
  const meta = el("net-wifi-meta");
  const foot = el("net-wifi-foot");
  const list = el("net-wifi-list");
  if (!meta || !list) return;
  if (isManual) {
    meta.textContent = "Scanning…";
    if (foot) foot.textContent = "";
  }
  try {
    const r = await fetch("/api/v1/system/wifi/networks", { cache: "no-store" });
    const j = await r.json().catch(() => ({}));
    if (j.ok === false && j.error) {
      meta.textContent = j.error;
      list.innerHTML = "";
      if (foot) foot.textContent = "";
      setWifiDisconnectVisible(false);
      return;
    }
    netWifiLastSnapshot = {
      station: j.station,
      iwd_active: j.iwd_active,
      connected_ssid: j.connected_ssid,
      ip_addresses: [],
    };
    // /networks endpoint does not return IP; fetch /status for a complete header.
    void refreshWifiStatusHeader();
    setWifiMetaFromStatus(meta, netWifiLastSnapshot);
    if (foot) foot.textContent = j.hint || "";
    setWifiDisconnectVisible(!!j.connected_ssid);
    renderWifiNetworkList(Array.isArray(j.networks) ? j.networks : []);
  } catch (e) {
    meta.textContent = "Could not load Wi-Fi list";
    if (foot) foot.textContent = String(e);
  }
}

async function refreshWifiStatusHeader() {
  try {
    const r = await fetch("/api/v1/system/wifi/status", { cache: "no-store" });
    const j = await r.json().catch(() => ({}));
    if (j && (j.station || j.connected_ssid != null || Array.isArray(j.ip_addresses))) {
      netWifiLastSnapshot = {
        station: j.station,
        iwd_active: j.iwd_active,
        connected_ssid: j.connected_ssid,
        ip_addresses: Array.isArray(j.ip_addresses) ? j.ip_addresses : [],
      };
      setWifiMetaFromStatus(el("net-wifi-meta"), netWifiLastSnapshot);
      setWifiDisconnectVisible(!!j.connected_ssid);
    }
  } catch {
    /* keep prior header */
  }
}

function showWifiProgressSubtitle(title, kind) {
  const t = title || "";
  if (kind === "pending") return t.includes("Disconnecting") ? "Disconnecting…" : "Connecting…";
  if (kind === "ok") return t.includes("Disconnected") ? "Disconnected" : "Connected";
  if (kind === "error") return t.includes("Cancelled") ? "Cancelled" : "Failed";
  return "Wi-Fi";
}

/** Wi-Fi connect / disconnect feedback (uses showMessage instead of the in-card progress strip). */
function showWifiProgress({ title, sub, kind, actions }) {
  const msgKind = kind === "pending" ? "pending" : kind === "ok" ? "ok" : kind === "error" ? "error" : "info";
  const subtitle = showWifiProgressSubtitle(title, kind);
  const body =
    sub != null && String(sub) !== ""
      ? `<p style="margin:0">${escapeHtml(scrubRecoveryConsoleUrls(String(sub)))}</p>`
      : null;
  showMessage({
    kind: msgKind,
    title: title || "Wi-Fi",
    subtitle,
    body,
    actions: Array.isArray(actions) && actions.length ? actions : undefined,
  });
}

function hideWifiProgress() {
  closeMessageDialog();
}

function openWifiPassDialog(ssid, secure) {
  const d = el("net-wifi-dialog");
  const titleEl = el("net-wifi-dialog-title");
  const lab = el("net-wifi-dialog-ssid");
  const lead = el("net-wifi-dialog-lead");
  const pwRow = el("net-wifi-dialog-pw-row");
  const pw = el("net-wifi-dialog-pw");
  const goBtn = el("net-wifi-dialog-go");
  if (!d || !lab || !pw || !lead || !pwRow || !titleEl || !goBtn) return;
  lab.textContent = ssid;
  pw.value = "";
  goBtn.disabled = false;
  goBtn.textContent = "Connect";
  if (secure) {
    titleEl.textContent = "Connect to network";
    lead.textContent = "Enter the Wi-Fi password and click Connect.";
    pwRow.classList.remove("hidden");
  } else {
    titleEl.textContent = "Connect to open network";
    lead.textContent = "This network has no password. The recovery shell will join and request an IP address.";
    pwRow.classList.add("hidden");
  }
  if (typeof d.showModal === "function") {
    d.showModal();
    if (secure) pw.focus();
    else goBtn.focus();
  }
}

function abortInflightWifiConnect() {
  if (!netWifiInflight) return;
  try { netWifiInflight.controller.abort(); } catch { /* ignore */ }
  if (netWifiInflight.stepTimer != null) {
    clearInterval(netWifiInflight.stepTimer);
  }
  netWifiInflight = null;
}

function wifiPendingCancelActions(ssid) {
  return [
    {
      label: "Cancel",
      onClick: () => {
        abortInflightWifiConnect();
        showWifiProgress({
          title: `Cancelled connect to ${ssid}`,
          sub: "iwd may finish the in-flight request in the background. Run Scan to refresh.",
          kind: "error",
          actions: [{ label: "Close", variant: "primary" }],
        });
      },
    },
  ];
}

function startConnectStepTicker(ssid) {
  // Server blocks for up to ~85s (60s iwctl + 25s DHCP poll). Walk through plausible
  // step labels so the operator sees something change at least every few seconds.
  const steps = [
    { at: 0, sub: "Asking iwd to join the network…" },
    { at: 4000, sub: "Authenticating with the access point…" },
    { at: 12000, sub: "Authenticated. Waiting for the AP to assign an IP address…" },
    { at: 25000, sub: "Still waiting for DHCP. Some routers are slow." },
    { at: 45000, sub: "Almost giving up. iwd will report the failure shortly." },
  ];
  const started = Date.now();
  let idx = 0;
  return setInterval(() => {
    const elapsed = Date.now() - started;
    while (idx + 1 < steps.length && elapsed >= steps[idx + 1].at) idx++;
    showWifiProgress({
      title: `Connecting to ${ssid}…`,
      sub: steps[idx].sub,
      kind: "pending",
      actions: wifiPendingCancelActions(ssid),
    });
  }, 600);
}

async function connectWifiNetwork(ssid, passphrase) {
  if (netWifiInflight) abortInflightWifiConnect();
  const controller = new AbortController();
  const stepTimer = startConnectStepTicker(ssid);
  netWifiInflight = { ssid, secure: !!passphrase, controller, stepTimer };
  showWifiProgress({
    title: `Connecting to ${ssid}…`,
    sub: "Asking iwd to join the network…",
    kind: "pending",
    actions: wifiPendingCancelActions(ssid),
  });
  try {
    const r = await fetch("/api/v1/system/wifi/connect", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ ssid, passphrase: passphrase || undefined }),
      signal: controller.signal,
    });
    const j = await r.json().catch(() => ({}));
    if (netWifiInflight && netWifiInflight.controller === controller) {
      if (netWifiInflight.stepTimer != null) clearInterval(netWifiInflight.stepTimer);
      netWifiInflight = null;
    } else {
      if (stepTimer != null) clearInterval(stepTimer);
      return;
    }
    if (j && j.ok) {
      const ip = Array.isArray(j.ip_addresses) && j.ip_addresses.length > 0
        ? j.ip_addresses.join(", ")
        : "(no IPv4 yet)";
      showWifiProgress({
        title: `Connected to ${j.ssid || ssid}`,
        sub: `Got IP address ${ip} on ${j.station || "wlan"}.`,
        kind: "ok",
        actions: [{ label: "Close", onClick: hideWifiProgress }],
      });
      netWifiLastSnapshot = {
        station: j.station,
        iwd_active: j.iwd_active,
        connected_ssid: j.connected_ssid || ssid,
        ip_addresses: Array.isArray(j.ip_addresses) ? j.ip_addresses : [],
      };
      setWifiMetaFromStatus(el("net-wifi-meta"), netWifiLastSnapshot);
      setWifiDisconnectVisible(true);
      void loadWifiNetworks(false);
      return;
    }
    const err = (j && j.error) || (j && j.stderr) || (j && j.stdout) || "Wi-Fi connect failed.";
    const sub = (() => {
      if (j && j.stage === "associate") return String(err);
      if (j && j.stage === "dhcp") return String(err);
      if (j && j.code != null) return `${err} (exit ${j.code})`;
      return String(err);
    })();
    showWifiProgress({
      title: `Could not connect to ${ssid}`,
      sub,
      kind: "error",
      actions: [
        {
          label: passphrase ? "Try password again" : "Try again",
          variant: "primary",
          onClick: () => openWifiPassDialog(ssid, !!passphrase),
        },
        { label: "Pick another", onClick: hideWifiProgress },
      ],
    });
    void refreshWifiStatusHeader();
  } catch (e) {
    if (netWifiInflight && netWifiInflight.controller === controller) {
      if (netWifiInflight.stepTimer != null) clearInterval(netWifiInflight.stepTimer);
      netWifiInflight = null;
    }
    if (e && /** @type {any} */ (e).name === "AbortError") {
      // already rendered by the cancel handler
      return;
    }
    showWifiProgress({
      title: `Could not contact recovery API`,
      sub: String(e),
      kind: "error",
      actions: [{ label: "Close", onClick: hideWifiProgress }],
    });
  }
}

async function disconnectWifiNetwork() {
  const ssid = (netWifiLastSnapshot && netWifiLastSnapshot.connected_ssid) || "current network";
  showWifiProgress({
    title: `Disconnecting from ${ssid}…`,
    sub: "Asking iwd to drop the association.",
    kind: "pending",
  });
  try {
    const r = await fetch("/api/v1/system/wifi/disconnect", { method: "POST" });
    const j = await r.json().catch(() => ({}));
    if (j && j.ok) {
      netWifiLastSnapshot = {
        station: j.station,
        iwd_active: j.iwd_active,
        connected_ssid: null,
        ip_addresses: [],
      };
      setWifiMetaFromStatus(el("net-wifi-meta"), netWifiLastSnapshot);
      setWifiDisconnectVisible(false);
      showWifiProgress({
        title: `Disconnected from ${ssid}`,
        sub: "You can now Scan and join a different network.",
        kind: "ok",
        actions: [{ label: "Close", onClick: hideWifiProgress }],
      });
      void loadWifiNetworks(false);
      return;
    }
    showWifiProgress({
      title: `Could not disconnect`,
      sub: (j && (j.error || j.stderr || j.stdout)) || `exit ${j ? j.code : "?"}`,
      kind: "error",
      actions: [{ label: "Close", onClick: hideWifiProgress }],
    });
  } catch (e) {
    showWifiProgress({
      title: `Could not disconnect`,
      sub: String(e),
      kind: "error",
      actions: [{ label: "Close", onClick: hideWifiProgress }],
    });
  }
}

async function submitWifiPassDialog() {
  const d = el("net-wifi-dialog");
  const pw = el("net-wifi-dialog-pw");
  const goBtn = el("net-wifi-dialog-go");
  const ssid = netWifiPendingSsid;
  const secure = netWifiPendingSecure;
  if (!ssid || !pw) return;
  if (secure && pw.value === "") {
    pw.focus();
    return;
  }
  if (goBtn) {
    goBtn.disabled = true;
    goBtn.textContent = "Connecting…";
  }
  const pass = secure ? pw.value : "";
  if (typeof d?.close === "function") d.close();
  netWifiPendingSsid = "";
  netWifiPendingSecure = false;
  await connectWifiNetwork(ssid, pass);
}

document.getElementById("tabs").addEventListener("click", (e) => {
  const b = e.target.closest(".tab");
  if (!b) return;
  showTab(b.dataset.tab);
});

const panelRecover = el("panel-recover");
if (panelRecover) {
  panelRecover.addEventListener("click", (e) => {
    const t = /** @type {HTMLElement} */ (e.target);
    if (t.id === "recover-crumb-home") {
      e.preventDefault();
      recoveryShowHome();
      return;
    }
    if (t.id === "recover-crumb-browse" || t.id === "recover-crumb-open") {
      e.preventDefault();
      // Go back to step 1 (backup picker) for the current flow.
      el("recover-step-2")?.classList.add("hidden");
      el("recover-step-1")?.classList.remove("hidden");
      return;
    }
    const enter = t.closest("[data-recover-enter]");
    if (enter) {
      recoveryShowWork(/** @type {HTMLElement} */ (enter).dataset.recoverEnter);
    }
  });
  panelRecover.addEventListener("keydown", (e) => {
    const enter = /** @type {HTMLElement | null} */ (e.target)?.closest("[data-recover-enter]");
    if (!enter) return;
    if (e.key !== "Enter" && e.key !== " ") return;
    e.preventDefault();
    recoveryShowWork(enter.dataset.recoverEnter);
  });
}

onClick("recover-back-home", () => recoveryShowHome());
onClick("recover-s1-next", () => void recoverWizGoToStep2());
onClick("restore-disk-refresh", () => void loadRestoreDiskPicker());

onClick("recover-s2-back", () => {
  el("recover-step-2")?.classList.add("hidden");
  el("recover-step-1")?.classList.remove("hidden");
  // Restore s1 title for current flow.
  const flowLabel =
    recoverFlowKind === "baremetal" ? "Bare metal recovery"
    : recoverFlowKind === "image" ? "Restore to image"
    : "Browse files";
  const s1Title = el("recover-s1-title");
  if (s1Title) s1Title.textContent = flowLabel;
  // Update breadcrumb.
  const crumb = el("recoverCrumb");
  if (crumb) {
    crumb.innerHTML =
      `<button type="button" class="bc-link" id="recover-crumb-home">Recover</button>` +
      `<span class="bc-sep">&gt;</span><span class="bc-current">${escapeHtml(flowLabel)}</span>`;
    el("recover-crumb-home")?.addEventListener("click", recoveryShowHome);
  }
});

// "Use latest" checkbox in step 2: show/hide the manifest filename input.
const useLatestCb = el("recover-use-latest");
if (useLatestCb) {
  useLatestCb.addEventListener("change", () => {
    wizardManifestMode = useLatestCb.checked ? "latest" : "manifest";
    el("recover-manifest-row")?.classList.toggle("hidden", useLatestCb.checked);
  });
}
// Manifest filename input: keep wizardManifestValue in sync.
const manifestValEl = el("recover-manifest-val");
if (manifestValEl) {
  manifestValEl.addEventListener("input", () => {
    wizardManifestValue = manifestValEl.value;
  });
}
onClick("recover-btn-smb", async () => {
  const shareEl = el("recover-smb-share");
  const userEl = el("recover-smb-user");
  const passEl = el("recover-smb-pass");
  const share = (shareEl?.value || "").trim();
  const user = (userEl?.value || "").trim();
  const pass = passEl?.value || "";
  if (!share) {
    showSimpleResult("recover", {
      title: "SMB share",
      key: "smb",
      status: "warn",
      statusLabel: "Need a path",
      body: `<p>Enter a share above first, for example <span class="mono-inline">//fileserver/Backups</span> or <span class="mono-inline">\\\\fileserver\\Backups</span>.</p>
             <p style="margin:0;color:var(--muted)">The recovery system mounts it under <span class="mono-inline">/mnt/smb</span> and fills the backup path field below.</p>`,
    });
    shareEl?.focus();
    return;
  }
  const btn = el("recover-btn-smb");
  if (btn) btn.disabled = true;
  try {
    const r = await fetch("/api/v1/system/smb/mount", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        share,
        user: user || undefined,
        password: pass || undefined,
      }),
    });
    const j = await r.json().catch(() => ({}));
    if (j.ok) {
      if (passEl) passEl.value = "";
      const mp = String(j.mountpoint || "").trim();
      const pathEl = el("recover-backup-path");
      if (pathEl && mp) pathEl.value = mp;
      showMessage({
        kind: "ok",
        title: `SMB · ${share}`,
        subtitle: "Mounted",
        body: `
        <p style="margin:0 0 0.4rem">Mounted <strong>${escapeHtml(j.share || share)}</strong> at <span class="mono-inline">${escapeHtml(mp || "(unknown)")}</span>.</p>
        <p style="margin:0;color:var(--muted)">Backup path field updated. Click <strong>Apply typed path</strong> to use it for List, Browse, Restore, and Get.</p>
      `,
        details: { stdout: j.stdout, stderr: j.stderr },
      });
    } else {
      const err = j.error || j.stderr || j.stdout || `mount failed (exit ${j.code ?? "?"})`;
      showMessage({
        kind: "error",
        title: "SMB mount failed",
        subtitle: "Mount failed",
        body: `
        <p style="margin:0 0 0.5rem">Could not mount ${escapeHtml(share)}.</p>
        <p style="margin:0 0 0.4rem"><strong>Reason:</strong> ${escapeHtml(scrubRecoveryConsoleUrls(String(err).trim()))}</p>
        <details class="advanced-details" style="margin-top:0.4rem">
          <summary>Common fixes</summary>
          <ul style="margin:0.4rem 0 0; padding-left:1.2rem; font-size:0.85rem;">
            <li>Use <span class="mono-inline">//SERVER/Share</span> or <span class="mono-inline">\\\\SERVER\\Share</span> (not a drive letter).</li>
            <li>For a domain account use <span class="mono-inline">DOMAIN\\user</span>; leave both fields blank for guest.</li>
            <li>Confirm you can reach the server (Network tab → IP / Wi-Fi).</li>
            <li>This UI mounts SMB3 only. For legacy SMB1 use a shell: <span class="mono-inline">sudo mount -t cifs //SERVER/Share /mnt/smb -o vers=1.0,...</span></li>
          </ul>
        </details>
      `,
        details: { stdout: j.stdout, stderr: j.stderr, error: j.error },
      });
    }
  } catch (e) {
    showMessage({
      kind: "error",
      title: "SMB share",
      subtitle: "Failed",
      body: renderErrorBlock(String(e)),
    });
  } finally {
    if (btn) btn.disabled = false;
  }
});
function applyBackupPathToTools(path, opts) {
  const p = String(path || "").trim();
  if (!p) {
    showMessage({
      kind: "warn",
      title: "Backup path needed",
      body: '<p style="margin:0">Enter a backup path first (folder containing <span class="mono-inline">bsafe.bst</span>, or the path to a <span class="mono-inline">.bst</span> file).</p>',
    });
    return;
  }
  // Pre-fill all hidden repo inputs consumed by data-run handlers.
  for (const id of ["list-repo", "browse-repo", "preview-repo", "get-repo", "restore-repo", "verify-repo"]) {
    const n = el(id);
    if (n) n.value = p;
  }
  // Update the visible path field.
  const pathEl = el("recover-backup-path");
  if (pathEl) pathEl.value = p;
  // Show the confirmed path footer and enable the "Find snapshots" button.
  const foot = el("recover-s1-foot");
  const pathDisplay = el("recover-s1-path-display");
  const nextBtn = el("recover-s1-next");
  if (pathDisplay) pathDisplay.textContent = p;
  if (foot) foot.classList.remove("hidden");
  if (nextBtn) nextBtn.disabled = false;
  // Show a brief confirmation popup (title can be overridden by caller).
  if (!opts || opts.silent !== true) {
    showMessage({
      kind: "ok",
      title: (opts && opts.title) || "Backup path set",
      subtitle: "Ready",
      body: `<p style="margin:0">Click <strong>Find snapshots</strong> to continue.</p>`,
    });
  }
}

/** Latest /api/v1/recovery/backups payload so the native file picker choice can be matched to a full repo path. */
let lastBackupScanResult = null;

/** Reused for pointerdown prefetch + click so USB mounts before the native file dialog opens. */
let usbBackupPrepPromise = null;

async function prepareUsbBackupsForPicker() {
  if (usbBackupPrepPromise) return usbBackupPrepPromise;
  usbBackupPrepPromise = (async () => {
    try {
      const r = await fetch("/api/v1/recovery/backups", { cache: "no-store" });
      const j = await r.json().catch(() => ({}));
      lastBackupScanResult = j && j.ok !== false ? j : null;
      await loadDriveMap();
      return j;
    } catch {
      lastBackupScanResult = null;
    } finally {
      usbBackupPrepPromise = null;
    }
  })();
  return usbBackupPrepPromise;
}

// USB prep starts on pointerdown so mount work is likely done by the time the
// user picks a file. The click handler must NOT await anything before inp.click()
// because WebKit invalidates the user-gesture token on the first async suspension.
const browseBstBtn = el("recover-btn-browse-bst");
if (browseBstBtn) {
  browseBstBtn.addEventListener("pointerdown", () => {
    void prepareUsbBackupsForPicker();
  });
}

onClick("recover-btn-browse-bst", () => {
  // kick off (or join) prep in the background - this is fire-and-forget
  void prepareUsbBackupsForPicker();

  const inp = el("recover-bst-file");
  if (!inp) {
    showMessage({
      kind: "warn",
      title: "Browse for backup",
      body: `<p style="margin:0">File picker is not available in this page build.</p>`,
    });
    return;
  }
  try {
    inp.click();
  } catch (e) {
    showMessage({
      kind: "error",
      title: "Browse for backup",
      subtitle: "File dialog blocked",
      body: `<p style="margin:0">${escapeHtml(String(e && e.message ? e.message : e))}</p>
             <p style="margin:0.65rem 0 0;color:var(--muted)">If this persists, type the backup folder manually (often under <span class="mono-inline">/media/bsafe/</span> on USB).</p>`,
    });
  }
});
onClick("recover-btn-apply-path", () => {
  applyBackupPathToTools(el("recover-backup-path")?.value.trim() || "");
});
onClick("recover-btn-clear-path", () => {
  for (const id of ["recover-backup-path", "recover-smb-share", "recover-smb-user", "recover-smb-pass",
                     "list-repo", "browse-repo", "preview-repo", "get-repo", "restore-repo", "verify-repo"]) {
    const n = el(id);
    if (n) n.value = "";
  }
  el("recover-s1-foot")?.classList.add("hidden");
});

const recoverBstFile = el("recover-bst-file");
if (recoverBstFile) {
  recoverBstFile.addEventListener("change", () => {
    const f = recoverBstFile.files?.[0];
    recoverBstFile.value = "";
    if (!f) return;
    const name = (f.name || "").trim();
    const lower = name.toLowerCase();
    const backups = Array.isArray(lastBackupScanResult && lastBackupScanResult.backups) ? lastBackupScanResult.backups : [];
    const match = backups.find((b) => {
      const bn = (b && b.name) || "";
      const bf = (b && b.file) || "";
      if (!bn && !bf) return false;
      if (bn.toLowerCase() === lower) return true;
      if (bf && (bf === name || bf.endsWith("/" + name) || bf.endsWith("\\" + name))) return true;
      return false;
    });
    if (match && match.repo) {
      applyBackupPathToTools(match.repo, { title: "Backup selected" });
      return;
    }
    showSimpleResult("recover", {
      title: "File picker",
      key: "bst-pick",
      status: "info",
      statusLabel: "Hint",
      body: `
        <p style="margin:0 0 0.3rem">Selected: <strong>${escapeHtml(name)}</strong></p>
        <p style="margin:0;color:var(--muted)">If the path was not filled automatically, open <strong>Backup path</strong> and type the folder that contains this file. On this system, USB volumes are usually under <span class="mono-inline">/media/bsafe/</span> (for example <span class="mono-inline">/media/bsafe/usb0/Backups</span>). On Windows-style paths use <span class="mono-inline">D:\\Backups</span> after drives are listed in Diagnostics. Then click <strong>Apply typed path</strong>.</p>
      `,
    });
  });
}

onClick("logs-journal", () =>
  getDiagText("/api/v1/system/journal", "System log", { panel: "logs", key: "logs/journal" }),
);

document.querySelectorAll("[data-run]").forEach((btn) => {
  btn.addEventListener("click", async () => {
    const run = btn.dataset.run;
    try {
      if (run === "browse_list_dir") {
        const bdParams = {
          repo: el("browse-repo")?.value.trim() || "",
          ...manifestParams("browse-manifest-mode", "browse-manifest", "browse-at"),
          path: el("browse-path")?.value.trim() || undefined,
        };
        // Update inline browse output area so the user sees results in context.
        const bdOut = el("recover-browse-output");
        if (bdOut) {
          bdOut.innerHTML = '<p style="margin:0;color:var(--muted)">Loading&#8230;</p>';
          try {
            const j = await postRun({ op: "browse_list_dir", params: bdParams });
            bdOut.innerHTML = "";
            if (j.ok) {
              bdOut.appendChild(renderBrowseListDirResult(j.stdout, bdParams));
            } else {
              const msg = j.error || j.stderr || j.stdout || "Browse failed";
              bdOut.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(msg)}</p>`;
            }
          } catch (err2) {
            bdOut.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(String(err2 && err2.message ? err2.message : err2))}</p>`;
          }
        } else {
          await runCli("browse_list_dir", bdParams);
        }
      } else if (run === "get") {
        await runCli("get", {
          repo: el("get-repo")?.value.trim() || "",
          ...manifestParams("get-manifest-mode", "get-manifest", "get-at"),
          path: el("get-path")?.value.trim() || "",
          out: el("get-out")?.value.trim() || "",
          password: el("get-pw")?.value || undefined,
          best_effort: el("get-best")?.checked,
        });
      } else if (run === "restore") {
        const erase = el("restore-erase")?.checked;
        const confirmErase = el("restore-erase-confirm")?.checked;
        const workersRaw = el("restore-workers")?.value.trim() || "";
        const params = {
          repo: el("restore-repo")?.value.trim() || "",
          ...manifestParams("restore-manifest-mode", "restore-manifest", "restore-at"),
          out: el("restore-out")?.value.trim() || "",
          password: el("restore-pw")?.value || undefined,
          best_effort: el("restore-best")?.checked,
          out_size: el("restore-out-size")?.value.trim() || undefined,
          extra_free: el("restore-extra-free")?.value.trim() || undefined,
          restore_workers: workersRaw ? parseInt(workersRaw, 10) : undefined,
          restore_pack_order: el("restore-pack-order")?.checked,
          erase_disk: erase,
          confirm_erase: confirmErase,
        };
        await runCli("restore", params);
      } else if (run === "verify") {
        await runCli("verify", {
          repo: el("verify-repo")?.value.trim() || "",
          ...manifestParams("verify-manifest-mode", "verify-manifest", "verify-at"),
          quick: el("verify-quick")?.checked,
          check_seal: el("verify-seal")?.checked,
          password: el("verify-pw")?.value || undefined,
        });
      }
    } catch (err) {
      showMessage({
        kind: "error",
        title: opTitle(run || "Operation"),
        subtitle: "Request failed",
        body: `<p style="margin:0">${escapeHtml(String(err && err.message ? err.message : err))}</p>`,
      });
    }
  });
});
/** Pull a diagnostic blob from the recovery API and show it in a panel-local
 *  result card. Long blobs (journal, lsblk JSON) get a "Show full text" button
 *  that reopens the body in the central modal so the inline card stays small.
 */
/** Show a diagnostic blob from the API in the central info-dialog modal so
 *  each result is a clean full-screen view rather than a card stacking at the
 *  bottom of the panel.
 */
async function getDiagText(url, label, opts) {
  void opts;
  // Show "Loading…" immediately in the modal.
  const wrap = document.createElement("div");
  wrap.innerHTML = `<p style="margin:0;color:var(--muted)">Loading…</p>`;
  showInfoDialog(label, wrap);
  try {
    const r = await fetch(url);
    const j = await r.json().catch(() => ({}));
    const text = j.stdout || j.stderr || j.error || (r.ok ? JSON.stringify(j, null, 2) : `HTTP ${r.status}`);
    const safe = scrubRecoveryConsoleUrls(applyWindowsPathVisual(String(text)));
    if (r.ok && safe.trim()) {
      const body = buildLargeTextBody(label, safe);
      const dlgBody = el("info-dialog-body");
      if (dlgBody) {
        dlgBody.innerHTML = "";
        dlgBody.appendChild(body);
      }
    } else if (r.ok) {
      const dlgBody = el("info-dialog-body");
      if (dlgBody) dlgBody.innerHTML = `<p style="margin:0;color:var(--muted)">No output.</p>`;
    } else {
      const dlgBody = el("info-dialog-body");
      if (dlgBody) dlgBody.innerHTML = `<p style="margin:0;color:var(--error,#f87171)">${escapeHtml(safe)}</p>`;
    }
  } catch (e) {
    const dlgBody = el("info-dialog-body");
    if (dlgBody) dlgBody.innerHTML = renderErrorBlock(String(e)).outerHTML || `<p style="margin:0">${escapeHtml(String(e))}</p>`;
  }
}

function buildLargeTextBody(label, text) {
  const wrap = document.createElement("div");
  const lines = text.split("\n");
  const PREVIEW = 40;
  if (lines.length <= PREVIEW + 6) {
    const pre = document.createElement("pre");
    pre.className = "mono-block mono-block--scaled";
    pre.style.fontSize = "0.8rem";
    pre.textContent = text;
    wrap.appendChild(pre);
    return wrap;
  }
  // Long output: show last N lines (most recent journal/log messages first
  // visually) plus a button to open the full content in the modal.
  const tail = lines.slice(-PREVIEW).join("\n");
  const summary = document.createElement("p");
  summary.style.cssText = "margin:0 0 0.4rem;color:var(--muted);font-size:0.82rem;";
  summary.textContent = `Showing the last ${PREVIEW} of ${lines.length} lines.`;
  wrap.appendChild(summary);

  const pre = document.createElement("pre");
  pre.className = "mono-block mono-block--scaled";
  pre.style.fontSize = "0.78rem";
  pre.textContent = tail;
  wrap.appendChild(pre);

  const btn = document.createElement("button");
  btn.type = "button";
  btn.className = "btn ghost small";
  btn.style.marginTop = "0.5rem";
  btn.textContent = `Show full ${lines.length}-line output`;
  btn.addEventListener("click", () => {
    const full = document.createElement("pre");
    full.textContent = text;
    showInfoDialog(label, full);
  });
  wrap.appendChild(btn);
  return wrap;
}

function onClick(id, fn) {
  const n = el(id);
  if (n) n.addEventListener("click", fn);
}

onClick("diag-lsblk", () =>
  getDiagText("/api/v1/system/lsblk", "Raw disk JSON (lsblk)", { panel: "diagnostics", key: "diag/lsblk" }),
);
onClick("diag-ip", () => loadIpPanel());
onClick("diag-wifi", () =>
  getDiagText("/api/v1/system/wifi", "Wi-Fi / iwd status", { panel: "diagnostics", key: "diag/wifi" }),
);
onClick("diag-journal", () =>
  getDiagText("/api/v1/system/journal", "System log (advanced)", { panel: "diagnostics", key: "diag/journal" }),
);
onClick("net-wifi-scan", () => void loadWifiNetworks(true));
onClick("net-wifi-disconnect", () => void disconnectWifiNetwork());
onClick("net-open-diagnostics-ip", () => {
  showTab("diagnostics");
  diagLoaded = true;
  void loadIpPanel();
});
onClick("net-wifi-dialog-cancel", () => {
  const d = el("net-wifi-dialog");
  if (d && typeof d.close === "function") d.close();
  netWifiPendingSsid = "";
  netWifiPendingSecure = false;
});
onClick("net-wifi-dialog-go", () => void submitWifiPassDialog());

const netWifiList = el("net-wifi-list");
if (netWifiList) {
  netWifiList.addEventListener("click", (e) => {
    const btn = e.target.closest("button[data-wifi-ssid]");
    if (!btn) return;
    const ssid = btn.dataset.wifiSsid || "";
    if (!ssid) return;
    const open = btn.dataset.wifiOpen === "1";
    netWifiPendingSsid = ssid;
    netWifiPendingSecure = !open;
    openWifiPassDialog(ssid, !open);
  });
}

const netWifiPw = el("net-wifi-dialog-pw");
if (netWifiPw) {
  netWifiPw.addEventListener("keydown", (e) => {
    if (e.key === "Enter") {
      e.preventDefault();
      void submitWifiPassDialog();
    }
  });
}

const diagRefresh = el("diag-refresh");
if (diagRefresh) {
  diagRefresh.addEventListener("click", () => {
    diagLoaded = true;
    loadDiagnosticsPanels();
  });
}

onClick("about-version", async () => {
  await runCli("version", {});
});
onClick("about-help", async () => {
  await runCli("help", {});
});

// (out-clear removed: per-card Dismiss buttons replace the global Clear.)

/**
 * showConfirm(message) -> Promise<boolean>
 * Replaces window.confirm() so the WebKit kiosk never shows the native
 * "JavaScript - …" title bar. Resolves true (OK) or false (Cancel/Escape).
 */
function showConfirm(message) {
  return new Promise((resolve) => {
    const dlg = document.getElementById("confirm-dialog");
    const msg = document.getElementById("confirm-dialog-msg");
    const okBtn = document.getElementById("confirm-dialog-ok");
    const cancelBtn = document.getElementById("confirm-dialog-cancel");

    msg.textContent = message;
    dlg.showModal();

    function finish(result) {
      dlg.close();
      okBtn.removeEventListener("click", onOk);
      cancelBtn.removeEventListener("click", onCancel);
      dlg.removeEventListener("cancel", onNativeCancel);
      resolve(result);
    }
    function onOk() { finish(true); }
    function onCancel() { finish(false); }
    function onNativeCancel(e) { e.preventDefault(); finish(false); }

    okBtn.addEventListener("click", onOk);
    cancelBtn.addEventListener("click", onCancel);
    dlg.addEventListener("cancel", onNativeCancel);
  });
}

/** Full-screen solid overlay so the UI does not flash extra browser windows during halt/reboot. */
function showShutdownOverlay(message) {
  if (document.getElementById("bsafe-shutdown-overlay")) return;
  const o = document.createElement("div");
  o.id = "bsafe-shutdown-overlay";
  o.setAttribute("role", "status");
  o.setAttribute("aria-live", "polite");
  Object.assign(o.style, {
    position: "fixed",
    inset: "0",
    zIndex: "2147483647",
    background: "#101224",
    color: "#e8edf5",
    display: "flex",
    alignItems: "center",
    justifyContent: "center",
    font: "600 18px system-ui,Segoe UI,sans-serif",
    textAlign: "center",
    padding: "1.5rem",
  });
  o.textContent = message;
  document.body.appendChild(o);
}

el("btn-off").addEventListener("click", async () => {
  if (!await showConfirm("Shut down this computer?")) return;
  showShutdownOverlay("Shutting down…");
  try {
    await postRun({ op: "poweroff" });
  } catch {
    /* still halting; avoid surfacing fetch errors over the overlay */
  }
});

el("btn-reboot").addEventListener("click", async () => {
  if (!await showConfirm("Restart this computer?")) return;
  showShutdownOverlay("Restarting…");
  try {
    await postRun({ op: "reboot" });
  } catch {
    /* same as poweroff */
  }
});

/** Remove first-run overlay once the API answers (Linux boot text carries driver milestones). */
async function dismissStartupOverlay() {
  const ov = document.getElementById("bsafe-startup-overlay");
  if (!ov) return;
  const deadline = Date.now() + 15000;
  let ok = false;
  while (Date.now() < deadline) {
    try {
      const r = await fetch("/api/health", { cache: "no-store" });
      if (r.ok) {
        ok = true;
        break;
      }
    } catch {
      /* retry */
    }
    await new Promise((res) => setTimeout(res, 280));
  }
  try {
    await loadDriveMap();
  } catch {
    /* ignore */
  }
  if (!ok) {
    const hint = ov.querySelector(".startup-overlay__hint");
    if (hint) hint.textContent = "Recovery API is slow; you can still use the tabs below.";
  }
  ov.classList.add("startup-overlay--hide");
  setTimeout(() => {
    try {
      ov.remove();
    } catch {
      /* ignore */
    }
  }, 400);
}

/* =====================================================================
 * Inline command-line console (Command line tab). Alt+F1 is blocked on
 * this image so the operator cannot drop to a TTY; this widget streams
 * `bsafe-recovery` invocations via /api/v1/cli-stream and renders the
 * output as a terminal-like scrollback.
 * ===================================================================== */

const cliState = {
  /** @type {string[]} */
  history: [],
  /** @type {number} index when navigating with up/down (-1 = at fresh prompt) */
  historyCursor: -1,
  /** @type {AbortController | null} */
  inflight: null,
};

const CLI_HISTORY_KEY = "bsafe.cli.history";
const CLI_HISTORY_MAX = 50;

function cliLoadHistory() {
  try {
    const raw = window.localStorage?.getItem(CLI_HISTORY_KEY);
    if (!raw) return;
    const arr = JSON.parse(raw);
    if (Array.isArray(arr)) {
      cliState.history = arr.filter((s) => typeof s === "string" && s.trim()).slice(-CLI_HISTORY_MAX);
    }
  } catch {
    /* ignore */
  }
}

function cliSaveHistory() {
  try {
    window.localStorage?.setItem(CLI_HISTORY_KEY, JSON.stringify(cliState.history.slice(-CLI_HISTORY_MAX)));
  } catch {
    /* ignore (private mode etc.) */
  }
}

function cliPushHistory(cmd) {
  if (!cmd) return;
  // Drop duplicates of the immediately previous entry; otherwise keep order.
  if (cliState.history[cliState.history.length - 1] === cmd) {
    cliState.historyCursor = -1;
    return;
  }
  cliState.history.push(cmd);
  if (cliState.history.length > CLI_HISTORY_MAX) {
    cliState.history.splice(0, cliState.history.length - CLI_HISTORY_MAX);
  }
  cliState.historyCursor = -1;
  cliSaveHistory();
}

function cliSetStatus(state, text) {
  const s = el("cli-status");
  if (!s) return;
  s.dataset.cliState = state || "";
  s.textContent = text;
}

function cliScrollToBottom() {
  const sc = el("cli-scroll");
  if (sc) sc.scrollTop = sc.scrollHeight;
}

function cliAppendBlock(commandText) {
  const sc = el("cli-scroll");
  if (!sc) return null;
  const block = document.createElement("div");
  block.className = "cli-block";
  block.innerHTML = `
    <div class="cli-block__cmd"></div>
    <div class="cli-block__out" hidden></div>
    <div class="cli-block__foot" hidden></div>
  `;
  block.querySelector(".cli-block__cmd").textContent = commandText;
  sc.appendChild(block);
  cliScrollToBottom();
  const outEl = block.querySelector(".cli-block__out");
  const footEl = block.querySelector(".cli-block__foot");
  let appended = false;
  let outBuf = "";
  let flushTimer = null;
  const flushNow = () => {
    flushTimer = null;
    if (!outBuf) return;
    if (!appended) {
      outEl.hidden = false;
      appended = true;
    }
    outEl.textContent += outBuf;
    outBuf = "";
    cliScrollToBottom();
  };
  return {
    block,
    appendLine(text) {
      outBuf += text + "\n";
      if (flushTimer == null) {
        flushTimer = window.setTimeout(flushNow, 60);
      }
    },
    finish(state, footText) {
      if (flushTimer != null) {
        clearTimeout(flushTimer);
        flushNow();
      }
      block.classList.add(`cli-block--${state}`);
      footEl.textContent = footText;
      footEl.hidden = false;
      cliScrollToBottom();
    },
  };
}

function cliClearScrollback() {
  const sc = el("cli-scroll");
  if (sc) sc.innerHTML = "";
}

function cliSetRunning(isRunning) {
  const input = el("cli-input");
  const run = el("cli-run");
  const cancel = el("cli-cancel");
  if (input) input.disabled = isRunning;
  if (run) run.disabled = isRunning;
  if (cancel) cancel.classList.toggle("hidden", !isRunning);
  if (!isRunning && input) input.focus();
}

async function cliRunCommand(rawCommand) {
  const command = (rawCommand || "").trim();
  if (!command) return;
  if (cliState.inflight) return;

  cliPushHistory(command);
  const block = cliAppendBlock(command);
  if (!block) return;

  const controller = new AbortController();
  cliState.inflight = controller;
  cliSetRunning(true);
  cliSetStatus("running", `Running: ${command}`);

  const started = Date.now();
  let lastCode = null;

  const result = await postRunStream(
    { command },
    (msg) => {
      if (!msg || typeof msg !== "object") return;
      if (msg.event === "line") {
        const text = msg.text == null ? "" : String(msg.text);
        block.appendLine(text);
        return;
      }
      if (msg.event === "done") {
        if (typeof msg.code === "number") lastCode = msg.code;
      }
    },
    { url: "/api/v1/cli-stream", signal: controller.signal },
  );

  const elapsed = (Date.now() - started) / 1000;
  cliState.inflight = null;
  cliSetRunning(false);

  if (result.cancelled) {
    block.finish("cancel", `[cancelled after ${elapsed.toFixed(1)} s]`);
    cliSetStatus("error", "Cancelled.");
    return;
  }
  if (result.error && !result.argv) {
    block.appendLine(String(result.error));
    block.finish("error", `[error after ${elapsed.toFixed(1)} s]`);
    cliSetStatus("error", String(result.error));
    return;
  }
  const code = lastCode != null ? lastCode : result.code;
  const ok = !!result.ok;
  if (ok) {
    block.finish("ok", `[exit 0 in ${elapsed.toFixed(1)} s]`);
    cliSetStatus("ok", `Done in ${elapsed.toFixed(1)} s.`);
  } else {
    block.finish("error", `[exit ${code ?? "?"} in ${elapsed.toFixed(1)} s]`);
    cliSetStatus("error", `Failed (exit ${code ?? "?"}).`);
  }
}

function cliCancelInflight() {
  const c = cliState.inflight;
  if (!c) return;
  try { c.abort(); } catch { /* ignore */ }
}

function cliWire() {
  const form = el("cli-form");
  const input = el("cli-input");
  if (!form || !input) return;

  cliLoadHistory();

  form.addEventListener("submit", (e) => {
    e.preventDefault();
    const text = input.value;
    input.value = "";
    void cliRunCommand(text);
  });

  input.addEventListener("keydown", (e) => {
    if (e.key === "ArrowUp") {
      if (cliState.history.length === 0) return;
      e.preventDefault();
      if (cliState.historyCursor === -1) {
        cliState.historyCursor = cliState.history.length - 1;
      } else if (cliState.historyCursor > 0) {
        cliState.historyCursor -= 1;
      }
      input.value = cliState.history[cliState.historyCursor] || "";
      // Move caret to end on next tick so the user can keep editing.
      window.setTimeout(() => input.setSelectionRange(input.value.length, input.value.length), 0);
    } else if (e.key === "ArrowDown") {
      if (cliState.history.length === 0) return;
      e.preventDefault();
      if (cliState.historyCursor === -1) return;
      if (cliState.historyCursor < cliState.history.length - 1) {
        cliState.historyCursor += 1;
        input.value = cliState.history[cliState.historyCursor] || "";
      } else {
        cliState.historyCursor = -1;
        input.value = "";
      }
      window.setTimeout(() => input.setSelectionRange(input.value.length, input.value.length), 0);
    } else if (e.key === "Escape") {
      // Esc clears the prompt without losing focus.
      input.value = "";
      cliState.historyCursor = -1;
    }
  });

  onClick("cli-cancel", () => cliCancelInflight());
  onClick("cli-clear", () => cliClearScrollback());

  // Example chips: insert into prompt and focus so the operator can edit before running.
  const examples = el("cli-examples");
  if (examples) {
    examples.addEventListener("click", (e) => {
      const target = e.target;
      if (!(target instanceof HTMLElement)) return;
      const btn = target.closest("button[data-cli-example]");
      if (!btn) return;
      const cmd = btn.getAttribute("data-cli-example") || "";
      input.value = cmd;
      input.focus();
      input.setSelectionRange(input.value.length, input.value.length);
    });
  }

  cliSetStatus("", "Idle");
}

cliWire();

showTab("recover");
void dismissStartupOverlay();
loadDriveMap();
