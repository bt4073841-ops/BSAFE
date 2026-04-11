<?php
/**
 * Docs page: User docs (everyone), API Reference (everyone), Admin CLI (admin only).
 * Uses validated $section from router (validation_doc_section). Do not overwrite with raw segment.
 */
$base = $basePath ?? '';
$showAdminDocs = !empty($_SESSION['bsafe_admin_ok']);
$adminSectionIds = ['api', 'admin-cli'];

// Redirect non-admins away from admin-only sections before any output
if (in_array($section, $adminSectionIds, true) && !$showAdminDocs) {
    header('Location: ' . ($basePath ?? '') . '/docs', true, 302);
    exit;
}

$userSections = [
    'overview'   => ['title' => 'Overview', 'html' => docs_overview()],
    'agent'      => ['title' => 'Agent', 'html' => docs_agent()],
    'manager'    => ['title' => 'Manager', 'html' => docs_manager()],
    'portal'     => ['title' => 'Portal', 'html' => docs_portal()],
    'licensing'  => ['title' => 'Licensing', 'html' => docs_licensing()],
    'recovery'   => ['title' => 'Recovery USB', 'html' => docs_recovery_winpe()],
    'faq'        => ['title' => 'FAQ', 'html' => docs_faq()],
];

$adminSections = [
    'api'        => ['title' => 'API Reference', 'html' => docs_api_reference()],
    'admin-cli'  => ['title' => 'Admin CLI', 'html' => docs_admin_cli()],
];

$allSections = $userSections + $adminSections;
$current = $allSections[$section] ?? $allSections['overview'];
$pageTitle = 'BSAFE Docs - ' . $current['title'];
$activeNav = 'docs';
?>
<div class="wrap-wide docs-page-wide">
  <header class="portal-page-header">
    <h1>Documentation</h1>
    <p class="subtitle">BSAFE Agent, Manager, and this licensing portal</p>
    <p class="docs-lead">Step-by-step guidance with screenshots where available. Product UIs evolve; your installed version may differ slightly from the figures. Click any image to open a full-size preview.</p>
  </header>
  <nav class="admin-tabs" aria-label="Documentation sections">
    <?php foreach ($userSections as $key => $val): ?>
    <a href="<?= $base ?>/docs/<?= htmlspecialchars($key, ENT_QUOTES, 'UTF-8') ?>"<?= $key === $section ? ' class="admin-tab-active"' : '' ?>><?= esc_title($val['title']) ?></a>
    <?php endforeach; ?>
    <?php if ($showAdminDocs): foreach ($adminSections as $key => $val): ?>
    <a href="<?= $base ?>/docs/<?= htmlspecialchars($key, ENT_QUOTES, 'UTF-8') ?>"<?= $key === $section ? ' class="admin-tab-active"' : '' ?>><?= esc_title($val['title']) ?></a>
    <?php endforeach; endif; ?>
  </nav>
  <article class="card docs-card-body">
    <h3 class="docs-card-title"><?= esc_title($current['title']) ?></h3>
    <div class="docs-prose">
    <?= $current['html'] ?>
    </div>
  </article>
</div>
<div class="docs-lightbox" id="docsLightbox" hidden aria-hidden="true">
  <button type="button" class="docs-lightbox-close" id="docsLightboxClose" aria-label="Close image preview">Close</button>
  <img id="docsLightboxImage" src="" alt="">
</div>
<script>
(function(){
  var lightbox = document.getElementById('docsLightbox');
  var lightboxImg = document.getElementById('docsLightboxImage');
  var closeBtn = document.getElementById('docsLightboxClose');
  if (!lightbox || !lightboxImg || !closeBtn) return;
  function closeLightbox() {
    lightbox.hidden = true;
    lightbox.setAttribute('aria-hidden', 'true');
    lightboxImg.removeAttribute('src');
    lightboxImg.alt = '';
    document.body.classList.remove('docs-lightbox-open');
  }
  document.addEventListener('click', function (ev) {
    var trigger = ev.target && ev.target.closest ? ev.target.closest('.docs-figure-link') : null;
    if (trigger) {
      ev.preventDefault();
      lightboxImg.src = trigger.getAttribute('href') || '';
      lightboxImg.alt = trigger.getAttribute('data-full-alt') || '';
      lightbox.hidden = false;
      lightbox.setAttribute('aria-hidden', 'false');
      document.body.classList.add('docs-lightbox-open');
      return;
    }
    if (ev.target === lightbox || ev.target === closeBtn) {
      closeLightbox();
    }
  });
  document.addEventListener('keydown', function (ev) {
    if (ev.key === 'Escape' && !lightbox.hidden) closeLightbox();
  });
})();
</script>
<?php
/** @return non-empty-string */
function docs_portal_root(): string {
    return defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : dirname(__DIR__);
}

function docs_doc_png_path(string $filename): string {
    return docs_portal_root() . DIRECTORY_SEPARATOR . 'public' . DIRECTORY_SEPARATOR . 'images' . DIRECTORY_SEPARATOR . 'docs' . DIRECTORY_SEPARATOR . basename($filename);
}

