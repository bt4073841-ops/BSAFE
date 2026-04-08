/* global fetch */

const API = "/api/v1/run";

const tabs = [
  { id: "recover", label: "Recover" },
  { id: "diagnostics", label: "Diagnostics" },
  { id: "network", label: "Network" },
  { id: "about", label: "About" },
];

function el(id) {
  return document.getElementById(id);
}

function setOut(text, status) {
  el("out-text").textContent = text;
  if (status) el("out-status").textContent = status;
}

function appendOut(line) {
  const t = el("out-text");
  t.textContent += (t.textContent ? "\n" : "") + line;
  t.scrollTop = t.scrollHeight;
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
  const parts = [];
  if (j.argv) parts.push("$ " + j.argv.join(" "));
  if (j.stdout) parts.push(j.stdout);
  if (j.stderr) parts.push("stderr:\n" + j.stderr);
  if (j.error) parts.push("error: " + j.error);
  setOut(parts.filter(Boolean).join("\n\n"), j.ok ? "Done" : "Finished with errors");
}

document.getElementById("tabs").innerHTML = tabs
  .map(
    (t, i) =>
      `<button type="button" class="tab" role="tab" data-tab="${t.id}" aria-selected="${i === 0}">${t.label}</button>`,
  )
  .join("");

function showTab(id) {
  document.querySelectorAll(".tab").forEach((b) => {
    b.setAttribute("aria-selected", b.dataset.tab === id);
  });
  document.querySelectorAll(".panel").forEach((p) => p.classList.add("hidden"));
  const p = el("panel-" + id);
  if (p) p.classList.remove("hidden");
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

async function getDiag(url, label) {
  setOut("Loading…", label);
  try {
    const r = await fetch(url);
    const j = await r.json().catch(() => ({}));
    const text = j.stdout || j.stderr || j.error || (r.ok ? JSON.stringify(j) : `HTTP ${r.status}`);
    setOut(text, r.ok ? label : `${label} (error)`);
  } catch (e) {
    setOut(String(e), "Error");
  }
}

el("diag-lsblk").addEventListener("click", () => getDiag("/api/v1/system/lsblk", "lsblk"));
el("diag-ip").addEventListener("click", () => getDiag("/api/v1/system/ip", "IP"));
el("diag-wifi").addEventListener("click", () => getDiag("/api/v1/system/wifi", "Wi-Fi / iwd"));
el("diag-journal").addEventListener("click", () => getDiag("/api/v1/system/journal", "Journal"));
el("net-wifi-status").addEventListener("click", () => getDiag("/api/v1/system/wifi", "Wi-Fi / iwd"));

el("about-version").addEventListener("click", async () => {
  await runCli("version", {});
});
el("about-help").addEventListener("click", async () => {
  await runCli("help", {});
});

el("out-clear").addEventListener("click", () => setOut("", "Ready"));

el("btn-off").addEventListener("click", async () => {
  if (!confirm("Shut down this computer?")) return;
  await postRun({ op: "poweroff" });
  setOut("Power off requested.", "Shutting down");
});

el("btn-reboot").addEventListener("click", async () => {
  if (!confirm("Restart this computer?")) return;
  await postRun({ op: "reboot" });
  setOut("Reboot requested.", "Restarting");
});

showTab("recover");
