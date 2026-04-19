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

let netWifiPendingSsid = "";

/** WinPE-style browse wizard: 1 = Open backup, 2 = snapshot tools */
let recoverBrowseWizardStep = 1;

const RECOVER_WORK_COPY = {
  browse: {
    title: "Browse files",
    sub: "List snapshots, preview the repository, browse directories inside a snapshot, or extract a single file. Paths and output locations use the same drive letters as in WinPE.",
  },
  image: {
    title: "Restore to image",
    sub: "Write a snapshot to a raw image file on this machine (for example .img or a sparse file you later attach as a virtual disk). Run verify when you need a quick integrity check.",
  },
  baremetal: {
    title: "Bare metal recovery",
    sub: "Restore to a physical disk from a snapshot. Confirm the target in Diagnostics before you enable erase options in the restore form.",
  },
};

function applyRecoverCardFilter(kind) {
  document.querySelectorAll("#recover-view-work [data-recover-flows]").forEach((c) => {
    const flows = (c.dataset.recoverFlows || "").trim().split(/\s+/).filter(Boolean);
    const show = flows.length === 0 || flows.includes(kind);
    c.classList.toggle("hidden", !show);
  });
}

function recoveryShowHome() {
  recoverFlowKind = null;
  recoverBrowseWizardStep = 1;
  const home = el("recover-view-home");
  const work = el("recover-view-work");
  const crumb = el("recoverCrumb");
  const chrome = el("recover-work-chrome");
  const browseShell = el("recover-browse-shell");
  const wizardFoot = el("recover-wizard-footer");
  const cards = document.querySelector("#recover-view-work .cards");
  if (chrome) chrome.classList.remove("hidden");
  if (browseShell) browseShell.classList.add("hidden");
  if (wizardFoot) wizardFoot.classList.add("hidden");
  if (cards) cards.classList.remove("hidden");
  el("recover-browse-step1")?.classList.remove("hidden");
  el("recover-browse-step2")?.classList.add("hidden");
  if (home) home.classList.remove("hidden");
  if (work) work.classList.add("hidden");
  if (crumb) crumb.innerHTML = '<span class="bc-current">Recover</span>';
}

/**
 * @param {"browse"|"image"|"baremetal"} kind
 */
function recoverBrowseSetStep(step) {
  recoverBrowseWizardStep = step;
  const s1 = el("recover-browse-step1");
  const s2 = el("recover-browse-step2");
  const cards = document.querySelector("#recover-view-work .cards");
  const nextBtn = el("recover-wiz-next");
  const crumb = el("recoverCrumb");
  if (step === 1) {
    if (s1) s1.classList.remove("hidden");
    if (s2) s2.classList.add("hidden");
    if (cards) cards.classList.add("hidden");
    if (nextBtn) nextBtn.classList.remove("hidden");
    if (crumb) {
      crumb.innerHTML = `<button type="button" class="bc-link" id="recover-crumb-home">Action</button><span class="bc-sep">&gt;</span><button type="button" class="bc-link" id="recover-crumb-browse">Browse files</button><span class="bc-sep">&gt;</span><span class="bc-current">Open backup</span>`;
    }
  } else {
    if (s1) s1.classList.add("hidden");
    if (s2) s2.classList.remove("hidden");
    if (cards) cards.classList.remove("hidden");
    if (nextBtn) nextBtn.classList.add("hidden");
    if (crumb) {
      crumb.innerHTML = `<button type="button" class="bc-link" id="recover-crumb-home">Action</button><span class="bc-sep">&gt;</span><button type="button" class="bc-link" id="recover-crumb-browse">Browse files</button><span class="bc-sep">&gt;</span><button type="button" class="bc-link" id="recover-crumb-open">Open backup</button><span class="bc-sep">&gt;</span><span class="bc-current">Snapshot</span>`;
    }
    applyRecoverCardFilter("browse");
  }
}