/**
 * Responsive figure for /images/docs/*.png (skipped if file missing).
 *
 * @return string HTML or empty string
 */
function docs_figure(string $base, string $filename, string $alt, string $caption = ''): string {
    if (!is_file(docs_doc_png_path($filename))) {
        return '';
    }
    $baseTrim = rtrim($base, '/');
    $src = htmlspecialchars($baseTrim . '/images/docs/' . rawurlencode(basename($filename)), ENT_QUOTES, 'UTF-8');
    $altEsc = htmlspecialchars($alt, ENT_QUOTES, 'UTF-8');
    $html = '<figure class="docs-figure"><a class="docs-figure-link" href="' . $src . '" data-full-alt="' . $altEsc . '" aria-label="Open full size image"><span class="docs-figure-frame"><img src="' . $src . '" alt="' . $altEsc . '" loading="lazy"></span></a>';
    if ($caption !== '') {
        $html .= '<figcaption>' . htmlspecialchars($caption, ENT_QUOTES, 'UTF-8') . '</figcaption>';
    }
    return $html . '</figure>';
}

/**
 * Highlight box for security or workflow notes (body is plain text, escaped).
 */
function docs_callout(string $kind, string $title, string $body): string {
    $allowed = ['note', 'tip', 'important'];
    if (!in_array($kind, $allowed, true)) {
        $kind = 'note';
    }
    $t = htmlspecialchars($title, ENT_QUOTES, 'UTF-8');
    $b = htmlspecialchars($body, ENT_QUOTES, 'UTF-8');
    return '<div class="docs-callout docs-callout-' . $kind . '"><span class="docs-callout-title">' . $t . '</span> ' . $b . '</div>';
}

function docs_overview() {
    global $BRANDING;
    $b = $GLOBALS['basePath'] ?? '';
    $agentShot = docs_figure($b, 'agent-backup-landing.png', 'BSAFE Agent Choose Backup Action screen', 'BSAFE Agent opens on Backup: Choose Backup Action (Destination, Plan, List).');
    $mgrShot = docs_figure($b, 'manager-dashboard-overview.png', 'BSAFE Manager dashboard', 'BSAFE Manager web dashboard: status summary and registered agents.');
    $strip = '';
    if ($agentShot !== '' || $mgrShot !== '') {
        $strip = '<p class="docs-section-label">Product snapshots</p><div class="docs-hero-strip">' . $agentShot . $mgrShot . '</div>';
    }
    return '<p class="docs-intro">BSAFE is a block-level backup and recovery platform for Windows. Three components work together:</p>
<ul class="docs-list">
  <li><strong>Agent</strong> – The backup engine. A desktop app (<strong>BSAFE Agent</strong>) and CLI for backup, restore, and licensing on each machine.</li>
  <li><strong>Manager</strong> – A secure web dashboard you host, for join keys, monitoring, and optional remote commands.</li>
  <li><strong>Portal</strong> – This website: Store, Account, Downloads, and the licensing server.</li>
</ul>
<p class="mt-1">Need a bootable recovery USB? See <a href="' . $b . '/docs/recovery">Recovery USB (WinPE)</a>.</p>' . $strip . '
<h4 class="mt-2">Quick start</h4>
<ol class="docs-list">
  <li>Create an account and get a license from the <a href="' . $b . '/store">Store</a>.</li>
  <li>Download the Agent from <a href="' . $b . '/downloads">Downloads</a>.</li>
  <li>Install BSAFE Agent and open the desktop app.</li>
  <li>In <strong>License</strong>, enter your licensing server URL and license key, then activate. In <strong>Backup</strong>, choose <strong>Destination</strong> or <strong>Plan</strong> to create your first backup.</li>
</ol>';
}

