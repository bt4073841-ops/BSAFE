/* global fetch */

const API = "/api/v1/run";

const KIOSK_ALLOWED_HOSTS = new Set(["127.0.0.1", "localhost", "::1"]);

function kioskUrlAllowed(raw) {
  if (!raw) return true;
  let u;
  try {
    u = new URL(String(raw), window.location.origin);
  } catch (_e) {
    return false;
  }
  const scheme = (u.protocol || "").toLowerCase();
  if (scheme === "about:") return (u.href || "").toLowerCase() === "about:blank";
  if (scheme !== "http:") return false;
  return KIOSK_ALLOWED_HOSTS.has((u.hostname || "").toLowerCase());
}

function installKioskNavigationGuards() {
  const block = (why, value) => {
    try {
      console.warn("BSAFE kiosk blocked navigation", why, value || "");
    } catch (_e) {}
  };

  const safeOpen = window.open?.bind(window);
  if (safeOpen) {
    try {
      window.open = function guardedOpen(url, target, features) {
        if (!kioskUrlAllowed(url)) {
          block("window.open", url);
          return null;
        }
        return safeOpen(url, target, features);
      };
    } catch (_e) {}
  }

  const safeAssign = window.location.assign?.bind(window.location);
  if (safeAssign) {
    try {
      window.location.assign = function guardedAssign(url) {
        if (!kioskUrlAllowed(url)) {
          block("location.assign", url);
          return;
        }
        return safeAssign(url);
      };
    } catch (_e) {}
  }

  const safeReplace = window.location.replace?.bind(window.location);
  if (safeReplace) {
    try {
      window.location.replace = function guardedReplace(url) {
        if (!kioskUrlAllowed(url)) {
          block("location.replace", url);
          return;
        }
        return safeReplace(url);
      };
    } catch (_e) {}
  }

  document.addEventListener(
    "click",
    (ev) => {
      const link = ev.target && ev.target.closest ? ev.target.closest("a[href]") : null;
      if (!link) return;
      const href = link.getAttribute("href") || "";
      if (!kioskUrlAllowed(href)) {
        ev.preventDefault();
        ev.stopPropagation();
        block("anchor-click", href);
      }
    },
    true
  );
}

installKioskNavigationGuards();

/**
 * When BSAFE_RECOVERY_WEB_SECRET is set on the server, POST /api/* requests must send
 * header X-BSAFE-Recovery-Token. Distros can inject window.__BSAFE_RECOVERY_WEB_TOKEN
 * or `<meta name="bsafe-recovery-api-token" content="...">` before this script loads.
 */
function recoveryMutationHeaders(base) {
  const h =
    typeof base === "object" && base !== null && !Array.isArray(base)
      ? Object.assign({}, base)
      : {};
  let tok = "";
  if (typeof window.__BSAFE_RECOVERY_WEB_TOKEN === "string")
    tok = window.__BSAFE_RECOVERY_WEB_TOKEN.trim();
  if (!tok) {
    const m = document.querySelector('meta[name="bsafe-recovery-api-token"]');
    const c = m && m.getAttribute("content");
    if (c) tok = String(c).trim();
  }
  if (tok) h["X-BSAFE-Recovery-Token"] = tok;
  return h;
}

const tabs = [
  { id: "recover", label: "Recover" },
  { id: "disks", label: "Disk tools" },
  { id: "commandline", label: "Command line" },
  { id: "network", label: "Network" },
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
/** @type {AbortController | null} */
let netWifiListAbort = null;

/** Wizard manifest state: "latest" or "manifest" */
let wizardManifestMode = "latest";
/** Wizard manifest value (filename when mode is "manifest") */
let wizardManifestValue = "";

/** Step-2 sub-screen: 0 = snapshot, 1 = browse UI or restore destination, 2 = restore confirm */
let recoverStep2Sub = 0;

/** Strip accidental paste newlines/BOM from ends; keep inner and leading/trailing spaces (matches Windows agent). */
function normalizeRecoverRepoPasswordField(s) {
  const v = String(s ?? "");
  if (!v) return "";
  return v.replace(/^[\r\n\uFEFF]+|[\r\n\uFEFF]+$/g, "");
}

/** True if the field has no non-whitespace (treat as no password). */
function recoverRepoPasswordIsEmptyish(s) {
  return !/\S/.test(s);
}

/** Mirrors step-1 and browse-step repo password inputs (and legacy #get-pw). */
function getRecoverRepoPassword() {
  const a = normalizeRecoverRepoPasswordField(el("recover-repo-pw")?.value || "");
  if (!recoverRepoPasswordIsEmptyish(a)) return a;
  const b = normalizeRecoverRepoPasswordField(el("recover-browse-repo-pw")?.value || "");
  if (!recoverRepoPasswordIsEmptyish(b)) return b;
  const c = normalizeRecoverRepoPasswordField(el("get-pw")?.value || "");
  return recoverRepoPasswordIsEmptyish(c) ? "" : c;
}

/** Escrow unlock fields for /api/v1/run (optional). */
function getRecoverEscrowApiParams() {
  const file = (el("recover-escrow-file")?.value || "").trim();
  if (!file) return {};
  const o = { recovery_escrow: file };
  const rp = normalizeRecoverRepoPasswordField(el("recover-escrow-pw")?.value || "");
  if (!recoverRepoPasswordIsEmptyish(rp)) o.recovery_password = rp;
  const bind = (el("recover-escrow-binding")?.value || "").trim().replace(/^[\r\n\uFEFF]+|[\r\n\uFEFF]+$/g, "");
  if (bind) o.escrow_binding_repo_path = bind;
  return o;
}

/** Password + optional escrow for API params (browse/get/list/verify/restore). */
function recoverCryptoApiParams() {
  const o = { ...getRecoverEscrowApiParams() };
  const pwd = getRecoverRepoPassword();
  if (pwd) o.password = pwd;
  return o;
}

/**
 * Like recoverCryptoApiParams but with an optional per-panel password override
 * (verify-pw / restore-pw) when non-empty; otherwise falls back to step-1 password.
 * @param {string} [overridePw]
 */
function recoverCryptoApiParamsWithOverride(overridePw) {
  const o = { ...getRecoverEscrowApiParams() };
  const ow = normalizeRecoverRepoPasswordField(overridePw || "");
  const pwd = !recoverRepoPasswordIsEmptyish(ow) ? ow : getRecoverRepoPassword();
  if (pwd) o.password = pwd;
  return o;
}

function syncRecoverBrowseRepoPasswordFromMain() {
  const main = el("recover-repo-pw");
  const br = el("recover-browse-repo-pw");
  if (!main || !br) return;
  br.value = main.value;
}

function wireRecoverRepoPasswordMirrors() {
  const main = el("recover-repo-pw");
  const br = el("recover-browse-repo-pw");
  const gp = el("get-pw");
  if (!main) return;
  const pushAll = () => {
    const v = main.value;
    if (gp) gp.value = v;
    if (br) br.value = v;
    recoverSessionPwSave();
  };
  main.addEventListener("input", () => pushAll());
  br?.addEventListener("input", () => {
    main.value = br.value;
    if (gp) gp.value = br.value;
    recoverSessionPwSave();
  });
}

const RECOVER_PW_SESSION_FLAG_KEY = "bsafe_remember_repo_pw_tab";
const RECOVER_PW_SESSION_VALUE_KEY = "bsafe_recover_repo_pw_tab_v1";

function recoverSessionPwClear() {
  try {
    sessionStorage?.removeItem(RECOVER_PW_SESSION_FLAG_KEY);
    sessionStorage?.removeItem(RECOVER_PW_SESSION_VALUE_KEY);
  } catch {
    /* ignore */
  }
}

function recoverSessionPwSave() {
  const cb = el("recover-repo-pw-remember-session");
  if (!cb?.checked) return;
  try {
    sessionStorage?.setItem(RECOVER_PW_SESSION_FLAG_KEY, "1");
    const pwd = getRecoverRepoPassword();
    if (!recoverRepoPasswordIsEmptyish(pwd)) sessionStorage?.setItem(RECOVER_PW_SESSION_VALUE_KEY, pwd);
    else sessionStorage?.removeItem(RECOVER_PW_SESSION_VALUE_KEY);
  } catch {
    /* ignore */
  }
}

/** Restore checkbox + mirrored fields from tab sessionStorage (encrypted recovery UX). */
function recoverSessionPwApplyStored() {
  const cb = el("recover-repo-pw-remember-session");
  if (!cb || typeof sessionStorage === "undefined") return;
  try {
    if (sessionStorage.getItem(RECOVER_PW_SESSION_FLAG_KEY) !== "1") return;
    cb.checked = true;
    const raw = sessionStorage.getItem(RECOVER_PW_SESSION_VALUE_KEY) || "";
    if (recoverRepoPasswordIsEmptyish(raw)) return;
    const main = el("recover-repo-pw");
    const br = el("recover-browse-repo-pw");
    const gp = el("get-pw");
    if (main) main.value = raw;
    if (br) br.value = raw;
    if (gp) gp.value = raw;
  } catch {
    /* ignore */
  }
}

function wireRecoverRepoPasswordSessionOpt() {
  const cb = el("recover-repo-pw-remember-session");
  if (!cb) return;
  cb.addEventListener("change", () => {
    if (!cb.checked) recoverSessionPwClear();
    else recoverSessionPwSave();
  });
}

/** Guards double-submit while `recoverWizGoToStep2` is in flight */
let recoverWizGoToStep2Busy = false;

/** Invalidates in-flight `loadSnapshotList` results when a newer load starts */
let recoverSnapshotLoadGen = 0;

/** Invalidates in-flight `loadRecoverBdmVolumesForBrowse` when selection changes */
let recoverBdmVolFetchGen = 0;

function recoverGoBackupPathStep() {
  recoverWizGoToStep2Busy = false;
  el("recover-step-2")?.classList.add("hidden");
  el("recover-step-1")?.classList.remove("hidden");
  recoverStep2Sub = 0;
  const flowLabel =
    recoverFlowKind === "baremetal" ? "Bare metal recovery"
    : recoverFlowKind === "image" ? "Restore to image"
    : "Browse files";
  const s1Title = el("recover-s1-title");
  if (s1Title) s1Title.textContent = "Backup location";
  const crumb = el("recoverCrumb");
  if (crumb) {
    crumb.innerHTML =
      `<button type="button" class="bc-link" id="recover-crumb-home">Recover</button>` +
      `<span class="bc-sep">&gt;</span><span class="bc-current">${escapeHtml(flowLabel)}</span>`;
  }
}

function recoverFillRestoreSummary() {
  const box = el("recover-restore-summary");
  if (!box) return;
  const repo = el("recover-s2-path")?.textContent?.trim() || "";
  const snap = el("recover-use-latest")?.checked
    ? "Latest snapshot"
    : (wizardManifestValue || el("recover-manifest-val")?.value || "").trim() || "(not set)";
  const out = (el("restore-out")?.value || "").trim() || "(not set)";
  const fmt = (el("restore-format")?.value || "").trim();
  const fmtLine = recoverFlowKind === "image" ? (fmt || "Auto from file extension") : "";
  let html = "<dl>";
  html += `<dt>Backup</dt><dd>${escapeHtml(repo)}</dd>`;
  html += `<dt>Snapshot</dt><dd>${escapeHtml(snap)}</dd>`;
  html += `<dt>Output</dt><dd>${escapeHtml(out)}</dd>`;
  if (recoverFlowKind === "image" && fmtLine) html += `<dt>Format</dt><dd>${escapeHtml(fmtLine)}</dd>`;
  if (recoverFlowKind === "baremetal") {
    const er = el("restore-erase")?.checked;
    const ok = el("restore-erase-confirm")?.checked;
    const line = er && ok ? "Both confirmations ticked" : "Review checkboxes on the previous step";
    html += `<dt>Whole disk mode</dt><dd>${escapeHtml(line)}</dd>`;
  }
  html += "</dl>";
  box.innerHTML = html;
}

function recoverSyncStep2Nav() {
  const back = el("recover-s2-nav-back");
  const next = el("recover-s2-nav-next");
  const rest = el("recover-s2-nav-restore");
  if (!back || !next || !rest) return;
  rest.classList.add("hidden");
  next.classList.remove("hidden");
  if (recoverFlowKind === "browse") {
    back.textContent = recoverStep2Sub === 0 ? "« Backup location" : "« Snapshot";
    next.textContent = "Next";
    if (recoverStep2Sub !== 0) next.classList.add("hidden");
  } else if (recoverFlowKind === "image" || recoverFlowKind === "baremetal") {
    if (recoverStep2Sub === 0) {
      back.textContent = "« Backup location";
      next.textContent = "Next";
    } else if (recoverStep2Sub === 1) {
      back.textContent = "« Snapshot";
      next.textContent = "Next";
    } else {
      back.textContent = "« Destination";
      next.classList.add("hidden");
      rest.classList.remove("hidden");
    }
  }
}

function recoverValidateSnapshotForNext() {
  if (recoverIsWholeDiskManifestSelection()) {
    recoverWarnPickVolumeFromDiskSnapshot();
    return false;
  }
  const useLatest = el("recover-use-latest")?.checked;
  if (!useLatest) {
    const v = (wizardManifestValue || el("recover-manifest-val")?.value || "").trim();
    if (!v) {
      showMessage({
        kind: "warn",
        title: "Snapshot needed",
        subtitle: "Pick a row or use latest",
        body: '<p style="margin:0">Select a row in the table, turn on <strong>Use the latest snapshot</strong>, or type a manifest file name.</p>',
      });
      return false;
    }
  }
  return true;
}

function recoverValidateRestoreDestForNext() {
  const outVal = (el("restore-out")?.value || "").trim();
  if (!outVal) {
    showMessage({
      kind: "warn",
      title: "Destination needed",
      body: '<p style="margin:0">Enter the output file path, or for bare metal pick a disk row first.</p>',
    });
    return false;
  }
  const looksLikeBlockDev = /^\/dev\//.test(outVal);
  const erase = el("restore-erase")?.checked;
  const confirmErase = el("restore-erase-confirm")?.checked;
  if (recoverFlowKind === "baremetal" && looksLikeBlockDev && !(erase && confirmErase)) {
    showMessage({
      kind: "warn",
      title: "Confirmation needed",
      body: '<p style="margin:0">For a <span class="mono-inline">/dev/...</span> target, tick <strong>both</strong> whole-disk checkboxes before continuing.</p>',
    });
    return false;
  }
  return true;
}

function recoverSetStep2Sub(n) {
  recoverStep2Sub = n;
  const snap = el("recover-sub-snap");
  const br = el("recover-sub-browse-ui");
  const rDest = el("recover-sub-restore-dest");
  const rFin = el("recover-sub-restore-final");
  if (snap) snap.classList.toggle("hidden", n !== 0);
  if (br) br.classList.toggle("hidden", recoverFlowKind !== "browse" || n !== 1);
  if (rDest)
    rDest.classList.toggle("hidden", (recoverFlowKind !== "image" && recoverFlowKind !== "baremetal") || n !== 1);
  if (rFin)
    rFin.classList.toggle("hidden", (recoverFlowKind !== "image" && recoverFlowKind !== "baremetal") || n !== 2);

  const s2back = el("recover-s2-back");
  if (s2back) s2back.classList.toggle("hidden", n !== 0);

  if (recoverFlowKind === "browse" && n === 1) syncRecoverBrowseRepoPasswordFromMain();

  if (recoverFlowKind === "baremetal" && n === 1) void loadRestoreDiskPicker();
  if ((recoverFlowKind === "image" || recoverFlowKind === "baremetal") && n === 2) recoverFillRestoreSummary();

  const t = el("recover-s2-title");
  if (t && recoverFlowKind === "browse") {
    t.textContent = n === 0 ? "Choose snapshot" : "Browse and extract";
  } else if (t && (recoverFlowKind === "image" || recoverFlowKind === "baremetal")) {
    if (n === 0) t.textContent = "Choose snapshot";
    else if (n === 1) t.textContent = recoverFlowKind === "baremetal" ? "Destination" : "Destination file";
    else t.textContent = "Confirm restore";
  }

  recoverSyncStep2Nav();
}

function recoverStep2TryAdvanceNext() {
  if (recoverFlowKind === "browse") {
    if (recoverStep2Sub === 0) {
      if (!recoverValidateSnapshotForNext()) return;
      recoverSetStep2Sub(1);
      primeBrowseOutputForSelection();
    }
    return;
  }
  if (recoverFlowKind === "image" || recoverFlowKind === "baremetal") {
    if (recoverStep2Sub === 0) {
      if (!recoverValidateSnapshotForNext()) return;
      recoverSetStep2Sub(1);
    } else if (recoverStep2Sub === 1) {
      if (!recoverValidateRestoreDestForNext()) return;
      recoverSetStep2Sub(2);
    }
  }
}

function recoverStep2NavBack() {
  if (recoverFlowKind === "browse") {
    if (recoverStep2Sub <= 0) recoverGoBackupPathStep();
    else recoverSetStep2Sub(0);
    return;
  }
  if (recoverFlowKind === "image" || recoverFlowKind === "baremetal") {
    if (recoverStep2Sub <= 0) recoverGoBackupPathStep();
    else recoverSetStep2Sub(recoverStep2Sub - 1);
  }
}

function recoveryShowHome() {
  recoverWizGoToStep2Busy = false;
  recoverFlowKind = null;
  wizardManifestMode = "latest";
  wizardManifestValue = "";
  recoverStep2Sub = 0;
  const home = el("recover-view-home");
  const work = el("recover-view-work");
  if (home) home.classList.remove("hidden");
  if (work) work.classList.add("hidden");
  el("recover-step-1")?.classList.remove("hidden");
  el("recover-step-2")?.classList.add("hidden");
  el("recover-s1-foot")?.classList.add("hidden");
  el("recover-bdm-vol-panel")?.classList.add("hidden");
  const crumb = el("recoverCrumb");
  if (crumb) crumb.innerHTML = '<span class="bc-current">Recover</span>';
}

/** @param {"browse"|"image"|"baremetal"} kind */
function recoveryShowWork(kind) {
  if (kind !== "browse" && kind !== "image" && kind !== "baremetal") return;
  recoverWizGoToStep2Busy = false;
  recoverFlowKind = kind;
  wizardManifestMode = "latest";
  wizardManifestValue = "";
  recoverStep2Sub = 0;
  const home = el("recover-view-home");
  const work = el("recover-view-work");
  if (home) home.classList.add("hidden");
  if (work) work.classList.remove("hidden");
  el("recover-step-1")?.classList.remove("hidden");
  el("recover-step-2")?.classList.add("hidden");
  // Fresh flow: require "Use this path" again before Find snapshots is enabled.
  el("recover-s1-foot")?.classList.add("hidden");
  const nextFresh = el("recover-s1-next");
  if (nextFresh) nextFresh.disabled = true;
  const flowLabel =
    kind === "baremetal" ? "Bare metal recovery" : kind === "image" ? "Restore to image" : "Browse files";
  const s1Title = el("recover-s1-title");
  if (s1Title) s1Title.textContent = "Backup location";
  const crumb = el("recoverCrumb");
  if (crumb) {
    crumb.innerHTML =
      `<button type="button" class="bc-link" id="recover-crumb-home">Recover</button>` +
      `<span class="bc-sep">&gt;</span><span class="bc-current">${escapeHtml(flowLabel)}</span>`;
  }
  el("recover-bdm-vol-panel")?.classList.add("hidden");
  void fbLoadSources();
}

/** Advance from step 1 to step 2: show the right action form and auto-load snapshots. */
async function recoverWizGoToStep2() {
  if (recoverWizGoToStep2Busy) return;
  const repo = el("recover-backup-path")?.value.trim() || "";
  if (!repo) {
    showMessage({
      kind: "warn",
      title: "Backup path needed",
      body: '<p style="margin:0">Enter or browse for a backup path before continuing.</p>',
    });
    return;
  }
  recoverWizGoToStep2Busy = true;
  el("recover-step-1")?.classList.add("hidden");
  el("recover-step-2")?.classList.remove("hidden");

  // Show the backup path in step-2 header bar.
  const pathDisplay = el("recover-s2-path");
  if (pathDisplay) pathDisplay.textContent = repo;

  const restoreTitle = el("recover-restore-form-title");
  if (restoreTitle)
    restoreTitle.textContent =
      recoverFlowKind === "baremetal" ? "Target disk and output path" : "Output file and format";
  el("recover-baremetal-callout")?.classList.toggle("hidden", recoverFlowKind !== "baremetal");
  el("recover-image-callout")?.classList.toggle("hidden", recoverFlowKind !== "image");
  el("restore-danger-zone")?.classList.toggle("hidden", recoverFlowKind !== "baremetal");
  el("restore-format-row")?.classList.toggle("hidden", recoverFlowKind !== "image");
  // Only clear the format dropdown when the user switches AWAY from image
  // mode (so a leftover "vhdx" doesn't silently leak into a bare-metal
  // restore - the server would reject /dev/... + vhdx anyway, but resetting
  // here gives a clear default). Re-entering image mode after a Back/Next
  // round trip preserves the user's previous format choice.
  const fmtSel = el("restore-format");
  if (fmtSel && recoverFlowKind !== "image") fmtSel.value = "";
  const diskPickerSection = el("restore-disk-picker-section");
  if (diskPickerSection) {
    diskPickerSection.classList.toggle("hidden", recoverFlowKind !== "baremetal");
  }
  // Update the output field label and placeholder to match the current flow.
  const outLabel = document.querySelector('label[for="restore-out"]');
  const outInput = el("restore-out");
  if (outLabel) outLabel.textContent = recoverFlowKind === "baremetal" ? "Target disk (auto-filled above)" : "Output file path";
  if (outInput) outInput.placeholder = recoverFlowKind === "baremetal" ? "/dev/sda" : "/mnt/backup/restored.img";
  // Clear stale values from any previous use of this form.
  if (outInput) outInput.value = "";
  const cbErase = el("restore-erase");
  if (cbErase) cbErase.checked = false;
  const cbConfirm = el("restore-erase-confirm");
  if (cbConfirm) cbConfirm.checked = false;

  // The step-1 #recover-repo-pw input holds the canonical repo password.
  // Every operation's params builder consults it via a fallback after its
  // own (hidden or visible) per-operation field, so we don't need to copy
  // the value anywhere. The visible per-operation overrides (restore-pw,
  // verify-pw) deliberately stay empty so the operator can type a one-off
  // value if they want to verify with a different key.

  // Sync wizard manifest checkbox.
  const useLatestCb = el("recover-use-latest");
  if (useLatestCb) useLatestCb.checked = wizardManifestMode === "latest";
  el("recover-manifest-row")?.classList.toggle("hidden", wizardManifestMode === "latest");
  if (recoverFlowKind !== "browse") el("recover-bdm-vol-panel")?.classList.add("hidden");
  else if (wizardManifestMode !== "latest" && /\.bdm$/i.test((wizardManifestValue || "").trim())) {
    void loadRecoverBdmVolumesForBrowse(wizardManifestValue.trim());
  }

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
  }

  try {
    await loadSnapshotList(repo);
    recoverSetStep2Sub(0);
  } finally {
    recoverWizGoToStep2Busy = false;
  }
}