function recoveryShowWork(kind) {
  if (kind !== "browse" && kind !== "image" && kind !== "baremetal") return;
  recoverFlowKind = kind;
  const home = el("recover-view-home");
  const work = el("recover-view-work");
  const chrome = el("recover-work-chrome");
  const browseShell = el("recover-browse-shell");
  const wizardFoot = el("recover-wizard-footer");
  const cards = document.querySelector("#recover-view-work .cards");
  const titleEl = el("recover-work-title");
  const subEl = el("recover-work-sub");
  const bareNote = el("recover-baremetal-callout");
  if (home) home.classList.add("hidden");
  if (work) work.classList.remove("hidden");

  if (kind === "browse") {
    if (chrome) chrome.classList.add("hidden");
    if (browseShell) browseShell.classList.remove("hidden");
    if (wizardFoot) wizardFoot.classList.remove("hidden");
    if (cards) cards.classList.add("hidden");
    if (bareNote) bareNote.classList.add("hidden");
    recoverBrowseWizardStep = 1;
    recoverBrowseSetStep(1);
    return;
  }

  if (chrome) chrome.classList.remove("hidden");
  if (browseShell) browseShell.classList.add("hidden");
  if (wizardFoot) wizardFoot.classList.add("hidden");
  if (cards) cards.classList.remove("hidden");
  el("recover-browse-step1")?.classList.remove("hidden");
  el("recover-browse-step2")?.classList.add("hidden");

  const meta = RECOVER_WORK_COPY[kind];
  if (titleEl) titleEl.textContent = meta.title;
  if (subEl) subEl.textContent = meta.sub;
  if (bareNote) bareNote.classList.toggle("hidden", kind !== "baremetal");
  const crumb = el("recoverCrumb");
  const stepLabel =
    kind === "baremetal" ? "Bare metal recovery" : kind === "image" ? "Restore to image" : "Browse files";
  if (crumb) {
    crumb.innerHTML = `<button type="button" class="bc-link" id="recover-crumb-home">Recover</button><span class="bc-sep">&gt;</span><span class="bc-current">${escapeHtml(stepLabel)}</span>`;
  }
  applyRecoverCardFilter(kind);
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

/** Strip localhost recovery URLs from CLI/diag output so the footer never looks like a browser page. */
function scrubRecoveryConsoleUrls(text) {
  if (text == null || text === "") return text;
  return String(text).replace(/https?:\/\/127\.0\.0\.1:8765\b\/?/gi, "");
}

function setOut(text, status) {
  el("out-text").textContent = scrubRecoveryConsoleUrls(text);
  if (status) el("out-status").textContent = status;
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
async function postRunStream(body, onLine) {
  let r;
  try {
    r = await fetch("/api/v1/run-stream", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
    });
  } catch (e) {
    return { ok: false, error: String(e) };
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
  const mode = document.querySelector(`input[name="${modeInput}"]:checked`)?.value || "manifest";
  if (mode === "latest") return { use_latest: true };
  if (mode === "at") {
    const p = el(atId).value.trim();
    return { at_prefix: p };
  }
  return { manifest: el(manifestId).value.trim() };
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

async function runCli(op, params) {
  if (isStreamingOp(op, params)) {
    return runCliStreaming(op, params);
  }
  setOut("Running…", `${op}`);
  const j = await postRun({ op, params });
  const { stdout, stderr } = formatCliText(op, j.stdout, j.stderr);
  const parts = [];
  const argvShow = formatArgvDisplay(j.argv);
  if (argvShow) parts.push("$ " + argvShow.join(" "));
  if (stdout) parts.push(stdout);
  if (stderr) parts.push("stderr:\n" + stderr);
  if (j.error) parts.push("error: " + applyWindowsPathVisual(String(j.error)));
  setOut(parts.filter(Boolean).join("\n\n"), j.ok ? "Done" : "Finished with errors");
}

async function runCliStreaming(op, params) {
  setOut("Starting…", `${op}`);
  const lines = [];
  let header = "";
  let lineCount = 0;
  let lastFlush = 0;
  const render = (status) => {
    const body = lines.join("\n");
    setOut([header, body].filter(Boolean).join("\n\n"), status);
  };
  const flushSoon = () => {
    const now = Date.now();
    if (now - lastFlush >= 250) {
      lastFlush = now;
      render(`${op} (${lineCount} lines)`);
    }
  };
  const result = await postRunStream({ op, params }, (msg) => {
    if (!msg || typeof msg !== "object") return;
    if (msg.event === "start") {
      const argvShow = formatArgvDisplay(msg.argv);
      if (argvShow) header = "$ " + argvShow.join(" ");
      render(`${op} (running)`);
      return;
    }
    if (msg.event === "line") {
      lines.push(applyWindowsPathVisual(String(msg.text == null ? "" : msg.text)));
      lineCount += 1;
      flushSoon();
      return;
    }
    if (msg.event === "done") {
      render(msg.ok ? "Done" : "Finished with errors");
    }
  });
  if (result.error) {
    lines.push("error: " + applyWindowsPathVisual(String(result.error)));
    render("Finished with errors");
    return;
  }
  if (Array.isArray(result.argv) && !header) {
    header = "$ " + formatArgvDisplay(result.argv).join(" ");
  }
  render(result.ok ? "Done" : `Finished with errors (exit ${result.code})`);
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
      return;
    }
    const sta = j.station || "—";
    const iwd = j.iwd_active ? "iwd running" : "iwd not active";
    const conn = j.connected_ssid ? `Connected: ${j.connected_ssid}` : "Not associated";
    meta.textContent = `Interface ${sta} · ${iwd} · ${conn}`;
    if (foot) foot.textContent = j.hint || "";
    renderWifiNetworkList(Array.isArray(j.networks) ? j.networks : []);
  } catch (e) {
    meta.textContent = "Could not load Wi-Fi list";
    if (foot) foot.textContent = String(e);
  }
}

function openWifiPassDialog(ssid) {
  const d = el("net-wifi-dialog");
  const lab = el("net-wifi-dialog-ssid");
  const pw = el("net-wifi-dialog-pw");
  if (!d || !lab || !pw) return;
  lab.textContent = ssid;
  pw.value = "";
  if (typeof d.showModal === "function") {
    d.showModal();
    pw.focus();
  }
}

async function connectWifiNetwork(ssid, passphrase) {
  try {
    setOut("Connecting…", "Wi-Fi");
    const r = await fetch("/api/v1/system/wifi/connect", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ ssid, passphrase: passphrase || undefined }),
    });
    const j = await r.json().catch(() => ({}));
    const parts = [];
    if (j.stdout) parts.push(String(j.stdout));
    if (j.stderr) parts.push("stderr:\n" + String(j.stderr));
    if (j.error) parts.push(String(j.error));
    if (j.ok === false && j.code != null) parts.push(`exit ${j.code}`);
    setOut(parts.filter(Boolean).join("\n\n") || JSON.stringify(j), j.ok ? "Wi-Fi" : "Wi-Fi (errors)");
    await loadWifiNetworks(false);
  } catch (e) {
    setOut(String(e), "Wi-Fi connect failed");
  }
}