function docs_agent() {
    global $BRANDING;
    $b = $GLOBALS['basePath'] ?? '';
    $figBackup = docs_figure($b, 'agent-backup-landing.png', 'BSAFE Agent backup landing', 'After install, the app opens on Backup: Destination, Plan, and List. There is no separate home screen.');
    $figLic = docs_figure($b, 'agent-license-tab.png', 'BSAFE Agent License section', 'License: licensing server URL, license key, Activate / Status.');
    $figManage = docs_figure($b, 'agent-manage-tab.png', 'BSAFE Agent Manage section', 'Manage: BSAFE Manager URL and API key (not on the License screen).');
    $pair = '';
    if ($figLic !== '' && $figManage !== '') {
        $pair = '<div class="docs-figure-grid">' . $figLic . $figManage . '</div>';
    } else {
        $pair = $figLic . $figManage;
    }
    $figRepoBrowser = docs_figure($b, 'agent-recover-repo-browser.png', 'BSAFE Agent Repo browser window', 'Repo browser: paths, filter, and Save selected to folder.');
    return '<p class="docs-intro">The <strong>BSAFE Agent</strong> is the backup engine on each Windows machine. Day-to-day work is done in the desktop app (<code>bsafe_ui.exe</code>); the window title is <strong>BSAFE Agent</strong>.</p>' . $figBackup . '
<h4 class="mt-2">Requirements and install</h4>
<ul class="docs-list">
  <li>Windows 10 / Windows Server 2016 or later (x64)</li>
  <li>No separate .NET install for the GUI when using the official MSI (self-contained Agent app)</li>
  <li>Administrator privileges where the engine uses VSS or bare-metal workflows</li>
  <li>Installer from <a href="' . $b . '/downloads">Downloads</a></li>
</ul>
<p>Silent install and optional properties:</p>
<pre>msiexec /i bsafe_agent.msi /qn LICENSE_SERVER_URL="https://api.example.com" MANAGER_JOIN_KEY="your-join-key"</pre>
<p>Use <code>/qn</code> for a quiet install. <code>NOSTART=1</code> skips opening the app when setup finishes.</p>
<h4 class="mt-2">License and Manager</h4>
<p>Use <strong>License</strong> for this portal&apos;s URL and your <code>BSAFE-...</code> key. Use <strong>Manage</strong> only if your org uses BSAFE Manager (dashboard URL and API key).</p>' . $pair . '
<h4 class="mt-2">Backup destinations (where data is stored)</h4>
<p>Under <strong>Backup</strong> → <strong>Destination</strong>, <strong>Manage Locations</strong> lists your repositories: each has a short <strong>Name</strong>, a folder <strong>Path</strong> (local drive or UNC such as <code>\\server\share\BSAFE</code>), optional <strong>Username</strong> / <strong>Password</strong> for SMB, and <strong>Test read/write</strong> before you rely on the path. Saved credentials let the Windows service reach network shares for scheduled backups.</p>
<h4 class="mt-2">Plans (what is backed up)</h4>
<p><strong>Plan</strong> opens <strong>Create or Edit Plan</strong>: pick a destination, plan name, <strong>Plan Type</strong> (<code>incremental</code> for normal volumes, or <code>bare_metal</code> for whole-disk imaging), retention (<strong>Keep Days</strong>), and <strong>Volumes and Disks</strong> (add drive letters or a physical disk from the dropdown). Optional: <strong>Include transient OS files</strong> (pagefile, hibernation file, temp, Recycle Bin).</p>
<p>Folder-level or cloud-sync paths (for example OneDrive under your profile) can be included from the <code>bsafe.exe</code> CLI with <code>--include-path</code> or <code>--include-cloud-folders</code>; the GUI selects whole volumes or disks.</p>
' . docs_callout('note', 'Roadmap: cloud storage (ideas, not a release commitment)', 'Engineering is planning richer backup locations: native object-storage targets (S3-compatible, Azure Blob, and similar), typed destinations in the UI instead of a single path field, OAuth and key-based credentials where appropriate, and clear rules for which providers work on WinPE recovery media. Until that ships, repositories stay folder-based (local or SMB); you can still reach many hosted file shares today if Windows sees them as a normal path. Timelines and technical breakdowns live in the product source documentation (for example storage and location design notes); this portal only summarizes direction.') . '
<h4 class="mt-2">Encryption at rest</h4>
<p>Enable <strong>Encrypt backup (AES-256-GCM at rest)</strong> and set an <strong>encryption password</strong> (at least 8 characters). On <strong>Save</strong>, the password is stored in <strong>Windows Credential Manager</strong> so scheduled backups can run without a prompt. The same password is required in <strong>Recover</strong> when you open an encrypted repository.</p>' .
    docs_callout('important', 'Protect your encryption password', 'If you lose the encryption password, encrypted backup data cannot be recovered. After any password change, open the plan, enter the new password, and Save again.') . '
<h4 class="mt-2">Running backups and automation</h4>
<ol class="docs-list">
  <li><strong>Destination</strong> first if you need a new repo path.</li>
  <li><strong>Plan</strong> to define the job, then <strong>Save</strong>.</li>
  <li><strong>List</strong> → <strong>Backup Plans</strong> → <strong>Refresh</strong>, then run from the row or open <strong>Edit plan</strong> and <strong>Run Plan</strong>.</li>
  <li><strong>Logs</strong> and the <strong>BSAFEService</strong> Windows service show whether scheduled jobs are healthy.</li>
</ol>
<p>The command line remains available for Server Core, scripting, and advanced use.</p>
<h4 class="mt-2">Recover and Repo browser</h4>
<p><strong>Recover</strong> walks through choosing an action (including <strong>Browse Files</strong>), pointing at <code>bsafe.bst</code> or a manifest (<code>.bsm</code> / <code>.bdm</code>), optional SMB credentials, then a snapshot. The snapshot list shows <strong>Source size</strong> (protected disk or volume capacity from backup metadata) and <strong>Backup size</strong> (approximate pack bytes for that restore point; can be much smaller than the source thanks to compression and skipping unused blocks). For a disk backup, the volume picker shows the same pair for each volume inside the disk image.</p>
<p>For file-level restore, the separate <strong>Repo browser</strong> window lists folders and files, supports a path bar and filter, and <strong>Save selected to folder…</strong> copies data to this PC. Catalog browsing is <strong>read-only</strong> toward the repository (listing and preview use safe recovery commands; they do not change backup data). What you can open on disk still follows <strong>normal Windows and SMB permissions</strong> for the account that performs the work (the BSAFE service and any credentials you configured). On WinPE, the recovery app title is <strong>BSAFE Recovery</strong>; the same Repo browser behavior applies. <strong>Double-click</strong> a folder to open it; <strong>double-click</strong> a file to extract a temporary copy and open it, or select items and use <strong>Save selected to folder…</strong>. Full line formats for automation live in the product tree: <code>docs/developer/bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html</code>.</p>' .
    docs_figure($b, 'agent-recover-landing.png', 'BSAFE Agent Recover', 'Recover: choose action, repository, and snapshot.') .
    $figRepoBrowser . '
<h4 class="mt-2">Reports, Logs, About</h4>
<p><strong>Reports</strong> configures email reporting and the scheduler catch-up grace window. <strong>Logs</strong> shows service output; use <strong>Status</strong> for a quick health check. <strong>About</strong> shows version and update options.</p>' .
    docs_figure($b, 'agent-reports-tab.png', 'BSAFE Agent Reports', 'Configure Reporting and scheduler catch-up.') .
    '<div class="docs-figure-grid">' . docs_figure($b, 'agent-logs-tab.png', 'BSAFE Agent Logs', 'Logs and Status.') . docs_figure($b, 'agent-about-tab.png', 'BSAFE Agent About', 'Version and updates.') . '</div>
<h4 class="mt-2">Recovery USB (WinPE)</h4>
<p class="mt-1">To create a bootable BSAFE recovery stick on a Windows PC, install the <strong>Windows ADK</strong> and <strong>WinPE</strong> add-on, then use <strong>Manage</strong> → <strong>Recovery USB (WinPE)</strong> in the Agent. Step-by-step instructions (Microsoft downloads, which features to select, and the Create recovery USB flow) are in <a href="' . $b . '/docs/recovery">Recovery USB (WinPE)</a>.</p>';
}

