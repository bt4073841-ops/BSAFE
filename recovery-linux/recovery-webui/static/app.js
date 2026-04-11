/* global fetch */

const API = "/api/v1/run";

const tabs = [
  { id: "recover", label: "Recover" },
  { id: "diagnostics", label: "Diagnostics" },
  { id: "network", label: "Network" },
  { id: "about", label: "About" },
];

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

async function runCli(op, params) {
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

document.getElementById("tabs").innerHTML = tabs
  .map(
    (t, i) =>
      `<button type="button" class="tab" role="tab" data-tab="${t.id}" aria-selected="${i === 0}">${t.label}</button>`,
  )
  .join("");

let diagLoaded = false;

function showTab(id) {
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

document.getElementById("tabs").addEventListener("click", (e) => {
  const b = e.target.closest(".tab");
  if (!b) return;
  showTab(b.dataset.tab);
});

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
onClick("net-wifi-status", () => getDiagText("/api/v1/system/wifi", "Wi-Fi / iwd"));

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
    background: "#000000",
    color: "#e4e9f4",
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

showTab("recover");
loadDriveMap();