async function submitWifiPassDialog() {
  const d = el("net-wifi-dialog");
  const pw = el("net-wifi-dialog-pw");
  const ssid = netWifiPendingSsid;
  if (!ssid || !pw) return;
  const pass = pw.value;
  if (typeof d?.close === "function") d.close();
  netWifiPendingSsid = "";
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
    if (t.id === "recover-crumb-browse") {
      e.preventDefault();
      if (recoverFlowKind === "browse") recoverBrowseSetStep(1);
      return;
    }
    if (t.id === "recover-crumb-open") {
      e.preventDefault();
      if (recoverFlowKind === "browse") recoverBrowseSetStep(1);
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
onClick("recover-wiz-next", () => {
  if (recoverFlowKind === "browse" && recoverBrowseWizardStep === 1) {
    recoverBrowseSetStep(2);
  }
});
onClick("recover-wiz-back", () => {
  if (recoverFlowKind === "browse" && recoverBrowseWizardStep === 2) {
    recoverBrowseSetStep(1);
    return;
  }
  if (recoverFlowKind === "browse" && recoverBrowseWizardStep === 1) {
    recoveryShowHome();
    return;
  }
});
onClick("recover-btn-smb", async () => {
  const shareEl = el("recover-smb-share");
  const userEl = el("recover-smb-user");
  const passEl = el("recover-smb-pass");
  const share = (shareEl?.value || "").trim();
  const user = (userEl?.value || "").trim();
  const pass = passEl?.value || "";
  if (!share) {
    setOut(
      "Enter a SMB share above first, for example //fileserver/Backups or \\\\fileserver\\Backups.\n\n"
        + "Then click Connect to SMB share. The recovery system will mount it under /mnt/smb and "
        + "fill the backup path field below with the mounted location.",
      "SMB",
    );
    shareEl?.focus();
    return;
  }
  setOut(`Connecting to ${share}…`, "SMB");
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
      // Drop the password from the form once it has been used; keep the
      // share + user so the operator can see what is mounted.
      if (passEl) passEl.value = "";
      const mp = String(j.mountpoint || "").trim();
      const pathEl = el("recover-backup-path");
      if (pathEl && mp) pathEl.value = mp;
      const lines = [
        `Mounted ${j.share || share} at ${mp || "(unknown)"}.`,
        "",
        `Backup path has been set to ${mp || "the mount point"}. Click Apply typed path to use it for List, Browse, Restore, and Get.`,
      ];
      if (j.stdout) lines.push("", j.stdout.trim());
      setOut(lines.join("\n"), "SMB");
    } else {
      const err = j.error || j.stderr || j.stdout || `mount failed (exit ${j.code ?? "?"})`;
      const tips = [
        `Could not mount ${share}.`,
        "",
        String(err).trim(),
        "",
        "Common fixes:",
        "  - Check the share path uses //SERVER/Share or \\\\SERVER\\Share (not a drive letter).",
        "  - For a domain account use DOMAIN\\user; leave both fields blank for guest access.",
        "  - On the Network tab, confirm you can reach the server.",
        "  - Some servers require SMB1; this UI mounts SMB3 only. Use a shell (Alt+F1) for legacy: sudo mount -t cifs //SERVER/Share /mnt/smb -o vers=1.0,...",
      ];
      setOut(tips.join("\n"), "SMB");
    }
  } catch (e) {
    setOut(String(e), "SMB connect failed");
  }
});
onClick("recover-btn-browse-bst", () => {
  el("recover-bst-file")?.click();
});
onClick("recover-btn-apply-path", () => {
  const p = el("recover-backup-path")?.value.trim() || "";
  if (!p) {
    setOut("Enter a backup path first (folder containing bsafe.bst, or path to .bst).", "Recover");
    return;
  }
  for (const id of ["list-repo", "browse-repo", "preview-repo", "get-repo"]) {
    const n = el(id);
    if (n) n.value = p;
  }
  setOut(`Applied repository path to all tools:\n${p}`, "Recover");
});
onClick("recover-btn-clear-path", () => {
  const p = el("recover-backup-path");
  if (p) p.value = "";
  const s = el("recover-smb-share");
  if (s) s.value = "";
  const u = el("recover-smb-user");
  if (u) u.value = "";
  const w = el("recover-smb-pass");
  if (w) w.value = "";
  for (const id of ["list-repo", "browse-repo", "preview-repo", "get-repo"]) {
    const n = el(id);
    if (n) n.value = "";
  }
  setOut("Cleared backup path and SMB share fields.", "Recover");
});