function docs_manager() {
    $b = $GLOBALS['basePath'] ?? '';
    $login = docs_figure($b, 'manager-login.png', 'BSAFE Manager sign-in', 'Open your Manager URL and sign in.');
    $dash = docs_figure($b, 'manager-dashboard-overview.png', 'Manager dashboard overview', 'Summary cards and the list of registered agents.');
    $settings = docs_figure($b, 'manager-settings-portal-link.png', 'Manager settings and portal link', 'Optional: link this Manager to your portal account (manager app ID and key from My account).');
    $machine = docs_figure($b, 'manager-machine-licensing-card.png', 'Machine detail and licensing', 'Drill into a machine for licensing actions and remote commands.');
    $audit = docs_figure($b, 'manager-audit-log.png', 'Manager audit log', 'Review sign-ins and administrative actions.');
    return '<p class="docs-intro">BSAFE Manager is a secure <strong>web dashboard</strong> you host on your network. Operators use it to register agents, watch health, and run approved remote actions.</p>
<ul class="docs-list">
  <li>Create and manage join keys so machines can register automatically</li>
  <li>View machines, licenses, and backup status</li>
  <li>Trigger remote commands (e.g. backup) on managed machines</li>
</ul>
<h4 class="mt-2">Installation</h4>
<p class="mt-1">Download the Manager from the <a href="' . $b . '/downloads">Downloads</a> page. Install on a central machine (e.g. your workstation or a server).</p>
<p class="docs-section-label">Screens</p>' . $login . '
<h4 class="mt-2">Dashboard</h4>' . $dash . '
<h4 class="mt-2">Joining machines</h4>
<p class="mt-1">Create a join key in the Manager. On each Agent machine, most teams use the GUI <strong>Manage</strong> section to enter the Manager URL and API key. The command line (<code>bsafe.exe set-server</code>) is available for headless or scripted deployment. Once saved successfully, the machine appears in the dashboard.</p>
<h4 class="mt-2">Updates</h4>
<p class="mt-1">The Manager checks the portal for Agent updates. When a new release is published, managed Agents are notified.</p>
<h4 class="mt-2">Licensing overview (optional)</h4>
<p class="mt-1">In <strong>Settings</strong>, you can connect the Manager to your account on this website using a <strong>manager app ID</strong> and one-time <strong>manager key</strong> from <strong>My account → BSAFE Manager connection</strong>.</p>' . $settings . '
<h4 class="mt-2">Machine actions</h4>' . $machine . '
<h4 class="mt-2">Recover and remote browsing</h4>
<p class="mt-1">On a machine&apos;s <strong>Recover</strong> tab you can open the agent&apos;s repository, browse packs, load snapshot catalogs, and queue file extract to a path on the agent. Snapshot and disk-volume tables include <strong>Source size</strong> and <strong>Backup size</strong> so operators can compare protected capacity to repository footprint. Catalog and repo-tree browsing from Manager is <strong>read-only</strong> with respect to backup content (operators do not mutate the repository through these views). The agent only returns paths and listings that <strong>Windows and SMB allow</strong> for the BSAFE service account and any UNC credentials you enter, same idea as on the agent&apos;s own <strong>BSAFE Recovery</strong> / Repo browser flows. <strong>Browse agent computer</strong> lists drives and folders remotely (click rows to select; <strong>double-click</strong> a folder in the snapshot catalog to drill in). See the offline guide <code>USER_MANAGER_RECOVER_REMOTE.html</code> in the product documentation package, and <code>docs/developer/bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html</code> for integrators.</p>' .
    docs_figure($b, 'manager-machine-recover-tab.png', 'Manager Recover tab', 'Recover tab on a selected machine.') .
    docs_figure($b, 'manager-remote-fs-modal.png', 'Manager remote filesystem modal', 'Browse agent computer.') .
    docs_figure($b, 'manager-commands-tab.png', 'Manager Commands', 'Commands panel.') . '
<h4 class="mt-2">Audit log</h4>' . $audit;
}