/** Auto-run `list --repo <repo>` and render the output as clickable snapshot rows. */
async function loadSnapshotList(repo) {
  const outEl = el("recover-snap-output");
  if (!outEl) return;
  const gen = ++recoverSnapshotLoadGen;
  outEl.innerHTML = '<p style="margin:0;color:var(--muted)">Loading snapshots&#8230;</p>';
  try {
    const j = await postRun({ op: "list", params: { repo, ...recoverCryptoApiParams() } });
    if (gen !== recoverSnapshotLoadGen) return;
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
    const telemetryLooks = text.includes("ENTRY\t") || text.includes("DISK\t");
    const snaps = telemetryLooks ? parseSnapshotListTelemetry(text) : parseSnapshotListText(text);
    if (gen !== recoverSnapshotLoadGen) return;
    outEl.innerHTML = "";
    if (snaps.length > 0) {
      outEl.appendChild(telemetryLooks ? renderPeSnapshotTable(snaps) : renderSnapshotRows(snaps));
    } else if (telemetryLooks) {
      outEl.innerHTML = '<p style="margin:0;color:var(--muted)">No snapshots found in this repository.</p>';
    } else {
      const pre = document.createElement("pre");
      pre.className = "mono-block mono-block--scaled";
      pre.style.fontSize = "0.82rem";
      pre.textContent = text;
      outEl.appendChild(pre);
    }
  } catch (e) {
    if (gen !== recoverSnapshotLoadGen) return;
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

/**
 * Parse `bsafe-recovery list --list-disks --telemetry` (same machine format as WinPE recovery).
 * ENTRY = per-volume .bsm; DISK = whole-disk .bdm under repo/disks/.
 */
function parseSnapshotListTelemetry(text) {
  const results = [];
  for (const line of text.split("\n")) {
    const t = line.replace(/\r$/, "");
    if (!t) continue;
    if (t.startsWith("RESULT\t") || t.startsWith("ERROR\t") || t.startsWith("LIST_ERROR\t")) continue;
    if (t.startsWith("ENTRY\t")) {
      const parts = t.split("\t");
      if (parts.length < 9) continue;
      const file = (parts[1] || "").trim();
      if (!/\.bsm$/i.test(file)) continue;
      const ts = parts[2] || "";
      const machine = parts[3] || "";
      const volume = parts[4] || "";
      const mode = parts[5] || "";
      const fs = parts[6] || "";
      const sourceSizeRaw = parseInt(parts[7] || "0", 10) || 0;
      const backupSizeRaw = parseInt(parts[8] || "0", 10) || 0;
      results.push({
        ts,
        machine,
        volume,
        mode,
        fs,
        sourceSizeRaw,
        backupSizeRaw,
        file,
        isDisk: false,
      });
    } else if (t.startsWith("DISK\t")) {
      const parts = t.split("\t");
      if (parts.length < 8) continue;
      const file = (parts[1] || "").trim();
      if (!/\.bdm$/i.test(file)) continue;
      const ts = parts[2] || "";
      const machine = parts[3] || "";
      const volumeCount = parseInt(parts[4] || "0", 10) || 0;
      const sourceSizeRaw = parseInt(parts[5] || "0", 10) || 0;
      const volumesCsv = parts[6] || "";
      const backupSizeRaw = parseInt(parts[7] || "0", 10) || 0;
      results.push({
        ts,
        machine,
        volume: "",
        volumesCsv,
        volumeCount,
        mode: "",
        fs: "",
        sourceSizeRaw,
        backupSizeRaw,
        file,
        isDisk: true,
      });
    }
  }
  results.sort((a, b) => String(b.ts || "").localeCompare(String(a.ts || "")));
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

/** Display label for a raw volume identifier from a manifest. */
function snapshotVolumeDisplay(volume) {
  const v = String(volume || "").trim();
  if (!v) return "(unknown)";
  // Internal disk-backup volumes encode disk/partition numbers as
  // "disk0-part2" or "disk0-meta" (already filtered out by cmd_list, but
  // be defensive).
  if (/^disk\d+-/i.test(v)) return v;
  // Repo storage names volumes with leading underscores ("_C", "__System_Reserved")
  // for filesystem safety. Restore them to a friendly display form.
  return v.replace(/^_+/, "").replace(/_/g, " ");
}

/** Volume column for a row (volume .bsm or whole-disk .bdm), aligned with WinPE list text. */
function diskSnapshotVolumeLabel(s) {
  if (!s.isDisk) return snapshotVolumeDisplay(s.volume);
  const csv = (s.volumesCsv || "").trim();
  if (csv) return csv.replace(/,/g, ", ");
  const n = s.volumeCount || 0;
  return n ? `Whole disk (${n} volumes)` : "Whole disk";
}

/**
 * Select a snapshot from the list: switch off "latest", fill manifest, track whole-disk (.bdm) picks.
 * @param {{ file: string, isDisk?: boolean }} s
 * @param {HTMLElement | null} rowEl
 * @param {ParentNode | null} selectionRoot
 */
function applyRecoverSnapshotSelection(s, rowEl, selectionRoot) {
  const cb = el("recover-use-latest");
  const inp = el("recover-manifest-val");
  const manifestRow = el("recover-manifest-row");
  if (cb) {
    cb.checked = false;
    wizardManifestMode = "manifest";
  }
  if (inp) {
    inp.value = s.file;
    wizardManifestValue = s.file;
  }
  if (manifestRow) manifestRow.classList.remove("hidden");
  if (selectionRoot) {
    selectionRoot.querySelectorAll(".snap-date-row--selected, .snap-pe-row--selected").forEach((r) => {
      r.classList.remove("snap-date-row--selected", "snap-pe-row--selected");
    });
  }
  if (rowEl) {
    if (rowEl.classList.contains("snap-pe-row")) rowEl.classList.add("snap-pe-row--selected");
    else rowEl.classList.add("snap-date-row--selected");
  }
  if (recoverFlowKind === "browse" && /\.bdm$/i.test(String(s.file || "").trim())) {
    void loadRecoverBdmVolumesForBrowse(String(s.file).trim());
  } else {
    el("recover-bdm-vol-panel")?.classList.add("hidden");
  }
  if (recoverFlowKind === "browse") primeBrowseOutputForSelection();
}

/** Flat WinPE-style snapshot table (newest first). */
function renderPeSnapshotTable(snaps) {
  const wrap = document.createElement("div");
  wrap.className = "snap-pe-wrap";
  const scroll = document.createElement("div");
  scroll.className = "snap-pe-scroll";
  const table = document.createElement("table");
  table.className = "snap-pe-table data-table";
  const thead = document.createElement("thead");
  thead.innerHTML =
    "<tr><th>Date / time</th><th>Volume</th><th>Type</th><th>Source size</th><th>In repo</th><th>Machine</th><th>Manifest</th></tr>";
  const tbody = document.createElement("tbody");
  for (const s of snaps) {
    const tr = document.createElement("tr");
    tr.className = "snap-pe-row";
    tr.tabIndex = 0;
    tr.setAttribute("role", "button");
    const typeLabel = s.isDisk ? "Disk" : "Volume";
    const volLabel = diskSnapshotVolumeLabel(s);
    const src = formatSnapshotBytes(s.sourceSizeRaw) || "—";
    const bak = s.backupSizeRaw > 0 ? formatSnapshotBytes(s.backupSizeRaw) : "—";
    tr.innerHTML =
      `<td>${escapeHtml(formatSnapshotTs(s.ts))}</td>` +
      `<td>${escapeHtml(volLabel)}</td>` +
      `<td>${escapeHtml(typeLabel)}</td>` +
      `<td>${escapeHtml(src)}</td>` +
      `<td>${escapeHtml(bak)}</td>` +
      `<td>${escapeHtml((s.machine || "").trim() || "—")}</td>` +
      `<td class="snap-pe-file mono-inline" title="${escapeHtml(s.file)}">${escapeHtml(s.file)}</td>`;
    tr.addEventListener("click", () => applyRecoverSnapshotSelection(s, tr, wrap));
    tr.addEventListener("keydown", (ev) => {
      if (ev.key === "Enter" || ev.key === " ") {
        ev.preventDefault();
        applyRecoverSnapshotSelection(s, tr, wrap);
      }
    });
    tbody.appendChild(tr);
  }
  table.appendChild(thead);
  table.appendChild(tbody);
  scroll.appendChild(table);
  wrap.appendChild(scroll);
  return wrap;
}

/** Whole-disk (.bdm) selected as the active manifest (browse/get/verify need a .bsm). */
function recoverIsWholeDiskManifestSelection() {
  if (wizardManifestMode === "latest") return false;
  return /\.bdm$/i.test((wizardManifestValue || "").trim());
}

function recoverWarnPickVolumeFromDiskSnapshot() {
  showMessage({
    kind: "warn",
    title: "Whole disk snapshot",
    subtitle: "Choose a volume first",
    body: `<p style="margin:0">You selected a <strong>whole-disk</strong> snapshot. Pick one of the <strong>volume</strong> rows below, or select a volume snapshot from the table instead.</p>`,
  });
}

/** After selecting a .bdm in Browse flow, load <code>list-disk-volumes</code> and render pickable rows. */
async function loadRecoverBdmVolumesForBrowse(bdmFile) {
  const panel = el("recover-bdm-vol-panel");
  const listEl = el("recover-bdm-vol-list");
  const status = el("recover-bdm-vol-status");
  if (!panel || !listEl) return;
  const f = String(bdmFile || "").trim();
  if (recoverFlowKind !== "browse" || !/\.bdm$/i.test(f)) {
    panel.classList.add("hidden");
    return;
  }
  const gen = ++recoverBdmVolFetchGen;
  panel.classList.remove("hidden");
  status.textContent = "Loading…";
  listEl.innerHTML = "";
  const repo = (el("browse-repo")?.value || el("recover-backup-path")?.value || "").trim();
  try {
    const j = await postRun({
      op: "list_disk_volumes",
      params: { repo, disk_manifest: f, ...recoverCryptoApiParams() },
    });
    if (gen !== recoverBdmVolFetchGen) return;
    if (!j.ok) {
      status.textContent = "";
      listEl.innerHTML = `<p class="hint" style="margin:0;color:var(--error,#f87171)">${escapeHtml(String(j.error || j.stderr || j.stdout || "Failed"))}</p>`;
      return;
    }
    const lines = (j.stdout || "").split(/\r?\n/).filter((l) => l.startsWith("VOL\t"));
    if (gen !== recoverBdmVolFetchGen) return;
    if (!lines.length) {
      status.textContent = "";
      listEl.innerHTML = '<p class="hint" style="margin:0">No volume rows returned for this disk manifest.</p>';
      return;
    }
    if (gen !== recoverBdmVolFetchGen) return;
    status.textContent = "Click a row to use that volume backup.";
    listEl.innerHTML = "";
    const tbl = document.createElement("table");
    tbl.className = "data-table snap-pe-table";
    tbl.style.marginTop = "0.25rem";
    tbl.innerHTML = "<thead><tr><th>Volume</th><th>FS</th><th>Manifest</th><th>Role</th></tr></thead>";
    const tb = document.createElement("tbody");
    for (const line of lines) {
      const p = line.split("\t");
      if (p.length < 8) continue;
      const bsm = (p[1] || "").trim();
      const vol = p[2] || "";
      const fsTy = p[3] || "";
      const role = (p[4] || "").trim() || "—";
      const tr = document.createElement("tr");
      tr.className = "snap-pe-row";
      tr.tabIndex = 0;
      tr.setAttribute("role", "button");
      tr.innerHTML =
        `<td>${escapeHtml(snapshotVolumeDisplay(vol))}</td>` +
        `<td>${escapeHtml(fsTy)}</td>` +
        `<td class="mono-inline">${escapeHtml(bsm)}</td>` +
        `<td>${escapeHtml(role)}</td>`;
      const pick = () => applyRecoverInnerVolumeFromDisk(bsm);
      tr.addEventListener("click", pick);
      tr.addEventListener("keydown", (ev) => {
        if (ev.key === "Enter" || ev.key === " ") {
          ev.preventDefault();
          pick();
        }
      });
      tb.appendChild(tr);
    }
    tbl.appendChild(tb);
    listEl.appendChild(tbl);
  } catch (e) {
    if (gen !== recoverBdmVolFetchGen) return;
    status.textContent = "";
    listEl.innerHTML = `<p class="hint" style="margin:0;color:var(--error,#f87171)">${escapeHtml(String(e && e.message ? e.message : e))}</p>`;
  }
}

function applyRecoverInnerVolumeFromDisk(bsmFile) {
  const name = String(bsmFile || "").trim();
  if (!name) return;
  const inp = el("recover-manifest-val");
  if (inp) inp.value = name;
  wizardManifestValue = name;
  wizardManifestMode = "manifest";
  const cb = el("recover-use-latest");
  if (cb) cb.checked = false;
  el("recover-manifest-row")?.classList.remove("hidden");
  el("recover-bdm-vol-panel")?.classList.add("hidden");
  if (recoverFlowKind === "browse") primeBrowseOutputForSelection();
}

/**
 * Build the hierarchical snapshot picker:
 *   Disk 0 - HOSTNAME
 *     [ C: NTFS  3 ]  [ D: NTFS  3 ]  [ System NTFS  1 ]  ...
 *     - 2026-04-30  12:14   incremental   12.4 GB
 *     - 2026-04-29  03:00   incremental   12.3 GB
 *     - ...
 *
 * Snapshots are first grouped by machine (each machine becomes a "Disk N"
 * card to mirror Windows-style Disk Management), then by volume inside
 * the machine (rendered as tabs), and the volume tab body shows one row
 * per snapshot date sorted newest first. Picking a date selects the
 * manifest the same way the older flat list did, so all downstream
 * Browse / Restore / Verify wiring still works unchanged.
 */
function renderSnapshotRows(snaps) {
  // Group: machine -> Map(volume -> [snap])
  const byMachine = new Map();
  for (const s of snaps) {
    const machine = (s.machine || "").trim() || "(unknown machine)";
    const volume = (s.volume || "").trim() || "(unknown volume)";
    if (!byMachine.has(machine)) byMachine.set(machine, new Map());
    const byVol = byMachine.get(machine);
    if (!byVol.has(volume)) byVol.set(volume, []);
    byVol.get(volume).push(s);
  }

  const wrap = document.createElement("div");
  wrap.className = "snap-disk-list";

  // Stable order: alphabetical machine, then alphabetical volume.
  const machineEntries = [...byMachine.entries()].sort((a, b) => a[0].localeCompare(b[0]));
  let diskIdx = 0;
  for (const [machine, volMap] of machineEntries) {
    const card = document.createElement("section");
    card.className = "snap-disk-card";

    const head = document.createElement("header");
    head.className = "snap-disk-card__head";
    head.innerHTML =
      `<span class="snap-disk-card__num">Disk ${diskIdx}</span>` +
      `<span class="snap-disk-card__sep" aria-hidden="true">·</span>` +
      `<span class="snap-disk-card__machine">${escapeHtml(machine)}</span>`;
    card.appendChild(head);

    const tabsBar = document.createElement("div");
    tabsBar.className = "snap-vol-tabs";
    tabsBar.setAttribute("role", "tablist");
    tabsBar.setAttribute("aria-label", `Volumes on ${machine}`);

    const panelsHost = document.createElement("div");
    panelsHost.className = "snap-vol-panels";

    const volumeEntries = [...volMap.entries()].sort((a, b) => a[0].localeCompare(b[0]));
    const tabButtons = [];
    const tabPanels = [];

    volumeEntries.forEach(([volume, volSnaps], idx) => {
      // Newest snapshot first.
      volSnaps.sort((a, b) => String(b.ts || "").localeCompare(String(a.ts || "")));
      const fsLabel = (volSnaps[0]?.fs || "").toUpperCase().replace(/^-$/, "");
      const volDisplay = snapshotVolumeDisplay(volume);

      const tabId = `snap-tab-${diskIdx}-${idx}`;
      const panelId = `snap-tabpanel-${diskIdx}-${idx}`;

      const tab = document.createElement("button");
      tab.type = "button";
      tab.className = "snap-vol-tab";
      tab.id = tabId;
      tab.setAttribute("role", "tab");
      tab.setAttribute("aria-selected", idx === 0 ? "true" : "false");
      tab.setAttribute("aria-controls", panelId);
      tab.tabIndex = idx === 0 ? 0 : -1;
      tab.innerHTML =
        `<span class="snap-vol-tab__name">${escapeHtml(volDisplay)}</span>` +
        (fsLabel ? `<span class="snap-vol-tab__fs">${escapeHtml(fsLabel)}</span>` : "") +
        `<span class="snap-vol-tab__count" aria-label="${volSnaps.length} snapshot${volSnaps.length === 1 ? "" : "s"}">${volSnaps.length}</span>`;
      tabsBar.appendChild(tab);
      tabButtons.push(tab);

      const panel = document.createElement("div");
      panel.className = "snap-date-panel";
      panel.id = panelId;
      panel.setAttribute("role", "tabpanel");
      panel.setAttribute("aria-labelledby", tabId);
      panel.hidden = idx !== 0;

      const dateLead = document.createElement("p");
      dateLead.className = "snap-date-lead";
      dateLead.textContent = `Pick a date for ${volDisplay} (newest first):`;
      panel.appendChild(dateLead);

      const dateList = document.createElement("div");
      dateList.className = "snap-date-list";
      for (const s of volSnaps) {
        const row = document.createElement("button");
        row.type = "button";
        row.className = "snap-date-row";
        const tsDisplay = formatSnapshotTs(s.ts);
        const size = formatSnapshotBytes(s.sourceSizeRaw);
        const mode = (s.mode || "").replace(/^-$/, "");
        row.innerHTML =
          `<span class="snap-date-row__ts">${escapeHtml(tsDisplay)}</span>` +
          (mode ? `<span class="snap-date-row__mode">${escapeHtml(mode)}</span>` : "") +
          (size ? `<span class="snap-date-row__size">${escapeHtml(size)}</span>` : "") +
          `<span class="snap-date-row__file" title="${escapeHtml(s.file)}">${escapeHtml(s.file)}</span>`;
        row.addEventListener("click", () => {
          applyRecoverSnapshotSelection({ ...s, isDisk: false }, row, wrap);
        });
        dateList.appendChild(row);
      }
      panel.appendChild(dateList);
      panelsHost.appendChild(panel);
      tabPanels.push(panel);

      tab.addEventListener("click", () => activateVolumeTab(tabButtons, tabPanels, idx));
    });

    // Keyboard arrow-key support across volume tabs (matches WAI-ARIA pattern).
    tabsBar.addEventListener("keydown", (ev) => {
      if (ev.key !== "ArrowRight" && ev.key !== "ArrowLeft" && ev.key !== "Home" && ev.key !== "End") return;
      const current = tabButtons.findIndex((b) => b.getAttribute("aria-selected") === "true");
      if (current < 0) return;
      let next = current;
      if (ev.key === "ArrowRight") next = (current + 1) % tabButtons.length;
      else if (ev.key === "ArrowLeft") next = (current - 1 + tabButtons.length) % tabButtons.length;
      else if (ev.key === "Home") next = 0;
      else if (ev.key === "End") next = tabButtons.length - 1;
      ev.preventDefault();
      activateVolumeTab(tabButtons, tabPanels, next);
      tabButtons[next].focus();
    });

    card.appendChild(tabsBar);
    card.appendChild(panelsHost);
    wrap.appendChild(card);
    diskIdx++;
  }

  return wrap;
}

/** Show the panel for the chosen volume tab and update aria/tabindex state. */
function activateVolumeTab(tabButtons, tabPanels, targetIdx) {
  tabButtons.forEach((b, j) => {
    const active = j === targetIdx;
    b.setAttribute("aria-selected", active ? "true" : "false");
    b.tabIndex = active ? 0 : -1;
  });
  tabPanels.forEach((p, j) => { p.hidden = j !== targetIdx; });
}

/**
 * Browse flow: prime the inline output area with a friendly "snapshot
 * selected, type a password and click List directory" hint. Replaces the
 * older auto-browse-on-click path which fired `browse_list_dir`
 * immediately and, on encrypted backups, programmatically refocused the
 * password field. That focus shuffle could race with the operator's own
 * click on the password input under WebKit2GTK and leave the field
 * visually present but unresponsive to new clicks.
 *
 * Kept synchronous and side-effect-free apart from writing a couple of
 * DOM nodes the operator can ignore.
 */
function primeBrowseOutputForSelection() {
  const outEl = el("recover-browse-output");
  if (!outEl) return;
  // Reset browse-path so the eventual List directory call hits the snapshot root.
  const pathInp = el("browse-path");
  if (pathInp) pathInp.value = "";
  outEl.innerHTML =
    '<div style="margin:0;color:var(--muted);font-size:0.88rem">' +
    '<p style="margin:0 0 0.35rem 0"><strong>Snapshot selected.</strong></p>' +
    '<p style="margin:0">If the backup is <strong>encrypted</strong>, fill <strong>Encrypted backup password</strong> on this page (same as Backup location). ' +
    'Then click <strong>List directory</strong> to load the file tree. ' +
    "(For unencrypted backups leave the password empty.)</p>" +
    "</div>";
}

/**
 * When lsblk omits TYPE or uses an unexpected value, still recognise common
 * whole-disk device names at the tree root.
 * @param {Record<string, unknown>} n
 */
function recoverLooksLikePhysicalDiskRoot(n) {
  const name = String(n.name || "");
  if (!name || name.startsWith("loop")) return false;
  const t = String(n.type || "").toLowerCase();
  if (t === "disk") return true;
  if (t && t !== "disk") return false;
  return /^(sd[a-z]+|vd[a-z]+|nvme\d+n\d+|mmcblk\d+|hd[a-z]|xvd[a-z]+)$/.test(name);
}

/**
 * Load the list of physical disks from /api/v1/system/drives and render them
 * as clickable rows inside #restore-disk-picker (bare metal flow only).
 * Selecting a row populates restore-out and pre-ticks restore-erase.
 * Rows show Windows-style Disk N labels so operators can match the disk map
 * to the restore target.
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
    let disks = tree.filter((n) => (n.type || "").toLowerCase() === "disk");
    if (disks.length === 0) {
      disks = tree.filter(recoverLooksLikePhysicalDiskRoot);
    }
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

    let fallbackDiskNo = 0;
    for (const disk of disks) {
      // lsblk without -p gives short names like "sda"; ensure full /dev/ path.
      const rawName = disk.name || disk.path || "";
      if (!rawName) continue;
      const devPath = rawName.startsWith("/") ? rawName : "/dev/" + rawName;
      const mountedParts = collectMounts(disk.children);
      const isBoot = mountedParts.some((m) => m === "/" || m.startsWith("/boot"));
      const model = (disk.model || "").trim();
      const size = disk.size || "";
      const winNum = typeof disk.win_disk_number === "number" ? disk.win_disk_number : null;
      const winPrimary = String(disk.win_label_primary || "").trim();
      const winSecondary = String(disk.win_label_secondary || "").trim();
      let diskTitle;
      if (winPrimary) diskTitle = winPrimary;
      else if (winNum != null) diskTitle = `Disk ${winNum}`;
      else {
        diskTitle = `Disk ${fallbackDiskNo}`;
        fallbackDiskNo += 1;
      }

      const row = document.createElement("button");
      row.type = "button";
      row.className = "disk-picker__row";
      if (isBoot) row.classList.add("disk-picker__row--boot");
      row.dataset.dev = devPath;
      row.setAttribute(
        "aria-label",
        `Select ${diskTitle} ${devPath} for whole-disk restore`,
      );
      const subLine =
        (winSecondary && winSecondary !== "—" ? escapeHtml(winSecondary) : "") ||
        (model ? escapeHtml(model) : "");
      row.innerHTML =
        `<span class="disk-picker__icon" aria-hidden="true">${isBoot ? "&#9888;&#65039;" : "&#128189;"}</span>` +
        `<span class="disk-picker__info">` +
          `<span class="disk-picker__title-row">` +
            `<span class="disk-picker__win">${escapeHtml(diskTitle)}</span>` +
            `<span class="disk-picker__dev">${escapeHtml(devPath)}</span>` +
          `</span>` +
          (subLine ? `<span class="disk-picker__model">${subLine}</span>` : "") +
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

/**
 * Some embedded browsers attach invisible layers to sensitive fields.
 * Starting readonly and clearing it on first pointer or focus interaction
 * avoids "dead" inputs that never accept keys (same pattern as many PW flows).
 */
function wireSecretFieldInteractionFix() {
  const ids = [
    "recover-repo-pw",
    "recover-browse-repo-pw",
    "recover-escrow-pw",
    "restore-pw",
    "verify-pw",
    "fb-connect-pass",
    "recover-smb-pass",
    "recover-ftp-pass",
    "recover-http-pass",
  ];
  for (const id of ids) {
    const node = el(id);
    if (!node || !(node instanceof HTMLInputElement)) continue;
    node.setAttribute("readonly", "readonly");
    const unlock = () => {
      node.removeAttribute("readonly");
    };
    node.addEventListener("pointerdown", unlock);
    node.addEventListener("focus", unlock);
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
  disks: "disks-results",
  network: "network-results",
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
 * @param {string} panelKey  panel identifier (recover/network/...)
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
        <summary>Show technical details</summary>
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
    headers: recoveryMutationHeaders({ "Content-Type": "application/json" }),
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
      headers: recoveryMutationHeaders({ "Content-Type": "application/json" }),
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
    }
  } catch {
    drives.loaded = false;
  }
}

/** restore only: map wizard .bdm selection to --disk-manifest (WinPE parity). */
function restoreManifestParams() {
  if (recoverFlowKind != null) {
    if (wizardManifestMode === "latest") return { use_latest: true };
    const v = wizardManifestValue.trim();
    if (!v) return { use_latest: true };
    if (/\.bdm$/i.test(v)) return { disk_manifest: v };
    return { manifest: v };
  }
  // Recover wizard fields (no legacy restore-manifest / restore-at inputs in the DOM).
  if (el("recover-use-latest")?.checked) return { use_latest: true };
  const m = el("recover-manifest-val")?.value.trim() || "";
  if (!m) return { use_latest: true };
  if (/\.bdm$/i.test(m)) return { disk_manifest: m };
  return { manifest: m };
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
  list_disk_volumes: "List disk volumes",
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

async function runCli(op, params) {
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
    tableWrap.className = "table-scroll-wrap";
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

function showTab(id) {
  if (id !== "recover") {
    recoveryShowHome();
  }
  if (networkWifiPoll != null) {
    clearInterval(networkWifiPoll);
    networkWifiPoll = null;
  }
  if (id !== "network") {
    if (netWifiListAbort) {
      netWifiListAbort.abort();
      netWifiListAbort = null;
    }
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
  if (id === "disks") {
    selectedDiskIndex = null;
    void loadDiskEditor();
  }
  if (id === "network") {
    void loadIpPanel();
    void loadWifiNetworks(true);
    networkWifiPoll = setInterval(() => {
      void loadWifiNetworks(false);
      void loadIpPanel();
    }, 45000);
  }
  if (id === "about") {
    void loadAboutVersion();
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
  const ipEl = el("net-ip-panel");
  if (!ipEl) return;
  ipEl.innerHTML = '<p class="hint">Loading…</p>';
  try {
    const r = await fetch("/api/v1/system/ip-addrs");
    const j = await r.json().catch(() => ({}));
    if (j.format === "json" && Array.isArray(j.interfaces)) {
      if (j.interfaces.length === 0) {
        ipEl.innerHTML = "<p class=\"hint\">No network addresses yet.</p>";
      } else {
        const groups = new Map();
        for (const it of j.interfaces) {
          const name = String(it.interface || "unknown");
          if (!groups.has(name)) groups.set(name, []);
          groups.get(name).push(it);
        }
        ipEl.innerHTML = Array.from(groups.entries())
          .map(([name, addrs]) => {
            const first = addrs[0] || {};
            const metaRows = [
              first.mac ? ["MAC", first.mac] : null,
              first.gateway ? ["Gateway", first.gateway] : null,
            ].filter(Boolean);
            const rows = metaRows.map(([label, value]) => (
              `<div class="net-ip-row"><span class="net-ip-row__family">${escapeHtml(label)}</span><span class="net-ip-row__addr mono-inline">${escapeHtml(String(value))}</span></div>`
            )).join("") + addrs.map((it) => {
              const fam = String(it.family || "").toLowerCase() === "inet6" ? "IPv6" : "IPv4";
              const prefix = it.prefixlen == null || it.prefixlen === "" ? "" : `/${escapeHtml(String(it.prefixlen))}`;
              const subnet = String(it.subnetMask || "");
              const subnetRow = subnet
                ? `<div class="net-ip-row net-ip-row--sub"><span class="net-ip-row__family">Subnet mask</span><span class="net-ip-row__addr mono-inline">${escapeHtml(subnet)}</span></div>`
                : "";
              return `<div class="net-ip-row"><span class="net-ip-row__family">${fam}</span><span class="net-ip-row__addr mono-inline">${escapeHtml(String(it.address || ""))}${prefix}</span></div>${subnetRow}`;
            }).join("");
            return `<section class="net-ip-iface"><h4>${escapeHtml(name)}</h4>${rows}</section>`;
          })
          .join("");
      }
    } else {
      ipEl.innerHTML = `<p class="hint">${escapeHtml(j.error || "Could not read IP addresses.")}</p>`;
    }
  } catch (e) {
    ipEl.innerHTML = `<p class="hint">Could not load IP addresses: ${escapeHtml(String(e))}</p>`;
  }
}

/** Last successful GET /api/v1/disks/layout JSON (for create UI). */
let diskLayoutCache = null;
let selectedDiskIndex = null;
/** Prevents overlapping disk apply / confirmation flows from double clicks. */
let diskPanelOpBusy = false;

function formatDiskBytes(n) {
  if (n == null || !Number.isFinite(Number(n)) || Number(n) < 0) return "—";
  let v = Number(n);
  const u = ["B", "KB", "MB", "GB", "TB"];
  let i = 0;
  while (v >= 1024 && i < u.length - 1) {
    v /= 1024;
    i += 1;
  }
  const dec = i > 0 && v < 100 ? 1 : 0;
  return `${v.toFixed(dec)} ${u[i]}`;
}

const DISK_FS_OPTIONS = [
  ["ext4", "ext4 (Linux)"],
  ["xfs", "XFS (Linux)"],
  ["btrfs", "Btrfs (Linux)"],
  ["fat32", "FAT32"],
  ["exfat", "exFAT"],
  ["ntfs", "NTFS"],
  ["swap", "Linux swap"],
  ["hfsplus", "HFS+ (Mac, limited)"],
];

function diskFsOptionsHtml(selected) {
  const sel = String(selected || "ext4").toLowerCase();
  return DISK_FS_OPTIONS
    .map(([value, label]) => `<option value="${value}"${value === sel ? " selected" : ""}>${escapeHtml(label)}</option>`)
    .join("");
}

function cssEscapeValue(value) {
  if (window.CSS && typeof window.CSS.escape === "function") return window.CSS.escape(String(value));
  return String(value).replace(/\\/g, "\\\\").replace(/"/g, '\\"');
}

function diskPartTitle(p) {
  const fs = p.volumeFs ? friendlyFilesystem(p.volumeFs) : "Unformatted";
  const role = p.gptTypeLabel || p.name || "";
  return `Partition ${p.number} · ${fs}${role ? ` · ${role}` : ""}`;
}

function diskPartMountText(p) {
  const mps = (p.mountpoints || []).filter(Boolean);
  if (p.liveLocked) return `${mps.join(", ") || "mounted"} (recovery system)`;
  if (mps.length) return mps.join(", ");
  return "Not mounted";
}

function diskLayoutMapHtml(d) {
  const size = Number(d.sizeBytes || 0);
  if (!size) return "";
  const segs = [];
  for (const p of d.partitions || []) {
    const bytes = Number(p.sizeBytes || 0);
    if (bytes <= 0) continue;
    segs.push({
      kind: p.liveLocked ? "live" : "used",
      label: `P${p.number}`,
      title: `${diskPartTitle(p)} (${formatDiskBytes(bytes)})`,
      bytes,
    });
  }
  for (const g of d.freeRegions || []) {
    const bytes = Number(g.sizeBytes || 0);
    if (bytes <= 0) continue;
    segs.push({
      kind: "free",
      label: "Free",
      title: `Free space (${formatDiskBytes(bytes)})`,
      bytes,
    });
  }
  if (!segs.length) {
    segs.push({ kind: d.layoutOk ? "free" : "unknown", label: d.layoutOk ? "Empty" : "Unknown", title: "No usable layout details", bytes: size });
  }
  const html = segs
    .map((s) => {
      const pct = Math.max(4, Math.min(100, (s.bytes / size) * 100));
      return `<div class="disk-map__seg disk-map__seg--${escapeHtml(s.kind)}" style="flex-basis:${pct.toFixed(2)}%" title="${escapeHtml(s.title)}"><span>${escapeHtml(s.label)}</span></div>`;
    })
    .join("");
  return `<div class="disk-map" aria-label="Disk layout">${html}</div>`;
}

function diskPartActionsHtml(d, p) {
  const diskPath = escapeHtml(d.path);
  const partPath = escapeHtml(p.path);
  const mounted = p.mounted || p.liveLocked;
  const fsRaw = String(p.volumeFs || "").toLowerCase();
  const fsDefault = fsRaw === "vfat" || fsRaw === "fat" || fsRaw === "msdos" ? "fat32"
    : fsRaw === "fuseblk" ? "ntfs"
    : DISK_FS_OPTIONS.some(([value]) => value === fsRaw) ? fsRaw
    : "ext4";
  const common = [];
  if (!mounted) {
    common.push(`<button type="button" class="btn ghost small" data-disk-act="fmt" data-ppath="${partPath}">Format…</button>`);
    common.push(`<button type="button" class="btn ghost small" data-disk-act="chk" data-ppath="${partPath}">Check</button>`);
  }
  if (!mounted && d.sfdiskOk) {
    common.push(`<button type="button" class="btn ghost small" data-disk-act="resize" data-dpath="${diskPath}" data-pnum="${p.number}" data-cur-end="${Number(p.startSector || 0) + Number(p.sizeSectors || 0) - 1}">Resize…</button>`);
  }
  const advanced = [];
  if (!mounted && d.sfdiskOk) {
    advanced.push(`<button type="button" class="btn ghost small danger-text" data-disk-act="del" data-dpath="${diskPath}" data-pnum="${p.number}">Delete…</button>`);
  }
  if (d.sfdiskOk) {
    advanced.push(`<button type="button" class="btn ghost small" data-disk-act="name" data-dpath="${diskPath}" data-pnum="${p.number}">Name…</button>`);
    advanced.push(`<button type="button" class="btn ghost small" data-disk-act="flag" data-dpath="${diskPath}" data-pnum="${p.number}">Flags…</button>`);
  }
  const formatControls = mounted
    ? ""
    : `<div class="disk-action-group disk-action-group--format">
        <div class="disk-action-group__title">Format</div>
        <div class="disk-format-inline">
          <select class="recover-field-input small" data-disk-fmt-fs="${partPath}" aria-label="Format filesystem">${diskFsOptionsHtml(fsDefault)}</select>
          <input class="recover-field-input small" data-disk-fmt-label="${partPath}" value="BSAFE" aria-label="Volume label" />
          <button type="button" class="btn ghost small danger-text" data-disk-act="fmt" data-ppath="${partPath}">Format partition…</button>
        </div>
      </div>`;
  return `<div class="disk-card-actions">
    <div class="disk-action-group">
      <div class="disk-action-group__title">Tools</div>
      <div class="disk-card-actions__row">${common.filter((x) => !x.includes('data-disk-act="fmt"')).join("") || '<span class="hint-inline">Unmount to modify</span>'}</div>
    </div>
    ${formatControls}
    ${advanced.length ? `<details class="disk-advanced"><summary>Advanced partition options</summary><div class="disk-card-actions__row">${advanced.join("")}</div></details>` : ""}
  </div>`;
}

function diskStatusBadges(d) {
  const live = d.liveSystemDisk ? '<span class="status-badge status-badge--warn">Recovery disk</span>' : "";
  const sfdiskHint = d.sfdiskErr ? ` <span class="hint-inline">${escapeHtml(d.sfdiskErr)}</span>` : "";
  const layoutBad = !d.layoutOk
    ? '<span class="status-badge status-badge--error">No partition table</span>'
    : (d.layoutOk && !d.sfdiskOk && (d.partitions || []).length === 0 ? `<span class="status-badge status-badge--warn">Cannot read layout</span>${sfdiskHint}` : "");
  return `${live}${layoutBad}`;
}

function diskCardHtml(d, selected) {
  const model = String(d.model || "").trim() || "Unknown disk";
  const partCount = Array.isArray(d.partitions) ? d.partitions.length : 0;
  return `<button type="button" class="disk-available-card${selected ? " disk-available-card--selected" : ""}" data-disk-select="${escapeHtml(String(d.index))}">
    <span class="disk-available-card__main">
      <span class="disk-available-card__title">Disk ${escapeHtml(String(d.index))}</span>
      <span class="disk-available-card__model">${escapeHtml(model)}</span>
      <span class="disk-available-card__path mono-inline">${escapeHtml(d.path)}</span>
    </span>
    <span class="disk-available-card__meta">
      <span>${escapeHtml(formatDiskBytes(d.sizeBytes))}</span>
      <span>${escapeHtml(d.partitionStyle || "unknown")}</span>
      <span>${partCount} partition${partCount === 1 ? "" : "s"}</span>
    </span>
    <span class="disk-available-card__badges">${diskStatusBadges(d)}</span>
  </button>`;
}

function showDiskFieldDialog(title, fields) {
  return new Promise((resolve) => {
    const dlg = el("info-dialog");
    const body = el("info-dialog-body");
    const titleEl = el("info-dialog-title");
    if (!dlg || !body || !titleEl) {
      resolve(null);
      return;
    }
    titleEl.textContent = title;
    body.innerHTML = `<form class="disk-field-form">
      ${fields.map((f) => {
        const id = `disk-field-${escapeHtml(f.name)}`;
        if (f.type === "select") {
          return `<label class="recover-field-label" for="${id}">${escapeHtml(f.label)}</label><select id="${id}" class="recover-field-input" name="${escapeHtml(f.name)}">${(f.options || []).map((o) => `<option value="${escapeHtml(o.value)}"${o.value === f.value ? " selected" : ""}>${escapeHtml(o.label)}</option>`).join("")}</select>`;
        }
        return `<label class="recover-field-label" for="${id}">${escapeHtml(f.label)}</label><input id="${id}" class="recover-field-input" name="${escapeHtml(f.name)}" value="${escapeHtml(f.value || "")}" inputmode="${escapeHtml(f.inputmode || "text")}" />`;
      }).join("")}
      <div class="disk-field-form__actions">
        <button type="button" class="btn ghost small" data-disk-dialog-cancel>Cancel</button>
        <button type="submit" class="btn primary small">Continue</button>
      </div>
    </form>`;
    const form = body.querySelector("form");
    const cancel = body.querySelector("[data-disk-dialog-cancel]");
    let done = false;
    function finish(result) {
      if (done) return;
      done = true;
      form?.removeEventListener("submit", onSubmit);
      cancel?.removeEventListener("click", onCancel);
      dlg.removeEventListener("cancel", onCancel);
      dlg.removeEventListener("close", onClose);
      if (typeof dlg.close === "function" && dlg.open) dlg.close();
      resolve(result);
    }
    function onSubmit(ev) {
      ev.preventDefault();
      const data = {};
      for (const f of fields) {
        const node = form?.querySelector(`[name="${cssEscapeValue(f.name)}"]`);
        data[f.name] = node ? String(node.value || "").trim() : "";
      }
      finish(data);
    }
    function onCancel(ev) {
      ev.preventDefault();
      finish(null);
    }
    function onClose() {
      finish(null);
    }
    form?.addEventListener("submit", onSubmit);
    cancel?.addEventListener("click", onCancel);
    dlg.addEventListener("cancel", onCancel);
    dlg.addEventListener("close", onClose);
    dlg.showModal();
    queueMicrotask(() => form?.querySelector("input,select")?.focus());
  });
}

function showDiskResizeDialog(disk, part) {
  return new Promise((resolve) => {
    const dlg = el("info-dialog");
    const body = el("info-dialog-body");
    const titleEl = el("info-dialog-title");
    if (!dlg || !body || !titleEl) {
      resolve(null);
      return;
    }
    const sectorSize = Number(disk.sectorSize || 512) || 512;
    const diskSectors = Math.max(1, Math.floor(Number(disk.sizeBytes || 0) / sectorSize));
    const start = Number(part.startSector || 0);
    const currentEnd = start + Number(part.sizeSectors || 0) - 1;
    const sorted = [...(disk.partitions || [])].sort((a, b) => Number(a.startSector || 0) - Number(b.startSector || 0));
    const pos = sorted.findIndex((p) => Number(p.number) === Number(part.number));
    const next = pos >= 0 ? sorted[pos + 1] : null;
    const minEnd = start + 1;
    const maxEnd = next ? Number(next.startSector || currentEnd) - 1 : diskSectors - 1;
    if (!Number.isFinite(start) || !Number.isFinite(currentEnd) || !Number.isFinite(maxEnd) || maxEnd <= minEnd) {
      void showMessage({ kind: "warn", title: "Cannot resize", body: "There is not enough layout information or free space to resize this partition." });
      resolve(null);
      return;
    }
    const clampEnd = (v) => Math.max(minEnd, Math.min(maxEnd, Math.round(Number(v) || currentEnd)));
    const sizeText = (end) => formatDiskBytes((end - start + 1) * sectorSize);
    const pct = (sectors) => Math.max(1, Math.min(100, (sectors / diskSectors) * 100));

    titleEl.textContent = `Resize partition ${part.number}`;
    body.innerHTML = `<form class="disk-resize-form">
      <p class="hint" style="margin:0">Drag the partition edge or type the final end sector. The graphic updates as you change the value.</p>
      <div class="disk-resize-summary">
        <span><strong>${escapeHtml(part.path || `Partition ${part.number}`)}</strong></span>
        <span>Current: <span class="mono-inline">${escapeHtml(String(currentEnd))}</span></span>
        <span>Size: <span class="mono-inline" data-resize-size>${escapeHtml(sizeText(currentEnd))}</span></span>
      </div>
      <div class="disk-resize-bar" aria-hidden="true">
        <div class="disk-resize-bar__seg disk-resize-bar__seg--before"></div>
        <div class="disk-resize-bar__seg disk-resize-bar__seg--part"><span>P${escapeHtml(String(part.number))}</span></div>
        <div class="disk-resize-bar__seg disk-resize-bar__seg--after"><span>Free</span></div>
      </div>
      <label class="recover-field-label" for="disk-resize-range">Partition end</label>
      <input id="disk-resize-range" class="disk-resize-range" type="range" min="${minEnd}" max="${maxEnd}" step="1" value="${clampEnd(currentEnd)}" />
      <div class="disk-resize-fields">
        <label><span>End sector</span><input id="disk-resize-end" class="recover-field-input" inputmode="numeric" value="${clampEnd(currentEnd)}" /></label>
        <label><span>Maximum end</span><input class="recover-field-input" value="${maxEnd}" readonly /></label>
      </div>
      <div class="disk-field-form__actions">
        <button type="button" class="btn ghost small" data-disk-dialog-cancel>Cancel</button>
        <button type="submit" class="btn primary small">Continue</button>
      </div>
    </form>`;

    const form = body.querySelector(".disk-resize-form");
    const range = body.querySelector("#disk-resize-range");
    const endInput = body.querySelector("#disk-resize-end");
    const sizeEl = body.querySelector("[data-resize-size]");
    const beforeSeg = body.querySelector(".disk-resize-bar__seg--before");
    const partSeg = body.querySelector(".disk-resize-bar__seg--part");
    const afterSeg = body.querySelector(".disk-resize-bar__seg--after");
    const cancel = body.querySelector("[data-disk-dialog-cancel]");
    let done = false;

    function update(raw) {
      const end = clampEnd(raw);
      if (range) range.value = String(end);
      if (endInput) endInput.value = String(end);
      if (sizeEl) sizeEl.textContent = sizeText(end);
      if (beforeSeg) beforeSeg.style.flexBasis = `${pct(start)}%`;
      if (partSeg) partSeg.style.flexBasis = `${pct(end - start + 1)}%`;
      if (afterSeg) afterSeg.style.flexBasis = `${pct(Math.max(0, diskSectors - end - 1))}%`;
      return end;
    }
    function finish(result) {
      if (done) return;
      done = true;
      form?.removeEventListener("submit", onSubmit);
      range?.removeEventListener("input", onRange);
      endInput?.removeEventListener("input", onEndInput);
      cancel?.removeEventListener("click", onCancel);
      dlg.removeEventListener("cancel", onCancel);
      dlg.removeEventListener("close", onClose);
      if (typeof dlg.close === "function" && dlg.open) dlg.close();
      resolve(result);
    }
    function onRange() { update(range?.value); }
    function onEndInput() { update(endInput?.value); }
    function onSubmit(ev) {
      ev.preventDefault();
      finish({ endSector: update(endInput?.value) });
    }
    function onCancel(ev) {
      ev.preventDefault();
      finish(null);
    }
    function onClose() { finish(null); }

    form?.addEventListener("submit", onSubmit);
    range?.addEventListener("input", onRange);
    endInput?.addEventListener("input", onEndInput);
    cancel?.addEventListener("click", onCancel);
    dlg.addEventListener("cancel", onCancel);
    dlg.addEventListener("close", onClose);
    update(currentEnd);
    dlg.showModal();
  });
}

async function postDiskApply(body) {
  const r = await fetch("/api/v1/disks/apply", {
    method: "POST",
    headers: recoveryMutationHeaders({ "Content-Type": "application/json" }),
    body: JSON.stringify(body),
  });
  const j = await r.json().catch(() => ({}));
  if (!r.ok) return { ok: false, error: j.error || `HTTP ${r.status}`, ...j };
  return j;
}

async function loadDiskEditor() {
  const host = el("disks-editor-host");
  if (!host) return;
  host.innerHTML = '<p class="hint">Loading disk layout…</p>';
  try {
    const r = await fetch("/api/v1/disks/layout");
    const j = await r.json().catch(() => ({}));
    diskLayoutCache = j.ok ? j : null;
    if (!j.ok || !Array.isArray(j.disks)) {
      host.innerHTML = `<p class="hint">Could not load disks: ${escapeHtml(j.error || j.stderr || "unknown error")}</p>`;
      return;
    }
    if (!j.disks.length) {
      selectedDiskIndex = null;
      host.innerHTML = '<p class="hint">No fixed disks detected.</p>';
      return;
    }
    if (selectedDiskIndex != null && !j.disks.some((d) => Number(d.index) === Number(selectedDiskIndex))) {
      selectedDiskIndex = null;
    }

    const diskCards = j.disks.map((d) => diskCardHtml(d, Number(d.index) === Number(selectedDiskIndex))).join("");
    if (selectedDiskIndex == null) {
      host.innerHTML = `<div class="disk-tools-layout disk-tools-layout--landing">
        <section class="disk-available-panel disk-available-panel--landing">
          <h3>Disks available</h3>
          <p class="disk-available-panel__intro">Choose a disk to view partitions and disk tools.</p>
          <div class="disk-available-list disk-available-list--grid">${diskCards}</div>
        </section>
      </div>`;
      return;
    }

    const selected = j.disks.find((d) => Number(d.index) === Number(selectedDiskIndex)) || j.disks[0];
    selectedDiskIndex = Number(selected.index);

    const d = selected;
    const sfdiskHint = d.sfdiskErr ? ` <span class="hint-inline">${escapeHtml(d.sfdiskErr)}</span>` : "";
    const initBlock =
      !d.layoutOk && !d.liveSystemDisk
        ? `<p class="hint-inline" style="margin-top:0.6rem">No usable partition table. Choose GPT or MBR, then initialize this disk.</p>`
        : "";
    const pcards = (d.partitions || [])
      .map((p) => {
        const lockBadge = p.liveLocked
          ? '<span class="status-badge status-badge--warn">Recovery system</span>'
          : p.mounted
            ? '<span class="status-badge status-badge--info">Mounted</span>'
            : '<span class="status-badge status-badge--ok">Ready</span>';
        return `<section class="disk-part-card">
          <div class="disk-part-card__main">
            <div class="disk-part-card__num">P${escapeHtml(String(p.number))}</div>
            <div>
              <h4>${escapeHtml(diskPartTitle(p))}</h4>
              <div class="disk-part-card__meta">
                <span>${escapeHtml(formatDiskBytes(p.sizeBytes))}</span>
                <span class="mono-inline">${escapeHtml(p.path)}</span>
                <span>${escapeHtml(diskPartMountText(p))}</span>
              </div>
            </div>
          </div>
          <div class="disk-part-card__side">
            ${lockBadge}
            ${diskPartActionsHtml(d, p)}
          </div>
        </section>`;
      })
      .join("");
    const freeOpts = (d.freeRegions || []).map((g, i) => {
      const lab = `${formatDiskBytes(g.sizeBytes)} @ LBA ${g.startSector}-${g.endSector}`;
      return `<option value="${i}">${escapeHtml(lab)}</option>`;
    });
    let createBlock = "";
    if (d.liveSystemDisk) {
      createBlock = "";
    } else if (!d.sfdiskOk && (d.partitions || []).length > 0) {
      createBlock = `<p class="hint-inline" style="margin-top:0.5rem">Create partition unavailable because the partition table could not be fully parsed.${sfdiskHint}</p>`;
    } else if (d.sfdiskOk && (d.freeRegions || []).length > 0) {
      createBlock = `<section class="disk-tool-section">
          <h4>Create partition</h4>
          <div class="disk-create-panel">
            <label><span>Free space</span><select class="recover-field-input" data-disk-free-idx="${d.index}" aria-label="Free region">${freeOpts.join("")}</select></label>
            <label><span>Format as</span><select class="recover-field-input" data-disk-newfs-idx="${d.index}" aria-label="File system type">${diskFsOptionsHtml("ext4")}</select></label>
            <label><span>Label</span><input class="recover-field-input" data-disk-newlabel-idx="${d.index}" value="BSAFE" aria-label="Volume label" /></label>
            <button type="button" class="btn primary small" data-disk-act="create" data-dk-idx="${d.index}">Create partition…</button>
          </div>
        </section>`;
    }
    const diskActions =
      d.liveSystemDisk
        ? '<p class="hint-inline">This disk hosts the recovery session, so whole-disk actions are disabled.</p>'
        : `<section class="disk-tool-section disk-tool-section--danger">
            <h4>Whole disk actions</h4>
            <div class="disk-whole-actions">
              <label><span>Partition table</span><select class="recover-field-input" data-disk-init-style="${d.index}" aria-label="Partition table style">
                <option value="gpt">GPT</option>
                <option value="msdos">MBR (DOS)</option>
              </select></label>
              <button type="button" class="btn ghost small" data-disk-act="init" data-dk-idx="${d.index}" data-dpath="${escapeHtml(d.path)}">Initialize disk…</button>
              <button type="button" class="btn ghost small danger-text" data-disk-act="wipe" data-dpath="${escapeHtml(d.path)}" data-wipe-mode="quick">Quick wipe…</button>
              <button type="button" class="btn ghost small danger-text" data-disk-act="wipe" data-dpath="${escapeHtml(d.path)}" data-wipe-mode="full">Full zero wipe…</button>
            </div>
          </section>`;
    host.innerHTML = `<div class="disk-tools-layout disk-tools-layout--detail">
      <article class="recover-glass-panel disk-editor-card">
        <header class="disk-editor-card__head">
          <div>
            <h3 class="recover-snap-title">Disk ${escapeHtml(String(d.index))}: <span class="mono-inline">${escapeHtml(d.path)}</span></h3>
            <p>${escapeHtml(d.model || "Unknown disk")} · ${escapeHtml(formatDiskBytes(d.sizeBytes))} · ${escapeHtml(d.partitionStyle || "unknown")}</p>
          </div>
          <div class="disk-editor-card__head-actions">
            <div class="disk-editor-card__badges">${diskStatusBadges(d)}</div>
            <button type="button" class="btn ghost small" data-disk-back="1">All disks</button>
          </div>
        </header>
        ${diskLayoutMapHtml(d)}
        <section class="disk-tool-section">
          <h4>Partitions</h4>
          <div class="disk-part-list">${pcards || '<p class="hint">No partitions yet. Initialize the disk if needed, then create a partition from free space.</p>'}</div>
        </section>
        ${createBlock}
        ${diskActions}
        ${initBlock}
      </article>
    </div>`;
  } catch (e) {
    diskLayoutCache = null;
    host.innerHTML = `<p class="hint">Error: ${escapeHtml(String(e))}</p>`;
  }
}

const panelDisks = el("panel-disks");
if (panelDisks) {
  panelDisks.addEventListener("click", async (e) => {
    const t = /** @type {HTMLElement} */ (e.target);
    const diskBack = t.closest("[data-disk-back]");
    if (diskBack) {
      selectedDiskIndex = null;
      void loadDiskEditor();
      return;
    }
    const diskSelect = t.closest("[data-disk-select]");
    if (diskSelect) {
      selectedDiskIndex = Number(diskSelect.getAttribute("data-disk-select"));
      void loadDiskEditor();
      return;
    }
    const btn = t.closest("[data-disk-act]");
    if (!btn) return;
    if (diskPanelOpBusy) return;
    diskPanelOpBusy = true;
    try {
    const act = btn.getAttribute("data-disk-act");
    if (act === "del") {
      const disk = btn.getAttribute("data-dpath");
      const num = parseInt(btn.getAttribute("data-pnum") || "", 10);
      if (!disk || !Number.isFinite(num)) return;
      const phrase = `DELETE ${num} ${disk}`;
      const ok = await showPhraseConfirm(
        `Delete partition ${num} on ${disk}. All data on that partition will be lost.\n\nType exactly:\n${phrase}`,
        phrase,
      );
      if (!ok) return;
      const card = createResultCard("disks", `Delete partition ${num}`, { key: `del-${disk}-${num}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({ op: "delete_partition", disk, number: num, confirmPhrase: phrase });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? "Partition removed. Refresh the layout." : (j.error || j.stderr || "Operation failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
      return;
    }
    if (act === "fmt") {
      const part = btn.getAttribute("data-ppath");
      if (!part) return;
      const partSel = cssEscapeValue(part);
      const fsEl = panelDisks.querySelector(`select[data-disk-fmt-fs="${partSel}"]`);
      const labelEl = panelDisks.querySelector(`input[data-disk-fmt-label="${partSel}"]`);
      const fst = fsEl ? String(fsEl.value).toLowerCase() : "ext4";
      const label = labelEl ? String(labelEl.value || "BSAFE").trim() : "BSAFE";
      const fsSel = await showConfirm(`Format ${part} as ${fst}. All data on this partition will be erased. Continue?`);
      if (!fsSel) return;
      const ok2 = await showPhraseConfirm(`Type the partition path to confirm formatting:\n\n${part}`, part);
      if (!ok2) return;
      const card = createResultCard("disks", `Format ${fst}`, { key: `fmt-${part}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({
        op: "format_partition",
        partition: part,
        fstype: fst,
        label,
        confirmPhrase: part,
      });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? "Format finished." : (j.error || j.stderr || "Format failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
      return;
    }
    if (act === "wipe") {
      const disk = btn.getAttribute("data-dpath");
      const mode = btn.getAttribute("data-wipe-mode") === "full" ? "full" : "quick";
      if (!disk) return;
      const phrase = `WIPE ${disk}`;
      const ok = await showPhraseConfirm(
        `${mode === "full" ? "Full zero wipe" : "Quick wipe"} ${disk}.\n\nWARNING: This destroys partition tables and data on the whole disk. Full wipe can take a very long time.\n\nType exactly:\n${phrase}`,
        phrase,
      );
      if (!ok) return;
      const card = createResultCard("disks", `${mode === "full" ? "Full wipe" : "Quick wipe"} ${disk}`, { key: `wipe-${disk}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({ op: "wipe_disk", disk, mode, confirmPhrase: phrase });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? "Disk wiped. Refresh the layout." : (j.error || j.stderr || "Wipe failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
      return;
    }
    if (act === "chk") {
      const part = btn.getAttribute("data-ppath");
      if (!part) return;
      const card = createResultCard("disks", "Check partition", { key: `chk-${part}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({ op: "check_partition", partition: part });
      card.setStatus(j.ok ? "ok" : "warn", j.ok ? "Done" : "Review output");
      card.setBody(null);
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      return;
    }
    if (act === "init") {
      const disk = btn.getAttribute("data-dpath");
      const idx = parseInt(btn.getAttribute("data-dk-idx") || "", 10);
      if (!disk) return;
      const styleEl = panelDisks.querySelector(`select[data-disk-init-style="${idx}"]`);
      const style = styleEl ? String(styleEl.value).toLowerCase() : "gpt";
      const label = style === "gpt" ? "GPT" : "MBR (DOS)";
      const phrase = `INIT ${disk}`;
      const ok = await showPhraseConfirm(
        `Initialize ${disk} with a new ${label} partition table.\n\nWARNING: This will destroy ALL existing data on the disk.\n\nType exactly:\n${phrase}`,
        phrase,
      );
      if (!ok) return;
      const card = createResultCard("disks", `Initialize ${label}`, { key: `init-${disk}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({ op: "init_table", disk, style, confirmPhrase: phrase });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? `${label} partition table created. You can now create partitions.` : (j.error || j.stderr || "Failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
      return;
    }
    if (act === "create") {
      const idx = parseInt(btn.getAttribute("data-dk-idx") || "", 10);
      if (!Number.isFinite(idx) || !diskLayoutCache || !Array.isArray(diskLayoutCache.disks)) return;
      const dk = diskLayoutCache.disks[idx];
      if (!dk || !dk.freeRegions || !dk.freeRegions.length) return;
      const disk = dk.path;
      const sel = panelDisks.querySelector(`select[data-disk-free-idx="${idx}"]`);
      const fsEl = panelDisks.querySelector(`select[data-disk-newfs-idx="${idx}"]`);
      const labelEl = panelDisks.querySelector(`input[data-disk-newlabel-idx="${idx}"]`);
      const ri = sel ? parseInt(String(sel.value), 10) : 0;
      const fst = fsEl ? String(fsEl.value).toLowerCase() : "ext4";
      const label = labelEl ? String(labelEl.value || "BSAFE").trim() : "BSAFE";
      const gap = dk.freeRegions[ri];
      if (!gap) return;
      const margin = 2048;
      const st = gap.startSector + Math.min(margin, Math.floor((gap.endSector - gap.startSector) / 4));
      const en = gap.endSector - margin;
      if (en <= st) {
        void showMessage({ kind: "warn", title: "Region too small", body: "Pick a larger free region." });
        return;
      }
      const phrase = `CREATE ${disk}`;
      const ok = await showPhraseConfirm(
        `Create a new ${fst} partition on ${disk} using free space (LBA ${st}–${en}).\n\nType exactly:\n${phrase}`,
        phrase,
      );
      if (!ok) return;
      const card = createResultCard("disks", "Create partition", { key: `mk-${disk}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({
        op: "create_partition",
        disk,
        startSector: st,
        endSector: en,
        fstype: fst,
        label,
        format: true,
        confirmPhrase: phrase,
      });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? "Partition created. Format it if needed, then refresh." : (j.error || j.stderr || "Failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
      return;
    }
    if (act === "resize") {
      const disk = btn.getAttribute("data-dpath");
      const num = parseInt(btn.getAttribute("data-pnum") || "", 10);
      const curEnd = btn.getAttribute("data-cur-end") || "";
      if (!disk || !Number.isFinite(num)) return;
      const dk = diskLayoutCache && Array.isArray(diskLayoutCache.disks)
        ? diskLayoutCache.disks.find((x) => x.path === disk)
        : null;
      const part = dk && Array.isArray(dk.partitions)
        ? dk.partitions.find((x) => Number(x.number) === Number(num))
        : null;
      const values = dk && part
        ? await showDiskResizeDialog(dk, part)
        : await showDiskFieldDialog(`Resize partition ${num}`, [
          { name: "endSector", label: `New end sector (current ${curEnd})`, value: curEnd, inputmode: "numeric" },
        ]);
      if (!values) return;
      const endSector = parseInt(values.endSector || "", 10);
      if (!Number.isFinite(endSector) || endSector <= 0) return;
      const phrase = `RESIZE ${num} ${disk}`;
      const ok = await showPhraseConfirm(`Resize partition ${num} on ${disk} to end sector ${endSector}.\n\nThis changes the partition boundary only. Grow or repair the filesystem separately if needed.\n\nType exactly:\n${phrase}`, phrase);
      if (!ok) return;
      const card = createResultCard("disks", `Resize partition ${num}`, { key: `resize-${disk}-${num}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({ op: "resize_partition", disk, number: num, endSector, confirmPhrase: phrase });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? "Partition boundary changed." : (j.error || j.stderr || "Resize failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
      return;
    }
    if (act === "name") {
      const disk = btn.getAttribute("data-dpath");
      const num = parseInt(btn.getAttribute("data-pnum") || "", 10);
      if (!disk || !Number.isFinite(num)) return;
      const values = await showDiskFieldDialog(`Name partition ${num}`, [
        { name: "name", label: "Partition name", value: "BSAFE" },
      ]);
      if (!values) return;
      const name = values.name || "BSAFE";
      const phrase = `NAME ${num} ${disk}`;
      const ok = await showPhraseConfirm(`Set partition ${num} name to "${name}".\n\nType exactly:\n${phrase}`, phrase);
      if (!ok) return;
      const card = createResultCard("disks", `Name partition ${num}`, { key: `name-${disk}-${num}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({ op: "set_partition_name", disk, number: num, name, confirmPhrase: phrase });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? "Partition name updated." : (j.error || j.stderr || "Name failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
      return;
    }
    if (act === "flag") {
      const disk = btn.getAttribute("data-dpath");
      const num = parseInt(btn.getAttribute("data-pnum") || "", 10);
      if (!disk || !Number.isFinite(num)) return;
      const values = await showDiskFieldDialog(`Partition ${num} flags`, [
        {
          name: "flag",
          label: "Flag",
          type: "select",
          value: "esp",
          options: [
            { value: "boot", label: "boot" },
            { value: "esp", label: "esp (EFI System)" },
            { value: "msftdata", label: "msftdata (Windows data)" },
            { value: "bios_grub", label: "bios_grub" },
            { value: "lvm", label: "lvm" },
            { value: "raid", label: "raid" },
            { value: "swap", label: "swap" },
          ],
        },
        {
          name: "state",
          label: "State",
          type: "select",
          value: "on",
          options: [
            { value: "on", label: "On" },
            { value: "off", label: "Off" },
          ],
        },
      ]);
      if (!values) return;
      const flag = values.flag || "esp";
      const state = values.state === "off" ? "off" : "on";
      const phrase = `FLAG ${num} ${disk}`;
      const ok = await showPhraseConfirm(`Set flag ${flag} ${state} on partition ${num}.\n\nType exactly:\n${phrase}`, phrase);
      if (!ok) return;
      const card = createResultCard("disks", `Set ${flag} ${state}`, { key: `flag-${disk}-${num}` });
      if (!card.root) return;
      card.setStatus("running", "Running");
      const j = await postDiskApply({ op: "set_partition_flag", disk, number: num, flag, state, confirmPhrase: phrase });
      card.setStatus(j.ok ? "ok" : "error", j.ok ? "Done" : "Failed");
      card.setBody(j.ok ? "Partition flag updated." : (j.error || j.stderr || "Flag failed"));
      card.setDetails({ stdout: j.stdout, stderr: j.stderr });
      card.finish(0);
      if (j.ok) void loadDiskEditor();
    }
    } finally {
      diskPanelOpBusy = false;
    }
  });
}

onClick("disks-refresh", () => void loadDiskEditor());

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

function wifiEnterpriseLike(sec) {
  const s = String(sec || "").toLowerCase();
  return s === "8021x" || s.includes("enterprise") || s === "eap";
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

    const isEnt = wifiEnterpriseLike(n.security);
    const g = document.createElement("span");
    g.className = "net-ssid-btn__glyph";
    g.setAttribute("aria-hidden", "true");
    g.textContent = wifiOpenLike(n.security) ? "◎" : isEnt ? "⛨" : "◆";

    const main = document.createElement("span");
    main.className = "net-ssid-btn__main";
    const name = document.createElement("span");
    name.className = "net-ssid-btn__name";
    name.textContent = n.ssid;
    const sub = document.createElement("span");
    sub.className = "net-ssid-btn__sub";
    sub.textContent = (n.security || "unknown") + (isEnt ? " · Enterprise" : "") + (n.connected ? " · Current" : "");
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
  const scanBtn = el("net-wifi-scan");
  if (!meta || !list) return;
  if (isManual) {
    if (netWifiListAbort) netWifiListAbort.abort();
    meta.textContent = "Scanning…";
    list.innerHTML = '<p class="hint" style="margin:0.5rem 0">Scanning for nearby Wi-Fi networks…</p>';
    if (foot) foot.textContent = "";
  } else if (netWifiListAbort) {
    return;
  }
  const controller = new AbortController();
  netWifiListAbort = controller;
  const timeout = setTimeout(() => controller.abort(), 70000);
  if (scanBtn && isManual) scanBtn.disabled = true;
  try {
    const r = await fetch("/api/v1/system/wifi/networks", { cache: "no-store", signal: controller.signal });
    const j = await r.json().catch(() => ({}));
    if (netWifiListAbort !== controller) return;
    if (j.ok === false && j.error) {
      meta.textContent = j.error;
      list.innerHTML = "";
      if (foot) foot.textContent = j.hint || "Check the Wi-Fi and IP panels for connection details.";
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
    if (netWifiListAbort !== controller) return;
    if (e && e.name === "AbortError") {
      if (isManual) {
        meta.textContent = "Wi-Fi scan timed out";
        if (foot) foot.textContent = "The wireless adapter did not return a scan result. Try Scan again, check the Wi-Fi switch, or reconnect the adapter.";
      }
    } else {
      meta.textContent = "Could not load Wi-Fi list";
      if (foot) foot.textContent = String(e);
    }
  } finally {
    clearTimeout(timeout);
    if (netWifiListAbort === controller) {
      netWifiListAbort = null;
      if (scanBtn && isManual) scanBtn.disabled = false;
    }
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
      headers: recoveryMutationHeaders({ "Content-Type": "application/json" }),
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
      void loadIpPanel();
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
    const r = await fetch("/api/v1/system/wifi/disconnect", {
      method: "POST",
      headers: recoveryMutationHeaders({}),
    });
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
      void loadIpPanel();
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
    if (t.closest("#recover-crumb-home")) {
      e.preventDefault();
      recoveryShowHome();
      return;
    }
    if (t.closest("#recover-crumb-flow")) {
      e.preventDefault();
      recoverWizGoToStep2Busy = false;
      el("recover-step-2")?.classList.add("hidden");
      el("recover-step-1")?.classList.remove("hidden");
      recoverStep2Sub = 0;
      const s1Title = el("recover-s1-title");
      if (s1Title) s1Title.textContent = "Backup location";
      return;
    }
    if (t.closest("#recover-crumb-browse") || t.closest("#recover-crumb-open")) {
      e.preventDefault();
      // Go back to step 1 (backup picker) for the current flow.
      recoverWizGoToStep2Busy = false;
      el("recover-step-2")?.classList.add("hidden");
      el("recover-step-1")?.classList.remove("hidden");
      recoverStep2Sub = 0;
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
onClick("recover-s1-nav-back", () => recoveryShowHome());
onClick("recover-s1-next", () => void recoverWizGoToStep2());
onClick("recover-s2-nav-back", () => recoverStep2NavBack());
onClick("recover-s2-nav-next", () => recoverStep2TryAdvanceNext());
onClick("restore-disk-refresh", () => void loadRestoreDiskPicker());

// Pressing Enter in the step-1 repo password field advances to the
// snapshot picker, mirroring the natural "type password and submit"
// behaviour of every other login form on the web. The "Use this path"
// flow is unaffected: the operator can still tab to it.
el("recover-repo-pw")?.addEventListener("keydown", (ev) => {
  if (ev.key === "Enter") {
    ev.preventDefault();
    el("recover-s1-next")?.click();
  }
});

onClick("recover-s2-back", () => {
  if (recoverStep2Sub > 0) recoverStep2NavBack();
  else recoverGoBackupPathStep();
});

// "Use latest" checkbox in step 2: show/hide the manifest filename input.
const useLatestCb = el("recover-use-latest");
if (useLatestCb) {
  useLatestCb.addEventListener("change", () => {
    wizardManifestMode = useLatestCb.checked ? "latest" : "manifest";
    el("recover-manifest-row")?.classList.toggle("hidden", useLatestCb.checked);
    if (useLatestCb.checked) el("recover-bdm-vol-panel")?.classList.add("hidden");
  });
}
// Manifest filename input: keep wizardManifestValue in sync.
const manifestValEl = el("recover-manifest-val");
if (manifestValEl) {
  manifestValEl.addEventListener("input", () => {
    wizardManifestValue = manifestValEl.value;
    if (recoverFlowKind === "browse" && /\.bdm$/i.test((wizardManifestValue || "").trim())) {
      void loadRecoverBdmVolumesForBrowse(wizardManifestValue.trim());
    } else if (recoverFlowKind === "browse") {
      el("recover-bdm-vol-panel")?.classList.add("hidden");
    }
  });
}
onClick("recover-bdm-vol-refresh", () => {
  const v = (wizardManifestValue || el("recover-manifest-val")?.value || "").trim();
  if (/\.bdm$/i.test(v)) void loadRecoverBdmVolumesForBrowse(v);
});
// ---------------------------------------------------------------------------
// Custom recovery browser: sidebar sources, network connections, and inline
// folder/file selection without relying on the desktop file picker.
// ---------------------------------------------------------------------------

/* ---------- Custom file browser ---------- */

let fbConnectProto = "";

function fbStatus(msg, isError) {
  const s = el("fb-status");
  if (!s) return;
  if (!msg) { s.classList.add("hidden"); s.innerHTML = ""; return; }
  s.classList.remove("hidden");
  s.innerHTML = `<p class="hint" style="margin:0;${isError ? "color:var(--error)" : ""}">${escapeHtml(msg)}</p>`;
}

async function fbLoadSources() {
  try {
    const r = await fetch("/api/v1/browse/sources");
    const j = await r.json().catch(() => ({}));
    if (!j.ok) {
      fbStatus(j.error || "Could not load browser sources", true);
      return;
    }
    const src = j.sources || {};
    fbRenderSidebarItems("fb-local-items", src.local || []);
    fbRenderSidebarItems("fb-usb-items", src.usb || []);
    fbRenderSidebarItems("fb-smb-items", src.smb || []);
    fbRenderSidebarItems("fb-ftp-items", src.ftp || []);
    fbRenderSidebarItems("fb-http-items", src.http || []);
  } catch (e) {
    fbStatus(String(e && e.message ? e.message : e), true);
  }
}

function fbRenderSidebarItems(containerId, items) {
  const host = el(containerId);
  if (!host) return;
  if (!items.length) {
    host.innerHTML = '<span class="fb-sidebar__item" style="color:var(--muted);font-style:italic;cursor:default">None</span>';
    return;
  }
  host.innerHTML = items.map((it) =>
    `<button type="button" class="fb-sidebar__item" data-fb-path="${escapeHtml(it.path)}" title="${escapeHtml(it.path)}">${escapeHtml(it.name)}${it.size ? ' <small style="color:var(--muted)">' + escapeHtml(it.size) + '</small>' : ""}</button>`
  ).join("");
  host.querySelectorAll("[data-fb-path]").forEach((btn) => {
    btn.addEventListener("click", () => {
      document.querySelectorAll(".fb-sidebar__item.active").forEach((a) => a.classList.remove("active"));
      btn.classList.add("active");
      const p = btn.getAttribute("data-fb-path");
      const bar = el("fb-path-bar");
      if (bar) bar.value = p;
      void fbBrowse(p);
    });
  });
}

async function fbBrowse(dirPath) {
  const listing = el("fb-listing");
  if (!listing) return;
  listing.innerHTML = '<p class="hint" style="padding:0.5rem 0.7rem">Loading...</p>';
  fbStatus("");
  const bar = el("fb-path-bar");
  if (bar && dirPath) bar.value = dirPath;
  try {
    const r = await fetch(`/api/v1/browse/local?path=${encodeURIComponent(dirPath)}`);
    const j = await r.json().catch(() => ({}));
    if (!j.ok) {
      listing.innerHTML = `<p class="hint" style="padding:0.5rem 0.7rem;color:var(--error)">${escapeHtml(j.error || "Cannot read")}</p>`;
      return;
    }
    fbRenderListing(listing, j.path, j.entries);
  } catch (e) {
    listing.innerHTML = `<p class="hint" style="padding:0.5rem 0.7rem;color:var(--error)">${escapeHtml(String(e))}</p>`;
  }
}

function fbRenderListing(host, currentPath, entries) {
  const parentPath = currentPath.replace(/\/[^/]+\/?$/, "") || "/";
  let html = `<div class="net-browse-use-row" style="padding:0.3rem 0.7rem">
    <button type="button" class="btn small" data-browse-use="${escapeHtml(currentPath)}">Use this folder</button>
    <span class="mono-inline hint-inline" style="margin-left:0.4rem;font-size:0.78rem">${escapeHtml(currentPath)}</span>
  </div>`;
  html += `<div class="net-browse-entries">`;
  html += `<div class="net-browse-entry net-browse-entry--back" data-fb-nav="${escapeHtml(parentPath)}" role="button" tabindex="0">
    <span class="net-browse-entry__icon">&#8617;</span><span class="net-browse-entry__name">..</span></div>`;
  for (const e of entries) {
    if (e.isDir) {
      const full = currentPath.replace(/\/$/, "") + "/" + e.name;
      html += `<div class="net-browse-entry net-browse-entry--dir" data-fb-nav="${escapeHtml(full)}" role="button" tabindex="0">
        <span class="net-browse-entry__icon">&#128193;</span><span class="net-browse-entry__name">${escapeHtml(e.name)}</span></div>`;
    } else {
      const sizeStr = e.size > 0 ? formatDiskBytes(e.size) : "";
      const isBst = /\.(bst|bse|bsm|bdm)$/i.test(e.name);
      const full = currentPath.replace(/\/$/, "") + "/" + e.name;
      html += `<div class="net-browse-entry net-browse-entry--file${isBst ? " net-browse-entry--bst" : ""}" ${isBst ? `data-fb-select="${escapeHtml(full)}" role="button" tabindex="0"` : ""}>
        <span class="net-browse-entry__icon">${isBst ? "&#128230;" : "&#128196;"}</span>
        <span class="net-browse-entry__name">${escapeHtml(e.name)}</span>
        <span class="net-browse-entry__size">${escapeHtml(sizeStr)}</span></div>`;
    }
  }
  html += `</div>`;
  host.innerHTML = html;

  host.querySelectorAll("[data-fb-nav]").forEach((row) => {
    row.addEventListener("click", () => void fbBrowse(row.getAttribute("data-fb-nav")));
    row.addEventListener("keydown", (ev) => {
      if (ev.key === "Enter" || ev.key === " ") { ev.preventDefault(); void fbBrowse(row.getAttribute("data-fb-nav")); }
    });
  });
  host.querySelectorAll("[data-browse-use]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const p = btn.getAttribute("data-browse-use");
      if (p) {
        const pathEl = el("recover-backup-path");
        if (pathEl) pathEl.value = p;
        applyBackupPathToTools(p, { title: "Path selected" });
      }
    });
  });
  host.querySelectorAll("[data-fb-select]").forEach((row) => {
    row.addEventListener("click", () => {
      const full = row.getAttribute("data-fb-select");
      if (full) {
        const dir = full.replace(/\/[^/]+$/, "");
        const pathEl = el("recover-backup-path");
        if (pathEl) pathEl.value = dir;
        applyBackupPathToTools(dir, { title: "Backup found" });
      }
    });
  });
}

function fbShowConnectForm(proto) {
  fbConnectProto = proto;
  const form = el("fb-connect-form");
  const urlEl = el("fb-connect-url");
  if (!form || !urlEl) return;
  form.classList.remove("hidden");
  if (proto === "smb") urlEl.placeholder = "\\\\server\\share  or  //server/share";
  else if (proto === "ftp") urlEl.placeholder = "ftp://server/path";
  else urlEl.placeholder = "https://server/backups";
  urlEl.value = "";
  const u = el("fb-connect-user"); if (u) u.value = "";
  const p = el("fb-connect-pass"); if (p) p.value = "";
  urlEl.focus();
}

async function fbDoConnect() {
  const raw = (el("fb-connect-url")?.value || "").trim();
  const user = (el("fb-connect-user")?.value || "").trim();
  const pass = el("fb-connect-pass")?.value || "";
  if (!raw) { el("fb-connect-url")?.focus(); return; }

  const btn = el("fb-connect-go");
  if (btn) btn.disabled = true;
  fbStatus("Connecting...");

  try {
    let apiUrl, body;
    if (fbConnectProto === "smb") {
      const share = raw.replace(/\\/g, "/").replace(/^smb:\/\//i, "//");
      apiUrl = "/api/v1/system/smb/mount";
      body = { share, user: user || undefined, password: pass || undefined };
    } else {
      let url = raw;
      if (fbConnectProto === "ftp" && !/^ftp:\/\//i.test(url)) url = "ftp://" + url;
      if (fbConnectProto === "http" && !/^https?:\/\//i.test(url)) url = "http://" + url;
      apiUrl = "/api/v1/system/net-repo/mount";
      body = { protocol: fbConnectProto, url, user: user || undefined, password: pass || undefined };
    }

    const r = await fetch(apiUrl, {
      method: "POST",
      headers: recoveryMutationHeaders({ "Content-Type": "application/json" }),
      body: JSON.stringify(body),
    });
    const j = await r.json().catch(() => ({}));

    if (j.ok) {
      el("fb-connect-form")?.classList.add("hidden");
      const mp = String(j.mountpoint || "").trim();
      fbStatus("");
      void fbLoadSources();
      if (mp) void fbBrowse(mp);
    } else {
      fbStatus(String(j.error || j.stderr || "connection failed").trim(), true);
    }
  } catch (e) {
    fbStatus(String(e && e.message ? e.message : e), true);
  } finally {
    if (btn) btn.disabled = false;
  }
}

onClick("fb-smb-add", () => fbShowConnectForm("smb"));
onClick("fb-ftp-add", () => fbShowConnectForm("ftp"));
onClick("fb-http-add", () => fbShowConnectForm("http"));
onClick("fb-connect-go", () => void fbDoConnect());
onClick("fb-connect-cancel", () => { el("fb-connect-form")?.classList.add("hidden"); fbStatus(""); });

el("fb-go")?.addEventListener("click", () => {
  const p = (el("fb-path-bar")?.value || "").trim();
  if (p) void fbBrowse(p);
});
el("fb-path-bar")?.addEventListener("keydown", (e) => {
  if (e.key === "Enter") { e.preventDefault(); el("fb-go")?.click(); }
});
el("fb-connect-url")?.addEventListener("keydown", (e) => {
  if (e.key === "Enter") { e.preventDefault(); void fbDoConnect(); }
});
el("fb-connect-pass")?.addEventListener("keydown", (e) => {
  if (e.key === "Enter") { e.preventDefault(); void fbDoConnect(); }
});

// ---------------------------------------------------------------------------
// Legacy alias for loadNetBrowserDir (used by other parts of the code)
// ---------------------------------------------------------------------------
async function loadNetBrowserDir(dirPath) { return fbBrowse(dirPath); }


// ---------------------------------------------------------------------------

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
  // If a previous modal failed to tear down, its inert backdrop can block all
  // clicks on the wizard (inputs look focused but never accept keys). Always
  // clear the message dialog before mutating the recover UI.
  closeMessageDialog();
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
  // Let the operator type the repo password next without hunting for focus.
  queueMicrotask(() => {
    el("recover-repo-pw")?.focus();
  });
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
  // Do not clear repo encryption passwords: operators often reset only the folder path,
  // and clearing "Encrypted backup password" silently breaks encrypted browse/catalog rebuild.
  for (const id of ["recover-backup-path", "fb-path-bar",
                     "fb-connect-url", "fb-connect-user", "fb-connect-pass",
                     "list-repo", "browse-repo", "preview-repo", "get-repo", "restore-repo", "verify-repo"]) {
    const n = el(id);
    if (n) n.value = "";
  }
  el("recover-s1-foot")?.classList.add("hidden");
  const nextAfterClear = el("recover-s1-next");
  if (nextAfterClear) nextAfterClear.disabled = true;
  fbStatus("");
  const listing = el("fb-listing");
  if (listing) listing.innerHTML = "";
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
        <p style="margin:0;color:var(--muted)">If the path was not filled automatically, open <strong>Backup path</strong> and type the folder that contains this file. On this system, USB volumes are usually under <span class="mono-inline">/media/bsafe/</span> (for example <span class="mono-inline">/media/bsafe/usb0/Backups</span>). You can also use Windows-style paths such as <span class="mono-inline">D:\\Backups</span>. Then click <strong>Apply typed path</strong>.</p>
      `,
    });
  });
}


document.querySelectorAll("[data-run]").forEach((btn) => {
  btn.addEventListener("click", async () => {
    const run = btn.dataset.run;
    try {
      if (run === "browse_list_dir") {
        if (recoverIsWholeDiskManifestSelection()) {
          recoverWarnPickVolumeFromDiskSnapshot();
          return;
        }
        // Ensure browse-pane password is merged into canonical #recover-repo-pw (server reads JSON only).
        const br = el("recover-browse-repo-pw");
        const main = el("recover-repo-pw");
        const gp = el("get-pw");
        if (br && main && (br.value || "").trim()) {
          main.value = br.value;
          if (gp) gp.value = main.value;
        }
        const bdParams = {
          repo: el("browse-repo")?.value.trim() || "",
          ...manifestParams("browse-manifest-mode", "browse-manifest", "browse-at"),
          path: el("browse-path")?.value.trim() || undefined,
          ...recoverCryptoApiParams(),
          best_effort: el("get-best")?.checked || undefined,
        };
        // Update inline browse output area so the user sees results in context.
        const bdOut = el("recover-browse-output");
        if (bdOut) {
          // The first browse against a backup whose .bscat is missing now
          // triggers an in-place MFT walk inside bsafe-recovery. That can
          // take ~10s on small volumes and well over a minute on a 250GiB
          // NTFS volume with millions of MFT records, so the loading hint
          // calls the rebuild out so users don't think the browser hung.
          bdOut.innerHTML =
            '<p style="margin:0;color:var(--muted)">Loading&#8230; ' +
            '<span style="color:var(--muted);font-size:0.85em">' +
            "(if this backup has no file catalog yet, the recovery tool " +
            "will walk the volume's MFT to build one - that can take a " +
            "minute or two on large volumes)</span></p>";
          try {
            const j = await postRun({ op: "browse_list_dir", params: bdParams });
            bdOut.innerHTML = "";
            if (j.ok) {
              bdOut.appendChild(renderBrowseListDirResult(j.stdout, bdParams));
            } else {
              const msg = j.error || j.stderr || j.stdout || "Browse failed";
              // Use a <pre> with pre-wrap so multi-line diagnostics from the
              // CLI (e.g. the "no catalog" message that lists candidate
              // catalogs and a workaround on separate lines) keep their
              // newlines instead of collapsing into one wall of text.
              bdOut.innerHTML = `<pre style="margin:0;color:var(--error,#f87171);white-space:pre-wrap;word-break:break-word;font-family:inherit;font-size:inherit">${escapeHtml(msg)}</pre>`;
            }
          } catch (err2) {
            bdOut.innerHTML = `<pre style="margin:0;color:var(--error,#f87171);white-space:pre-wrap;word-break:break-word;font-family:inherit;font-size:inherit">${escapeHtml(String(err2 && err2.message ? err2.message : err2))}</pre>`;
          }
        } else {
          await runCli("browse_list_dir", bdParams);
        }
      } else if (run === "get") {
        if (recoverIsWholeDiskManifestSelection()) {
          recoverWarnPickVolumeFromDiskSnapshot();
          return;
        }
        await runCli("get", {
          repo: el("get-repo")?.value.trim() || "",
          ...manifestParams("get-manifest-mode", "get-manifest", "get-at"),
          path: el("get-path")?.value.trim() || "",
          out: el("get-out")?.value.trim() || "",
          ...recoverCryptoApiParams(),
          best_effort: el("get-best")?.checked,
        });
      } else if (run === "restore") {
        const erase = el("restore-erase")?.checked;
        const confirmErase = el("restore-erase-confirm")?.checked;
        const outValue = el("restore-out")?.value.trim() || "";
        const looksLikeBlockDev = /^\/dev\//.test(outValue);
        if (looksLikeBlockDev && !(erase && confirmErase)) {
          const cb = el("restore-erase-confirm");
          if (cb) {
            cb.scrollIntoView({ behavior: "smooth", block: "center" });
            cb.focus();
          }
          showMessage({
            kind: "warn",
            title: "Restore",
            subtitle: "Confirmation required",
            body: `<p style="margin:0">You are about to write directly to the physical disk
                   <strong>${escapeHtml(outValue)}</strong>. Tick <strong>both</strong>
                   <em>Target is a whole disk</em> and
                   <em>I understand this erases the entire disk</em> before clicking
                   <strong>Restore</strong>. Use <strong>Back</strong> to return to the destination step.</p>`,
          });
          return;
        }
        const workersRaw = el("restore-workers")?.value.trim() || "";
        const formatValue = (el("restore-format")?.value || "").trim();
        const params = {
          repo: el("restore-repo")?.value.trim() || "",
          ...restoreManifestParams(),
          out: outValue,
          ...recoverCryptoApiParamsWithOverride(el("restore-pw")?.value || ""),
          best_effort: el("restore-best")?.checked,
          out_size: el("restore-out-size")?.value.trim() || undefined,
          extra_free: el("restore-extra-free")?.value.trim() || undefined,
          restore_workers: workersRaw ? parseInt(workersRaw, 10) : undefined,
          restore_pack_order: el("restore-pack-order")?.checked,
          erase_disk: erase,
          confirm_erase: confirmErase,
          format: formatValue || undefined,
        };
        await runCli("restore", params);
      } else if (run === "verify") {
        if (recoverIsWholeDiskManifestSelection()) {
          recoverWarnPickVolumeFromDiskSnapshot();
          return;
        }
        await runCli("verify", {
          repo: el("verify-repo")?.value.trim() || "",
          ...manifestParams("verify-manifest-mode", "verify-manifest", "verify-at"),
          quick: el("verify-quick")?.checked,
          check_seal: el("verify-seal")?.checked,
          ...recoverCryptoApiParamsWithOverride(el("verify-pw")?.value || ""),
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

onClick("net-wifi-scan", () => void loadWifiNetworks(true));
onClick("net-wifi-disconnect", () => void disconnectWifiNetwork());
onClick("net-ip-refresh", () => void loadIpPanel());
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
    const sec = (btn.dataset.wifiSec || "").toLowerCase();
    if (sec === "8021x" || sec === "wpa2-enterprise" || sec === "wpa3-enterprise") {
      const d = el("net-eap-dialog");
      if (!d) return;
      const ssidInput = el("net-eap-ssid");
      if (ssidInput) ssidInput.value = ssid;
      if (typeof d.showModal === "function") d.showModal();
      el("net-eap-identity")?.focus();
      return;
    }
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

// Enterprise Wi-Fi (802.1X / RADIUS / NPS / Azure AD)
async function connectWifiEnterprise(payload) {
  const ssid = String(payload.ssid || "").trim();
  if (netWifiInflight) abortInflightWifiConnect();
  const controller = new AbortController();
  const abortTimer = setTimeout(() => controller.abort(), 240000);
  const started = Date.now();
  const stepTimer = setInterval(() => {
    const elapsed = Date.now() - started;
    const msgs = [
      { after: 0, sub: "Writing EAP profile and authenticating with RADIUS server…" },
      { after: 12000, sub: "EAP exchange in progress…" },
      { after: 28000, sub: "Waiting for access-accept from RADIUS…" },
      { after: 50000, sub: "Authenticated. Requesting IP via DHCP…" },
      { after: 90000, sub: "Still waiting for DHCP (iwd restart / dhclient if needed)…" },
    ];
    let sub = msgs[0].sub;
    for (const m of msgs) {
      if (elapsed >= m.after) sub = m.sub;
    }
    showWifiProgress({
      title: `Connecting to ${ssid} (802.1X)…`,
      sub,
      kind: "pending",
      actions: wifiPendingCancelActions(ssid),
    });
  }, 2000);
  netWifiInflight = { ssid, secure: true, controller, stepTimer };
  showWifiProgress({
    title: `Connecting to ${ssid} (802.1X)…`,
    sub: "Writing EAP profile and authenticating with RADIUS server…",
    kind: "pending",
    actions: wifiPendingCancelActions(ssid),
  });
  try {
    const r = await fetch("/api/v1/system/wifi/connect-enterprise", {
      method: "POST",
      headers: recoveryMutationHeaders({ "Content-Type": "application/json" }),
      body: JSON.stringify(payload),
      signal: controller.signal,
    });
    const j = await r.json().catch(() => ({}));
    if (netWifiInflight && netWifiInflight.controller === controller) {
      clearInterval(stepTimer);
      netWifiInflight = null;
    } else {
      clearInterval(stepTimer);
      return null;
    }
    return j;
  } catch (e) {
    if (netWifiInflight && netWifiInflight.controller === controller) {
      clearInterval(stepTimer);
      netWifiInflight = null;
    } else {
      clearInterval(stepTimer);
    }
    throw e;
  } finally {
    clearTimeout(abortTimer);
  }
}

onClick("net-wifi-enterprise", () => {
  const d = el("net-eap-dialog");
  if (!d) return;
  if (typeof d.showModal === "function") d.showModal();
  el("net-eap-ssid")?.focus();
});


onClick("net-eap-cancel", () => {
  const d = el("net-eap-dialog");
  if (d && typeof d.close === "function") d.close();
});

onClick("net-eap-go", async () => {
  const ssid = (el("net-eap-ssid")?.value || "").trim();
  const identity = (el("net-eap-identity")?.value || "").trim();
  const password = el("net-eap-password")?.value || "";
  const eapMethod = el("net-eap-method")?.value || "PEAP";
  const phase2 = el("net-eap-phase2")?.value || "MSCHAPV2";
  const anonymousIdentity = (el("net-eap-anon")?.value || "").trim();
  const skipCertVerify = el("net-eap-skip-cert")?.checked || false;

  if (!ssid) {
    showMessage({ kind: "warn", title: "Enterprise Wi-Fi", body: "<p>Enter the network name (SSID).</p>" });
    el("net-eap-ssid")?.focus();
    return;
  }
  if (!identity) {
    showMessage({ kind: "warn", title: "Enterprise Wi-Fi", body: "<p>Enter your username (identity).</p>" });
    el("net-eap-identity")?.focus();
    return;
  }
  if (!password && eapMethod !== "TLS") {
    showMessage({ kind: "warn", title: "Enterprise Wi-Fi", body: "<p>Enter your password.</p>" });
    el("net-eap-password")?.focus();
    return;
  }

  const d = el("net-eap-dialog");
  if (d && typeof d.close === "function") d.close();

  const goBtn = el("net-eap-go");
  if (goBtn) goBtn.disabled = true;

  try {
    const j = await connectWifiEnterprise({
      ssid, identity, password, eapMethod, phase2, anonymousIdentity, skipCertVerify,
    });
    if (!j) return;

    if (j.ok) {
      const ip = Array.isArray(j.ip_addresses) && j.ip_addresses.length > 0
        ? j.ip_addresses.join(", ")
        : "(no IPv4 yet)";
      showWifiProgress({
        title: `Connected to ${ssid} (802.1X)`,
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
      void loadIpPanel();
    } else {
      const err = (j && j.error) || "802.1X authentication failed.";
      const details = [];
      if (j && j.stdout) details.push(j.stdout);
      if (j && j.stderr) details.push(j.stderr);
      if (j && j.stage) details.push(`Stage: ${j.stage}`);
      showMessage({
        kind: "error",
        title: `Could not connect to ${ssid} (802.1X)`,
        subtitle: j && j.stage === "dhcp" ? "No IP address" : "Authentication failed",
        body: `<p style="margin:0 0 0.5rem">${escapeHtml(String(err))}</p>
          <details class="advanced-details" style="margin-top:0.4rem">
            <summary>Debug details</summary>
            <pre style="margin:0.4rem 0;font-size:0.78rem;white-space:pre-wrap;max-height:12rem;overflow:auto">${escapeHtml(details.join("\n") || "(no output)")}</pre>
          </details>`,
        actions: [
          { label: "Try again", variant: "primary", onClick: () => { closeMessageDialog(); el("net-wifi-enterprise")?.click(); } },
          { label: "Close" },
        ],
      });
    }
  } catch (e) {
    const msg = (e && e.name === "AbortError")
      ? "Enterprise Wi-Fi connect timed out or was cancelled."
      : String(e);
    showWifiProgress({
      title: "Enterprise Wi-Fi failed",
      sub: msg,
      kind: "error",
      actions: [{ label: "Close", onClick: hideWifiProgress }],
    });
  } finally {
    if (goBtn) goBtn.disabled = false;
  }
});

const netEapPw = el("net-eap-password");
if (netEapPw) {
  netEapPw.addEventListener("keydown", (e) => {
    if (e.key === "Enter") { e.preventDefault(); el("net-eap-go")?.click(); }
  });
}

let aboutLoaded = false;
async function loadAboutVersion() {
  if (aboutLoaded) return;
  aboutLoaded = true;
  const display = el("about-version-display");
  if (!display) return;
  try {
    const j = await postRun({ op: "version", params: {} });
    const text = (j.stdout || j.stderr || j.error || "").trim();
    const lines = text.split("\n").map((s) => s.trim()).filter(Boolean);
    if (!lines.length) {
      display.innerHTML = '<p class="hint">Version information unavailable.</p>';
      return;
    }
    const dl = document.createElement("dl");
    dl.className = "kv-grid";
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
    display.innerHTML = "";
    display.appendChild(dl);
  } catch (e) {
    display.innerHTML = `<p class="hint" style="color:var(--error)">Could not load version: ${escapeHtml(String(e && e.message ? e.message : e))}</p>`;
  }
}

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

/**
 * Typed phrase confirmation for destructive disk operations (kiosk-safe).
 * @param {string} message
 * @param {string} expectedExact
 * @returns {Promise<boolean>}
 */
function showPhraseConfirm(message, expectedExact) {
  return new Promise((resolve) => {
    const dlg = document.getElementById("phrase-dialog");
    const msg = document.getElementById("phrase-dialog-msg");
    const inp = document.getElementById("phrase-dialog-input");
    const okBtn = document.getElementById("phrase-dialog-ok");
    const cancelBtn = document.getElementById("phrase-dialog-cancel");
    if (!dlg || !msg || !inp || !okBtn || !cancelBtn) {
      resolve(false);
      return;
    }
    msg.textContent = message;
    inp.value = "";
    dlg.showModal();
    queueMicrotask(() => inp.focus());

    function finish(result) {
      dlg.close();
      okBtn.removeEventListener("click", onOk);
      cancelBtn.removeEventListener("click", onCancel);
      dlg.removeEventListener("cancel", onNat);
      inp.removeEventListener("keydown", onKey);
      resolve(result);
    }
    function onOk() {
      if (inp.value.trim() !== expectedExact) {
        void showMessage({
          kind: "warn",
          title: "Phrase mismatch",
          body: "The text did not match exactly (including spaces and capitals).",
        });
        return;
      }
      finish(true);
    }
    function onCancel() {
      finish(false);
    }
    function onNat(ev) {
      ev.preventDefault();
      finish(false);
    }
    function onKey(ev) {
      if (ev.key === "Enter") {
        ev.preventDefault();
        onOk();
      }
    }
    okBtn.addEventListener("click", onOk);
    cancelBtn.addEventListener("click", onCancel);
    dlg.addEventListener("cancel", onNat);
    inp.addEventListener("keydown", onKey);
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

el("btn-off")?.addEventListener("click", async () => {
  if (!await showConfirm("Shut down this computer?")) return;
  showShutdownOverlay("Shutting down…");
  try {
    await postRun({ op: "poweroff" });
  } catch {
    /* still halting; avoid surfacing fetch errors over the overlay */
  }
});

el("btn-screenshot-usb")?.addEventListener("click", async () => {
  const btn = el("btn-screenshot-usb");
  const prev = btn ? btn.textContent : "";
  if (btn) {
    btn.disabled = true;
    btn.textContent = "Saving…";
  }
  try {
    const r = await fetch("/api/v1/system/screenshot", {
      method: "POST",
      headers: recoveryMutationHeaders({ "Content-Type": "application/json" }),
      body: JSON.stringify({}),
    });
    const j = await r.json().catch(() => ({}));
    if (j && j.ok && j.path) {
      const flushOk = j.flushed === true;
      const releaseOk = j.released_clean === true;
      const flushNotes =
        Array.isArray(j.flush_notes) && j.flush_notes.length
          ? j.flush_notes.map((x) => escapeHtml(String(x))).join("; ")
          : "";
      const releaseNotes =
        Array.isArray(j.release_notes) && j.release_notes.length
          ? j.release_notes.map((x) => escapeHtml(String(x))).join("; ")
          : "";
      let flushLine = "";
      if (!flushOk && flushNotes) {
        flushLine = `<p style="color:var(--muted);font-size:0.9rem;line-height:1.45;margin-top:0.65rem">Screenshot saved, but flush reported: ${flushNotes}</p>`;
      } else if (!flushOk) {
        flushLine = `<p style="color:var(--muted);font-size:0.9rem;line-height:1.45;margin-top:0.65rem">Screenshot saved; flush did not fully confirm. Wait for the activity light before unplugging.</p>`;
      }
      let releaseLine = "";
      if (releaseOk) {
        releaseLine = `<p style="color:var(--muted);font-size:0.9rem;line-height:1.45;margin-top:0.65rem">The volume was cleanly unmounted and put back online so Windows is less likely to ask to scan the stick. You can still wait for the activity light before unplugging.</p>`;
      } else if (releaseNotes) {
        releaseLine = `<p style="color:var(--muted);font-size:0.9rem;line-height:1.45;margin-top:0.65rem">Could not fully release the volume (${releaseNotes}). Windows may still suggest scanning the drive; running that once is usually fine if the screenshot file looks good.</p>`;
      } else {
        releaseLine = `<p style="color:var(--muted);font-size:0.9rem;line-height:1.45;margin-top:0.65rem">Windows may suggest scanning the stick if it was unplugged without a clean release. That is usually a filesystem bookkeeping flag, not necessarily corruption.</p>`;
      }
      const allOk = flushOk && releaseOk;
      showMessage({
        kind: allOk ? "ok" : "warn",
        title: allOk ? "Screenshot saved" : "Screenshot saved (read the note)",
        body: `<p>Saved to the USB drive:</p><p class="cli-path-copy">${escapeHtml(j.path)}</p>${flushLine}${releaseLine}`,
        subtitle: j.bytes ? `${j.bytes} bytes` : undefined,
      });
      return;
    }
    const err = (j && j.error) || "Could not save screenshot.";
    showMessage({
      kind: "warn",
      title: "Screenshot not saved",
      body: `<p>${escapeHtml(String(err))}</p><p style="color:var(--muted);font-size:0.92rem;line-height:1.45;margin-top:0.75rem">Plug in a writable USB stick. The recovery image stores files under <code>/media/bsafe/</code> in a <code>screens</code> folder. If you have several drives, the first writable volume under <code>/media/bsafe</code> is used.</p>`,
      details: j || null,
    });
  } catch (e) {
    showMessage({
      kind: "error",
      title: "Screenshot request failed",
      body: escapeHtml(String(e)),
    });
  } finally {
    if (btn) {
      btn.disabled = false;
      btn.textContent = prev || "Screenshot to USB";
    }
  }
});

el("btn-reboot")?.addEventListener("click", async () => {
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
  const hint = ov.querySelector(".startup-overlay__hint");
  const deadline = Date.now() + 15000;
  let ok = false;
  while (Date.now() < deadline) {
    try {
      const r = await fetch("/api/health", { cache: "no-store" });
      if (r.ok) {
        ok = true;
        if (hint) hint.textContent = "Connected. Loading recovery view…";
        break;
      }
    } catch {
      /* retry */
    }
    await new Promise((res) => setTimeout(res, 280));
  }
  if (!ok) {
    if (hint) hint.textContent = "Recovery API is slow; you can still use the tabs below.";
  }
  // Smooth first paint: hide overlay as soon as API is reachable, then warm up
  // non-critical data in the background instead of blocking UI reveal.
  ov.classList.add("startup-overlay--hide");
  setTimeout(() => {
    try {
      ov.remove();
    } catch {
      /* ignore */
    }
  }, 400);
  void loadDriveMap().catch(() => {
    /* ignore */
  });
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

  cliSetStatus("", "Idle");
}

cliWire();

wireSecretFieldInteractionFix();
wireRecoverRepoPasswordMirrors();
wireRecoverRepoPasswordSessionOpt();
recoverSessionPwApplyStored();

showTab("recover");
void dismissStartupOverlay();
loadDriveMap();