const recoverBstFile = el("recover-bst-file");
if (recoverBstFile) {
  recoverBstFile.addEventListener("change", () => {
    const f = recoverBstFile.files?.[0];
    recoverBstFile.value = "";
    if (!f) return;
    setOut(
      `Selected file name: ${f.name}\n\nBrowsers do not expose the full folder path. Type the folder that contains this file into "Backup path" (for example D:\\Backups or /mnt/smb/pc), then Apply typed path.`,
      "Recover",
    );
  });
}

onClick("logs-journal", () => getDiagText("/api/v1/system/journal", "Journal"));

document.querySelectorAll("[data-run]").forEach((btn) => {
  btn.addEventListener("click", async () => {
    const run = btn.dataset.run;
    try {
      if (run === "list") {
        const repo = el("list-repo").value.trim();
        const vol = el("list-vol").value.trim();
        const params = { repo };
        if (vol) params.volume = vol;
        await runCli("list", params);
      } else if (run === "repo_preview") {
        await runCli("repo_preview", { repo: el("preview-repo").value.trim() });
      } else if (run === "browse_list_dir") {
        await runCli("browse_list_dir", {
          repo: el("browse-repo").value.trim(),
          ...manifestParams("browse-manifest-mode", "browse-manifest", "browse-at"),
          path: el("browse-path").value.trim() || undefined,
        });
      } else if (run === "get") {
        const pw = el("get-pw").value;
        await runCli("get", {
          repo: el("get-repo").value.trim(),
          ...manifestParams("get-manifest-mode", "get-manifest", "get-at"),
          path: el("get-path").value.trim(),
          out: el("get-out").value.trim(),
          password: pw || undefined,
          best_effort: el("get-best").checked,
        });
      } else if (run === "restore") {
        const erase = el("restore-erase").checked;
        const confirmErase = el("restore-erase-confirm").checked;
        const workersRaw = el("restore-workers").value.trim();
        const params = {
          repo: el("restore-repo").value.trim(),
          ...manifestParams("restore-manifest-mode", "restore-manifest", "restore-at"),
          out: el("restore-out").value.trim(),
          password: el("restore-pw").value || undefined,
          best_effort: el("restore-best").checked,
          out_size: el("restore-out-size").value.trim() || undefined,
          extra_free: el("restore-extra-free").value.trim() || undefined,
          restore_workers: workersRaw ? parseInt(workersRaw, 10) : undefined,
          restore_pack_order: el("restore-pack-order").checked,
          erase_disk: erase,
          confirm_erase: confirmErase,
        };
        await runCli("restore", params);
      } else if (run === "verify") {
        await runCli("verify", {
          repo: el("verify-repo").value.trim(),
          ...manifestParams("verify-manifest-mode", "verify-manifest", "verify-at"),
          quick: el("verify-quick").checked,
          check_seal: el("verify-seal").checked,
          password: el("verify-pw").value || undefined,
        });
      }
    } catch (err) {
      setOut(String(err), "Request failed");
    }
  });
});