function docs_portal() {
    $b = $GLOBALS['basePath'] ?? '';
    return '<p class="docs-intro">This website is your <strong>licensing portal</strong>: accounts, store checkout, downloads, and self-service license management.</p>
<h4 class="mt-2">Sign in / Sign out</h4>
<p class="mt-1">Use <strong>Sign in</strong> in the nav to access your Account, Store checkout, and Downloads. When signed in, <strong>Sign out</strong> clears your session.</p>
<h4 class="mt-2">Store</h4>
<p class="mt-1">Choose a plan and get a license. Free plans (Trial, Nonprofit) create a license immediately. <strong>Subscriptions</strong> (monthly) are billed automatically via Stripe after checkout. <strong>Perpetual</strong> is a one-time payment. PayPal is only offered for perpetual purchases; subscriptions use card through Stripe. See the <a href="' . $b . '/refund-policy">refund policy</a> for returns and billing questions.</p>
<h4 class="mt-2">Account</h4>
<p class="mt-1">View your licenses, machines, and profile. Revoke machines, update your details, and generate Manager connection pairs (<code>bsapp_...</code> + <code>bsm_...</code>) under <strong>BSAFE Manager connection</strong>. If you have a Stripe customer on file, <strong>Subscription &amp; billing</strong> opens Stripe&apos;s customer portal so you can update payment methods, download invoices, or cancel (you keep access until the period you already paid for ends).</p>
<h4 class="mt-2">Downloads</h4>
<p class="mt-1">Get the Agent MSI and Manager installer. New releases appear here when published by an admin.</p>';
}

function docs_licensing() {
    $b = $GLOBALS['basePath'] ?? '';
    return '<p class="docs-intro">Licenses are activated against this server; each machine caches a signed entitlement for offline grace.</p>
<h4>How it works</h4>
<ol class="docs-list">
  <li><strong>Get a license</strong> – Store or admin assignment.</li>
  <li><strong>Activate</strong> on each machine: <code>bsafe.exe license-activate --license-key BSAFE-xxxx --license-server https://...</code></li>
  <li>The server returns a signed <strong>entitlement token</strong> (JWT) with the plan policy.</li>
  <li>BSAFE caches the token. You can run backups offline for a grace period (typically up to about 7 days) while the cached token is still valid; when it expires, refresh requires reaching the licensing server again.</li>
  <li>You do not need a separate token file to restore. Point the agent or recovery tools at an existing backup repo: <strong>restore, verify, browse, list,</strong> and related read-only commands run <strong>without</strong> a machine license, because value is in creating backups under a licensed install.</li>
  <li>On <strong>Windows PE</strong> or recovery media, use the <strong>BSAFE Recovery</strong> build (recovery mode). Typical PE use is restore-only. To run <code>backup</code> into an existing repo from a recovery environment, use <code>--recovery-mode</code> as in the product docs.</li>
  <li>To <strong>build</strong> recovery USB/WinPE media on a full Windows install, follow <a href="' . $b . '/docs/recovery">Recovery USB (WinPE)</a> (ADK, WinPE optional components, and the Agent wizard).</li>
</ol>
<h4 class="mt-2">Plans</h4>
<table class="docs-table mt-1">
  <tr><th>Plan</th><th>Machines</th><th>Notes</th></tr>
  <tr><td>Trial</td><td>1</td><td>1 week full operation, one per email</td></tr>
  <tr><td>Home</td><td>1&ndash;10</td><td>$7.99/machine/month</td></tr>
  <tr><td>Small Business</td><td>Min 11&ndash;100</td><td>$6.99/machine/month</td></tr>
  <tr><td>Enterprise</td><td>100+</td><td>Contact for pricing</td></tr>
  <tr><td>Reseller</td><td>1+</td><td>Contact for pricing</td></tr>
  <tr><td>Nonprofit</td><td>1&ndash;20</td><td>Discounted for verified nonprofits</td></tr>
</table>
<h4 class="mt-2">Moving a license</h4>
<p class="mt-1">Deactivate the old machine (Account page or <code>license-revoke</code>), then activate on the new machine.</p>';
}

function docs_faq() {
    return '<h4>Do I need internet for backups?</h4>
<p class="mt-1">No. After activation the token is cached for up to 7 days. Backups work offline during that window.</p>
<h4 class="mt-2">What if the licensing server is down?</h4>
<p class="mt-1">The Agent keeps a cached entitlement token. While it is still valid, backups can run offline. When it is too old, normal backup on a full install needs a successful refresh to the licensing server. You do not need a separate token file to restore: point the agent at an existing repo; <strong>restore, verify, browse, list,</strong> and related read-only commands run <strong>without</strong> a machine license on a standard install, because value is in creating backups under a licensed install.</p>
<p class="mt-1">On <strong>Windows PE</strong> or recovery media, use the <strong>BSAFE Recovery</strong> build (recovery mode). Typical PE use is restore-only. To run <code>backup</code> into an existing repo from a recovery environment, use <code>--recovery-mode</code> as in the product docs.</p>
<h4 class="mt-2">Can I move a license to another machine?</h4>
<p class="mt-1">Yes. Deactivate the old machine first (Account page or revoke), then activate on the new machine.</p>
<h4 class="mt-2">Is my data encrypted?</h4>
<p class="mt-1">License API traffic uses HTTPS. When you enable encryption on a backup plan, data is protected <strong>at rest</strong> in the repository (AES-256-GCM) using the password you set in BSAFE Agent.</p>';
}

/**
 * WinPE / recovery USB: ADK install, WinPE add-on, BSAFE PE Builder.
 */
function docs_recovery_winpe(): string {
    $b = $GLOBALS['basePath'] ?? '';
    $msAdk = 'https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install';
    return '<p class="docs-intro">Install Microsoft&apos;s <strong>Windows Assessment and Deployment Kit (ADK)</strong> and <strong>WinPE</strong> optional components on a Windows PC, then use <strong>BSAFE PE Builder</strong> (separate MSI) to create a <strong>bootable BSAFE recovery USB</strong> or ISO. BSAFE does not redistribute WinPE; your PC supplies it through the ADK.</p>'
        . docs_callout('important', 'The USB volume will be erased', 'Recovery media creation formats the USB you select. Confirm the drive letter. Remove other removable drives if you are unsure which disk is correct.')
        . '<h4 class="mt-2">What BSAFE adds vs what Microsoft adds</h4>
<ul class="docs-list">
  <li><strong>BSAFE</strong> builds <code>bsafe_recovery.exe</code>, the recovery GUI, boot scripts (for example <code>BsafePeBoot.vbs</code>), optional splash HTA, and WinPE desktop branding, and merges them into the image using <code>tools\\Build-RecoveryIso.ps1</code> from the product source.</li>
  <li><strong>Microsoft</strong> supplies the WinPE base image, optional component <code>.cab</code> files under <code>WinPE_OCs</code>, and ADK tools: <code>copype</code>, DISM, and <code>MakeWinPEMedia</code>.</li>
</ul>
<h4 class="mt-2">Requirements</h4>
<ul class="docs-list">
  <li>64-bit Windows 10 or Windows 11 <strong>build PC</strong> (not the computer you are recovering).</li>
  <li>Administrator rights when the build runs (User Account Control).</li>
  <li>Internet access to download ADK installers from Microsoft.</li>
  <li>USB flash drive (8&nbsp;GB or larger recommended).</li>
  <li><strong>BSAFE PE Builder (MSI)</strong> installs <code>BSAFE.PeBuilder.exe</code>, <code>tools\\Build-RecoveryIso.ps1</code>, <code>tools\\Run-BuildRecoveryIso-Ui.ps1</code>, and pre-built recovery binaries next to the app. Use this on a technician or build PC; a normal <strong>BSAFE Agent</strong> install does not include the PE build bundle.</li>
  <li>Developers building from a full source tree can still run <code>tools\\Build-RecoveryIso.ps1</code> manually; that path needs MSBuild and the .NET SDK when not using the PE Builder MSI staging.</li>
  <li><strong>MSBuild</strong> and the <strong>.NET SDK</strong> are required only when building from a <strong>source tree</strong> without the PE Builder bundle (the MSI path uses pre-staged binaries).</li>
</ul>
<h4 class="mt-2">Step 1: Download the Windows ADK</h4>
<ol class="docs-list">
  <li>Open Microsoft&apos;s installer page: <a href="' . htmlspecialchars($msAdk, ENT_QUOTES, 'UTF-8') . '" rel="noopener noreferrer" target="_blank">Windows Assessment and Deployment Kit (ADK)</a>.</li>
  <li>Download the ADK for your Windows version. If Microsoft offers a separate <strong>Windows PE add-on</strong> for that ADK release, download it too and install in the order the installer describes.</li>
</ol>
<h4 class="mt-2">Step 2: Select features during setup</h4>
<p class="mt-1">Include at least:</p>
<ul class="docs-list">
  <li><strong>Deployment Tools</strong> (provides <code>copype</code>, DISM usage for images, and <code>MakeWinPEMedia</code> for USB or ISO).</li>
  <li><strong>Windows Preinstallation Environment (WinPE)</strong> so optional WinPE packages install under your Windows Kits folder.</li>
</ul>
' . docs_callout('tip', 'Verify after install', 'In <strong>BSAFE PE Builder</strong>, use <strong>Check again</strong> or the setup guide link so the app re-tests for the ADK and WinPE files before you start a build.') . '
<h4 class="mt-2">Step 3: Create the USB or ISO in BSAFE PE Builder</h4>
<ol class="docs-list">
  <li>Install <strong>BSAFE PE Builder</strong> from its MSI on the same PC where the ADK and WinPE are installed.</li>
  <li>Open <strong>BSAFE PE Builder</strong> from the Start menu.</li>
  <li>Confirm the app detects the ADK and WinPE (use in-app setup links if something is missing).</li>
  <li>Choose USB or ISO, select the target drive when using USB, then click <strong>Start build</strong> and approve the UAC prompt.</li>
  <li>Wait for the elevated PowerShell window to finish; do not unplug the USB early.</li>
</ol>
<p class="mt-1">You can copy the PowerShell command from <strong>Advanced</strong> in PE Builder if you prefer to run the script from <strong>Deployment and Imaging Tools Environment</strong>. Product reference: <code>docs/developer/bsafe/PE_RECOVERY.html</code> in the source tree.</p>
<h4 class="mt-2">Browsing backups from BSAFE Recovery</h4>
<p class="mt-1">After boot, the <strong>BSAFE Recovery</strong> app can open the <strong>Repo browser</strong> for files and folders inside a snapshot. That browsing is <strong>read-only</strong> for the repository; extract actions write only where you choose on the PC. Access to paths on local disks and shares still follows <strong>normal user and share permissions</strong> for the session.</p>
<h4 class="mt-2">Not available from BSAFE Agent or Manager</h4>
<p class="mt-1">WinPE media creation is not queued through the Agent or Manager; it requires the PE Builder app (or a developer checkout) on a machine with the ADK.</p>
<h4 class="mt-2">Linux recovery media</h4>
<p class="mt-1">A separate <strong>Linux live ISO</strong> with BSAFE recovery tools is built from <code>recovery-linux/</code> in the product tree (not WinPE).</p>
<p class="mt-1"><a href="' . htmlspecialchars($b . '/docs/agent', ENT_QUOTES, 'UTF-8') . '">← Back to Agent docs</a></p>';
}