wireManifestRadios("browse-manifest-mode", "browse-manifest", "browse-at");
wireManifestRadios("get-manifest-mode", "get-manifest", "get-at");
wireManifestRadios("restore-manifest-mode", "restore-manifest", "restore-at");
wireManifestRadios("verify-manifest-mode", "verify-manifest", "verify-at");

async function getDiagText(url, label) {
  setOut("Loading…", label);
  try {
    const r = await fetch(url);
    const j = await r.json().catch(() => ({}));
    const text = j.stdout || j.stderr || j.error || (r.ok ? JSON.stringify(j) : `HTTP ${r.status}`);
    setOut(applyWindowsPathVisual(String(text)), r.ok ? label : `${label} (error)`);
  } catch (e) {
    setOut(String(e), "Error");
  }
}

function onClick(id, fn) {
  const n = el(id);
  if (n) n.addEventListener("click", fn);
}

onClick("diag-lsblk", () => getDiagText("/api/v1/system/lsblk", "lsblk (raw JSON)"));
onClick("diag-ip", () => loadIpPanel());
onClick("diag-wifi", () => getDiagText("/api/v1/system/wifi", "Wi-Fi / iwd"));
onClick("diag-journal", () => getDiagText("/api/v1/system/journal", "Journal"));
onClick("net-wifi-scan", () => void loadWifiNetworks(true));
onClick("net-open-diagnostics-ip", () => {
  showTab("diagnostics");
  diagLoaded = true;
  void loadIpPanel();
});
onClick("net-wifi-dialog-cancel", () => {
  const d = el("net-wifi-dialog");
  if (d && typeof d.close === "function") d.close();
  netWifiPendingSsid = "";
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
    if (open) {
      if (!confirm(`Connect to open network "${ssid}"?`)) return;
      void connectWifiNetwork(ssid, "");
      return;
    }
    netWifiPendingSsid = ssid;
    openWifiPassDialog(ssid);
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

onClick("out-clear", () => setOut("", "Ready"));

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
  if (!confirm("Shut down this computer?")) return;
  showShutdownOverlay("Shutting down…");
  try {
    await postRun({ op: "poweroff" });
  } catch {
    /* still halting; avoid surfacing fetch errors over the overlay */
  }
});

el("btn-reboot").addEventListener("click", async () => {
  if (!confirm("Restart this computer?")) return;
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

showTab("recover");
void dismissStartupOverlay();
loadDriveMap();