function docs_api_reference() {
    return '<p class="text-muted mb-1">For administrators and integrators. The API base path may include <code>/index.php</code> depending on server configuration.</p>
<h4>Authentication</h4>
<p class="mt-1">Most authenticated calls use <code>Authorization: Bearer &lt;token&gt;</code>. Obtain a portal session JWT with <code>POST /api/auth/login</code> and <code>{"email":"...","password":"..."}</code>. <strong>Manager connection keys</strong> (<code>bsm_...</code>) also use Bearer auth and require header <code>X-BSAFE-Manager-App-Id: &lt;bsapp_...&gt;</code> for current keys.</p>
<h4 class="mt-2">License (Agent, no portal login)</h4>
<table class="docs-table mt-1">
  <tr><th>Method</th><th>Path</th><th>Description</th></tr>
  <tr><td>POST</td><td><code>/api/licenses/activate</code></td><td>Activate license on a machine (license key in body)</td></tr>
  <tr><td>POST</td><td><code>/api/licenses/refresh</code></td><td>Refresh entitlement token</td></tr>
  <tr><td>GET</td><td><code>/api/plans</code></td><td>List plans (no auth)</td></tr>
</table>
<h4 class="mt-2">Account</h4>
<table class="docs-table mt-1">
  <tr><th>Method</th><th>Path</th><th>Description</th></tr>
  <tr><td>GET</td><td><code>/api/account/overview</code></td><td>Profile (<code>local_password_auth</code>: false for Google/Microsoft-only accounts), licenses, machines, linked identities</td></tr>
  <tr><td>POST</td><td><code>/api/account/profile</code></td><td>Update profile</td></tr>
  <tr><td>POST</td><td><code>/api/account/password</code></td><td>Change portal password. Fails with a clear error when <code>local_password_auth</code> is false (external sign-in only). CSRF.</td></tr>
  <tr><td>POST</td><td><code>/api/account/delete</code></td><td>Self-delete. Portal-password accounts: body <code>{"password":"..."}</code>. External-only accounts: <code>{"confirmEmail":"same@email"}</code> (must match account email). CSRF.</td></tr>
  <tr><td>POST</td><td><code>/api/licenses/revoke</code></td><td>Deactivate a machine. Body: <code>{"licenseKey":"...","machineId":"..."}</code>. Browser session: CSRF + cookie JWT. <code>Authorization: Bearer</code> (portal JWT or Manager connection key + <code>X-BSAFE-Manager-App-Id</code>): CSRF not required.</td></tr>
  <tr><td>GET</td><td><code>/api/account/manager-tokens</code></td><td>List manager connections (label, <code>appPublicId</code>, dates; no secrets)</td></tr>
  <tr><td>POST</td><td><code>/api/account/manager-tokens</code></td><td>Create pair. Body: <code>{"label":"optional"}</code>. Response includes <code>appId</code> (<code>bsapp_</code>…) and <code>token</code> once (<code>bsm_</code>…). CSRF.</td></tr>
  <tr><td>DELETE</td><td><code>/api/account/manager-tokens/&lt;id&gt;</code></td><td>Revoke a connection. CSRF.</td></tr>
  <tr><td>PATCH</td><td><code>/api/account/manager-tokens/&lt;id&gt;</code></td><td>Rename a connection. Body: <code>{"label":"..."}</code> (max 120 chars; empty becomes default label). CSRF.</td></tr>
  <tr><td>POST</td><td><code>/api/account/billing-portal</code></td><td>Returns <code>{"url":"..."}</code> for Stripe Customer Portal (manage card, invoices, cancel subscription). Requires signed-in user with a stored Stripe customer id. CSRF.</td></tr>
</table>
<p class="text-muted mt-1">Session JWT from login works for browser and scripted API clients. Manager keys need both <code>Authorization: Bearer &lt;bsm_…&gt;</code> and <code>X-BSAFE-Manager-App-Id: &lt;bsapp_…&gt;</code> except legacy connection rows that have no app id.</p>
<h4 class="mt-2">Store</h4>
<p><code>POST /api/store/create-checkout</code> – Start checkout. Body includes <code>planId</code>, <code>seats</code>, <code>purchaseType</code> (<code>subscription</code> or <code>perpetual</code>), and <code>paymentMethod</code> (<code>card</code> or <code>paypal</code>). Subscriptions use Stripe Checkout in subscription mode (recurring); PayPal is rejected for <code>subscription</code>. Free plans create a license directly. CSRF.</p>
<p><code>POST /api/store/create-upgrade-checkout</code> – Upgrade plan or convert subscription to perpetual for a license you own. Body: <code>licenseId</code>, <code>newPlanId</code>, optional <code>newType</code> (<code>subscription</code> or <code>perpetual</code>), optional <code>seats</code>, <code>paymentMethod</code> (<code>card</code> or <code>paypal</code>). Cannot move a perpetual license to subscription. CSRF.</p>
<p class="text-muted mt-1"><code>GET /api/store/locale</code> is USD-only for the public store. <code>POST /api/store/webhook</code> (Stripe): configure <code>checkout.session.completed</code>, <code>invoice.paid</code>, <code>customer.subscription.updated</code>, <code>customer.subscription.deleted</code>, and <code>invoice.payment_failed</code>. In the Stripe Dashboard, enable the Customer Portal. Catalog <code>stripe_price_map</code> subscription entries must be <strong>recurring</strong> monthly Price IDs, not one-time prices.</p>
<h4 class="mt-2">Updates</h4>
<p><code>POST /api/updates/check</code> – Agent/Manager check for new releases. Release metadata and download URLs are returned only when the license key and machine id match an active activation.</p>';
}

function docs_admin_cli() {
    return '<p class="text-muted mb-1">For site administrators. Run from the server where the licensing PHP app is installed. Requires <code>admin_secret</code> in config or <code>BSAFE_ADMIN_SECRET</code> env for mutating commands.</p>
<h4>Read-only commands</h4>
<pre>php admin.php show-plans
php admin.php list-users
php admin.php list-licenses
php admin.php list-activations
php admin.php list-admins</pre>
<h4 class="mt-2">Create user</h4>
<pre>php admin.php create-user --email user@example.com --password "Min8Chars!"</pre>
<h4 class="mt-2">Create admin</h4>
<pre>php admin.php create-admin [--email admin@example.com] [--password "Password"]</pre>
<h4 class="mt-2">Create license</h4>
<pre>php admin.php create-license --email user@example.com --plan-id trial|home|small_business|enterprise|reseller|not_for_profit [--seats N] [--perpetual|--expires-days N|--expires-at YYYY-MM-DD]</pre>
<p class="mt-1">User must exist first. Plans: <code>trial</code>, <code>home</code>, <code>small_business</code>, <code>enterprise</code>, <code>reseller</code>, <code>not_for_profit</code>. Use <code>--perpetual</code> (default) or <code>--expires-days 30</code> / <code>--expires-at 2026-12-31</code> for subscription licenses. Expiry emails (7d, 3d, 1d, expired) are sent when the cron runs daily.</p>
<h4 class="mt-2">Revoke machine</h4>
<pre>php admin.php revoke-machine --license-key BSAFE-xxx-xxx-xxx-xxx --machine-id "machine-id"</pre>
<p class="mt-1">Deactivates a machine from a license. The user can activate on a different machine.</p>
<h4 class="mt-2">Update license seats</h4>
<pre>php admin.php update-license-seats --license-id lic-xxx --seats N</pre>
<p class="mt-1">Change the seat limit for an existing license. Use <code>list-licenses</code> to get the license id. Cannot reduce below current activations; revoke machines first if needed.</p>';
}
?>
