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
    'flashback'  => ['title' => 'Flashback', 'html' => docs_flashback()],
    'manager'    => ['title' => 'Manager', 'html' => docs_manager()],
    'portal'     => ['title' => 'Portal', 'html' => docs_portal()],
    'licensing'  => ['title' => 'Licensing', 'html' => docs_licensing()],
    'recovery'   => ['title' => 'Recovery USB', 'html' => docs_recovery_winpe()],
    'roadmap'    => ['title' => 'Roadmap', 'html' => docs_roadmap()],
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
    $agentShot = docs_figure($b, 'agent-backup-landing.png', 'BSAFE Agent Choose Backup Action screen', 'BSAFE Agent opens on Backup with three action cards: Locations, Plan, and List.');
    $mgrShot = docs_figure($b, 'manager-dashboard-overview.png', 'BSAFE Manager dashboard', 'BSAFE Manager web dashboard: summary cards, fleet alerts, and registered agents.');
    $strip = '';
    if ($agentShot !== '' || $mgrShot !== '') {
        $strip = '<p class="docs-section-label">Product snapshots</p><div class="docs-hero-strip">' . $agentShot . $mgrShot . '</div>';
    }
    return '<p class="docs-intro">BSAFE is a block-level backup and recovery platform for Windows. Core components protect your machines; optional add-ons extend day-to-day recover:</p>
<ul class="docs-list">
  <li><strong>Agent</strong> - The backup engine installed on each Windows machine. Includes a desktop app (<strong>BSAFE Agent</strong>), a background Windows service for scheduled backups, and a command-line tool for scripting.</li>
  <li><strong>Manager</strong> - A secure web dashboard you host on your network. Operators use it to monitor agents, manage join keys, trigger remote backups, browse agent filesystems, and handle licensing across the fleet.</li>
  <li><strong>Portal</strong> - This website. Purchase licenses in the Store, manage your account and machines, download installers, and access documentation.</li>
  <li><strong>Flashback</strong> (optional MSI) - Explorer right-click previous-versions checks against Agent backups. See <a href="' . $b . '/docs/flashback">Flashback</a>.</li>
</ul>
<p class="mt-1">Need a bootable recovery USB? See <a href="' . $b . '/docs/recovery">Recovery USB (WinPE)</a>.</p>' . $strip . '
<h4 class="mt-2">Quick start</h4>
<ol class="docs-list">
  <li><strong>Create an account</strong> on this portal and choose a plan from the <a href="' . $b . '/store">Store</a>. Free trials are available.</li>
  <li><strong>Download</strong> the Agent installer from <a href="' . $b . '/downloads">Downloads</a>.</li>
  <li><strong>Install</strong> the BSAFE Agent MSI. The installer registers the background service and adds the app to your Start menu.</li>
  <li>Open <strong>BSAFE Agent</strong>. Go to <strong>License</strong> and enter your licensing server URL and license key, then click <strong>Activate</strong>.</li>
  <li>In <strong>Backup</strong>, click <strong>Locations</strong> to add a backup destination (local drive or network share), then click <strong>Plan</strong> to create your first backup plan.</li>
  <li>Optionally install <strong>BSAFE Manager</strong> on a central machine to monitor and manage all your agents from a web browser.</li>
</ol>
<h4 class="mt-2">Where to go next</h4>
<ul class="docs-list">
  <li><a href="' . $b . '/docs/agent">Agent</a> - Detailed guide for the BSAFE Agent desktop app and all its screens.</li>
  <li><a href="' . $b . '/docs/flashback">Flashback</a> - Explorer previous-versions add-on (right-click recover check).</li>
  <li><a href="' . $b . '/docs/manager">Manager</a> - Setting up and using the Manager web dashboard.</li>
  <li><a href="' . $b . '/docs/portal">Portal</a> - Navigating your account, store, downloads, and billing.</li>
  <li><a href="' . $b . '/docs/licensing">Licensing</a> - How licensing, activation, and plans work.</li>
  <li><a href="' . $b . '/docs/recovery">Recovery USB</a> - Building a bootable WinPE recovery drive.</li>
  <li><a href="' . $b . '/docs/roadmap">Roadmap</a> - Where the product is heading (hosted web manager, cloud storage destinations).</li>
  <li><a href="' . $b . '/docs/faq">FAQ</a> - Common questions answered.</li>
</ul>';
}

function docs_agent() {
    global $BRANDING;
    $b = $GLOBALS['basePath'] ?? '';
    $figBackup = docs_figure($b, 'agent-backup-landing.png', 'BSAFE Agent backup landing', 'BSAFE Agent opens on Backup with three action cards: Locations, Plan, and List.');
    $figLocations = docs_figure($b, 'agent-backup-locations.png', 'BSAFE Agent Manage Locations', 'Manage Locations: add, edit, and test backup destinations.');
    $figPlanEditor = docs_figure($b, 'agent-backup-plan-editor.png', 'BSAFE Agent Plan editor', 'Create or Edit Plan: choose a location, plan name, type, and retention days.');
    $figPlanAdvanced = docs_figure($b, 'agent-backup-plan-advanced.png', 'BSAFE Agent Plan advanced options', 'Plan page 2: encryption, volumes and disks, transient files, and schedule.');
    $figPlansList = docs_figure($b, 'agent-backup-plans-list.png', 'BSAFE Agent Backup Plans list', 'Backup Plans list: view status, run, edit, or delete plans.');
    $figLic = docs_figure($b, 'agent-license-tab.png', 'BSAFE Agent License section', 'License: licensing server URL, license key, Activate, Refresh, Status, and Clear Cache.');
    $figManage = docs_figure($b, 'agent-manage-tab.png', 'BSAFE Agent Manage section', 'Manage: BSAFE Manager URL, connection key, TLS options, Save, and Test Connection.');
    $figRecover = docs_figure($b, 'agent-recover-landing.png', 'BSAFE Agent Recover', 'Recover: choose Browse Files, Restore to Image, or Bare Metal Recovery.');
    $figRepoBrowser = docs_figure($b, 'agent-recover-repo-browser.png', 'BSAFE Agent Repo browser window', 'Repo browser: navigate folders, filter files, and Save selected to folder.');
    $figReportsLanding = docs_figure($b, 'agent-reports-tab.png', 'BSAFE Agent Reports landing', 'Reports landing: Connection Settings and Report Selections cards.');
    $figReportsConn = docs_figure($b, 'agent-reports-connection.png', 'BSAFE Agent Reports Connection Settings', 'Connection Settings: SMTP server, TLS, authentication, and scheduler catch-up window.');
    $figReportsSel = docs_figure($b, 'agent-reports-selections.png', 'BSAFE Agent Report Selections', 'Report Selections: choose which events trigger email notifications.');
    $figLogsEvents = docs_figure($b, 'agent-logs-events.png', 'BSAFE Agent Logs Events view', 'Logs Events view: timeline of backup events, errors, and status checks.');
    $figLogsRaw = docs_figure($b, 'agent-logs-raw.png', 'BSAFE Agent Logs Raw view', 'Logs Raw view: detailed service output for troubleshooting.');
    $figAbout = docs_figure($b, 'agent-about-tab.png', 'BSAFE Agent About', 'About: version info, update checks, and support links.');

    $licManagePair = '';
    if ($figLic !== '' && $figManage !== '') {
        $licManagePair = '<div class="docs-figure-grid">' . $figLic . $figManage . '</div>';
    } else {
        $licManagePair = $figLic . $figManage;
    }

    return '<p class="docs-intro">The <strong>BSAFE Agent</strong> is the backup engine installed on each Windows machine. The desktop app (<strong>BSAFE Agent</strong>) provides a visual interface for all backup, recovery, licensing, and reporting tasks. A background Windows service handles scheduled backups, and a command-line tool (<code>bsafe.exe</code>) is available for scripting and Server Core environments.</p>

<h4 class="mt-2">Requirements and install</h4>
<ul class="docs-list">
  <li>Windows 10 / Windows Server 2016 or later (x64)</li>
  <li>No separate .NET install needed when using the official MSI (the Agent app is self-contained)</li>
  <li>Administrator privileges for VSS snapshots and bare-metal workflows</li>
  <li>Download the installer from <a href="' . $b . '/downloads">Downloads</a></li>
</ul>
<p>The MSI installer registers the <strong>BSAFEService</strong> Windows service (auto-start), adds <code>bsafe.exe</code> to the system PATH, creates a Start menu shortcut, and opens the desktop app.</p>
<p>For automated deployments, use silent install:</p>
<pre>msiexec /i bsafe_agent.msi /qn LICENSE_SERVER_URL="https://api.example.com" MANAGER_JOIN_KEY="your-join-key"</pre>
<p>Add <code>NOSTART=1</code> to skip opening the app after install.</p>

<h4 class="mt-2">App layout</h4>
<p>The BSAFE Agent window has a navigation bar across the top with seven sections: <strong>Backup</strong>, <strong>Recover</strong>, <strong>Reports</strong>, <strong>Manage</strong>, <strong>License</strong>, <strong>Logs</strong>, and <strong>About</strong>. When a backup or restore is running, a progress bar appears at the bottom of the window with pause and stop controls.</p>

<h4 class="mt-2">License (activating your license)</h4>
<p>Before you can run backups, activate your license. Open the <strong>License</strong> section and enter:</p>
<ul class="docs-list">
  <li><strong>License server URL</strong> - The address of this portal (shown on your account page).</li>
  <li><strong>License Key</strong> - Your <code>BSAFE-...</code> key from your account or purchase confirmation email.</li>
</ul>
<p>Click <strong>Activate</strong>. A green status badge confirms activation. Use <strong>Refresh</strong> to renew the cached token, <strong>Status</strong> to check the current state, and <strong>Clear Cache</strong> if you need to re-enter credentials.</p>' . $figLic . '

<h4 class="mt-2">Manage (connecting to BSAFE Manager)</h4>
<p>If your organisation uses <strong>BSAFE Manager</strong>, open the <strong>Manage</strong> section to connect this agent to the dashboard:</p>
<ul class="docs-list">
  <li><strong>Manager URL</strong> - The HTTPS address of your Manager server (e.g. <code>https://manager.internal:8443</code>).</li>
  <li><strong>Connection Key</strong> - The join key created in the Manager dashboard.</li>
</ul>
<p>Click <strong>Save</strong>, then <strong>Test Connection</strong> to verify. If the Manager uses a self-signed certificate, tick <strong>Manager HTTPS / TLS</strong> (ignore cert errors). Once connected, this machine appears in the Manager dashboard.</p>' . $figManage . '

<h4 class="mt-2">Backup</h4>
<p>The <strong>Backup</strong> section is where you set up and run backups. It opens on a landing screen with three action cards:</p>
<ul class="docs-list">
  <li><strong>Locations</strong> - Add and manage backup destinations (where data is stored).</li>
  <li><strong>Plan</strong> - Create or edit a backup plan (what to back up, how often, encryption).</li>
  <li><strong>List</strong> - View all saved plans, check their status, and trigger a backup.</li>
</ul>' . $figBackup . '

<h4 class="mt-2">Backup > Locations (managing backup destinations)</h4>
<p>Click <strong>Locations</strong> to open <strong>Manage Locations</strong>. Here you add the storage paths where BSAFE keeps your backup repositories.</p>
<ul class="docs-list">
  <li><strong>Name</strong> - A short label for this destination (e.g. "NAS Backups", "USB Drive").</li>
  <li><strong>Path</strong> - A local folder (e.g. <code>E:\Backups</code>) or UNC network share (e.g. <code>\\\\server\\share\\BSAFE</code>). Use the browse button to pick a folder.</li>
  <li><strong>Username / Password</strong> - Optional credentials for UNC/SMB shares. These are stored in Windows Credential Manager so scheduled backups can access the share without prompting.</li>
</ul>
<p>Click <strong>Test read/write</strong> to verify BSAFE can access the path before you save. The list shows all your locations with <strong>Edit</strong> and <strong>Delete</strong> buttons for each.</p>' . $figLocations . '

<h4 class="mt-2">Backup > Plan (creating a backup plan)</h4>
<p>Click <strong>Plan</strong> to open the plan editor. The editor has two pages:</p>
<p><strong>Page 1 - Basics:</strong></p>
<ul class="docs-list">
  <li><strong>Location</strong> - Select one of your saved destinations from the dropdown.</li>
  <li><strong>Plan Name</strong> - A descriptive name (e.g. "Daily C Drive", "Full Disk Backup").</li>
  <li><strong>Plan Type</strong> - <code>incremental</code> for volume-level backups (the most common choice) or <code>bare_metal</code> for whole-disk imaging.</li>
  <li><strong>Keep Days</strong> - How many days of restore points to retain. Older backups are cleaned up automatically.</li>
</ul>' . $figPlanEditor . '
<p><strong>Page 2 - Advanced options</strong> (click <strong>Continue</strong>):</p>
<ul class="docs-list">
  <li><strong>Encrypt backup (AES-256-GCM at rest)</strong> - Tick to encrypt all backup data. Enter an encryption password (at least 8 characters). The password is stored in Windows Credential Manager for scheduled runs.</li>
  <li><strong>Volumes and Disks</strong> - Use the dropdown and <strong>Add</strong> button to select which drives or disks to back up. Remove volumes you do not need.</li>
  <li><strong>Include transient OS files</strong> - Whether to include pagefile, hibernation file, temp folders, and Recycle Bin. Excluding these saves space without affecting recoverability.</li>
  <li><strong>Schedule</strong> - Set which days to run (weekday checkboxes or <strong>Every day</strong>), the time interval, and start/end hours. The BSAFEService runs these automatically in the background.</li>
</ul>
<p>Click <strong>Save</strong> to store the plan, or <strong>Run Plan</strong> to trigger an immediate backup.</p>' . $figPlanAdvanced .
    docs_callout('important', 'Protect your encryption password', 'If you lose the encryption password, encrypted backup data cannot be recovered. Keep a copy somewhere safe. After changing your password, open the plan, enter the new password, and Save again.') . '

<h4 class="mt-2">Backup > List (viewing and running plans)</h4>
<p>Click <strong>List</strong> to see all your saved backup plans in a table. Each row shows:</p>
<ul class="docs-list">
  <li><strong>Name</strong> and <strong>Type</strong> (incremental or bare_metal)</li>
  <li><strong>Last Status</strong> - Whether the most recent backup succeeded, failed, or is pending</li>
  <li><strong>Snapshots</strong> - How many restore points exist</li>
  <li><strong>Retention</strong> - The configured keep-days</li>
  <li><strong>Schedule</strong> - When the plan runs automatically</li>
</ul>
<p>Each row has action buttons to <strong>Run backup</strong> (start now), <strong>Edit plan</strong> (open the editor), or <strong>Delete plan</strong>. Use <strong>Refresh</strong> to reload the list after changes.</p>' . $figPlansList . '

<h4 class="mt-2">Recover</h4>
<p>The <strong>Recover</strong> section walks you through restoring data from a backup. It opens with three action cards:</p>
<ul class="docs-list">
  <li><strong>Browse Files</strong> - Open a snapshot in the Repo browser to explore folders and extract individual files without restoring an entire volume.</li>
  <li><strong>Restore to Image</strong> - Recover a snapshot into a virtual disk image (VHDX, VHD, IMG, or WIM format) that you can mount or boot from.</li>
  <li><strong>Bare Metal Recovery</strong> - Restore a snapshot directly to a physical disk. Used for disaster recovery to rebuild a machine from scratch.</li>
</ul>' . $figRecover . '
<p>All three paths follow a wizard: <strong>Choose action</strong> > <strong>Open backup</strong> (point to the <code>bsafe.bst</code> file in your repository) > <strong>Review backup</strong> (summary and optional decryption password) > <strong>Select snapshot</strong> (choose a restore point by date). The snapshot list shows <strong>Source size</strong> (the original volume/disk capacity) and <strong>Backup size</strong> (how much space the backup data uses in the repository).</p>

<h4 class="mt-2">Recover > Repo browser</h4>
<p>When you choose <strong>Browse Files</strong> and select a snapshot, the <strong>Repo browser</strong> window opens. It works like a simple file explorer:</p>
<ul class="docs-list">
  <li>Navigate with the <strong>path bar</strong> and <strong>Up</strong> button</li>
  <li>Use the <strong>Filter</strong> box to search for files by name</li>
  <li><strong>Double-click</strong> a folder to open it; <strong>double-click</strong> a file to extract and preview it</li>
  <li>Select files and click <strong>Save selected to folder...</strong> to extract them to your local machine</li>
</ul>
<p>Browsing is read-only toward the repository: it does not modify your backup data.</p>' . $figRepoBrowser . '

<h4 class="mt-2">BSAFE Flashback (Explorer)</h4>
<p>Optionally install <strong>BSAFE Flashback</strong> (<code>bsafe_flashback.msi</code>) for a right-click <strong>BSAFE Flashback</strong> menu on files and folders. It asks the Agent service whether you can write that live path and maps it into backup-catalog form. Snapshot list and extract from Explorer arrive in a later update; until then use <strong>Recover → Browse Files</strong> for file extract. Full guide: <a href="' . $b . '/docs/flashback">Flashback</a>.</p>

<h4 class="mt-2">Reports</h4>
<p>The <strong>Reports</strong> section configures email notifications so you are alerted when backups succeed, fail, or when other events occur. It has two sub-sections:</p>' . $figReportsLanding . '

<h4 class="mt-2">Reports > Connection Settings</h4>
<p>Click <strong>Connection Settings</strong> to configure how emails are sent:</p>
<ul class="docs-list">
  <li><strong>Email To / From</strong> - The recipient and sender addresses for notifications.</li>
  <li><strong>SMTP Host, Port, Use TLS</strong> - Your mail server details.</li>
  <li><strong>Authentication</strong> - Choose between <strong>Password</strong> (standard SMTP login) or <strong>OAuth2 (M365 / Google)</strong> for modern authentication.</li>
  <li>For OAuth2: enter the <strong>Provider</strong>, <strong>Client ID</strong>, <strong>Client Secret</strong>, and <strong>Tenant ID</strong> (M365 only).</li>
</ul>
<p>Use <strong>Test</strong> to send a test email and verify your settings. At the bottom, the <strong>Scheduler catch-up grace window</strong> sets how many minutes late a scheduled backup can start before it is skipped.</p>' . $figReportsConn . '

<h4 class="mt-2">Reports > Report Selections</h4>
<p>Click <strong>Report Selections</strong> to choose which events send an email:</p>
<ul class="docs-list">
  <li><strong>Backup Successful</strong> - Notification when a backup completes normally.</li>
  <li><strong>Backup Failed</strong> - Alert when a backup encounters an error.</li>
  <li><strong>Configuration Changes Made</strong> - When plan or settings are modified.</li>
  <li><strong>Updates Available</strong> - When a new BSAFE version is published.</li>
</ul>' . $figReportsSel . '

<h4 class="mt-2">Logs</h4>
<p>The <strong>Logs</strong> section shows activity from the BSAFE service. It has two views you can toggle between:</p>
<ul class="docs-list">
  <li><strong>Events</strong> (default) - A timeline of backup events, errors, and status updates shown as cards. Quick action buttons at the top: <strong>Status</strong> (health check), <strong>Backup successes</strong> (history), <strong>Errors</strong> (history), and <strong>Log folder</strong> (open in Explorer).</li>
  <li><strong>Raw</strong> - Detailed text output from the service, useful for troubleshooting or checking exact command output.</li>
</ul>
<p>Use <strong>Clear</strong> to reset both views.</p>' .
    (($figLogsEvents !== '' && $figLogsRaw !== '')
        ? '<div class="docs-figure-grid">' . $figLogsEvents . $figLogsRaw . '</div>'
        : $figLogsEvents . $figLogsRaw) . '

<h4 class="mt-2">About</h4>
<p>The <strong>About</strong> section shows the installed BSAFE Agent version, provides a <strong>Check for updates</strong> button, and links to the website, sales, and support contacts. When an update is available, click <strong>Update now</strong> to download it. <strong>Open Portal</strong> opens this website in your browser.</p>' . $figAbout . '

<h4 class="mt-2">Recovery USB (WinPE)</h4>
<p>For bare-metal disaster recovery, you can create a bootable USB drive that runs BSAFE in a minimal Windows environment. This requires the <strong>Windows ADK</strong>, the <strong>WinPE add-on</strong>, and the <strong>BSAFE PE Builder</strong> MSI (separate from the Agent installer). Full step-by-step instructions are in <a href="' . $b . '/docs/recovery">Recovery USB (WinPE)</a>.</p>';
}

function docs_manager() {
    $b = $GLOBALS['basePath'] ?? '';
    $login = docs_figure($b, 'manager-login.png', 'BSAFE Manager sign-in', 'Open your Manager URL and sign in.');
    $dash = docs_figure($b, 'manager-dashboard-overview.png', 'Manager dashboard overview', 'Dashboard: summary cards, fleet alerts, live activity, and registered agents.');
    $agents = docs_figure($b, 'manager-agents-list.png', 'Manager Agents panel', 'Agents panel: all registered agents with bulk action controls.');
    $reports = docs_figure($b, 'manager-reports-tab.png', 'Manager Reports panel', 'Reports: recent backup and operation reports across all agents.');
    $settings = docs_figure($b, 'manager-settings-portal-link.png', 'Manager settings', 'Settings: connection key for agent enrollment, display options, and server info.');
    $portal = docs_figure($b, 'manager-licensing-portal.png', 'Manager Licensing portal link', 'Licensing portal: link your Manager to your portal account for remote license management.');
    $commands = docs_figure($b, 'manager-commands-tab.png', 'Manager Commands panel', 'Commands: scheduled and queued commands across all managed machines.');
    $sites = docs_figure($b, 'manager-sites-tab.png', 'Manager Sites panel', 'Sites: group machines into logical sites for organisation.');
    $audit = docs_figure($b, 'manager-audit-log.png', 'Manager audit log', 'Audit Log: review sign-ins and administrative actions.');
    $users = docs_figure($b, 'manager-users-tab.png', 'Manager Users panel', 'Users: manage operator accounts and roles.');
    $machOverview = docs_figure($b, 'manager-machine-overview.png', 'Manager machine overview', 'Machine Overview: OS, plan, license, version, repo, and recent reports for a single agent.');
    $machBackup = docs_figure($b, 'manager-machine-backup-home.png', 'Manager machine Backup tab', 'Machine Backup: manage locations, plans, and scheduler status remotely.');
    $machRecover = docs_figure($b, 'manager-machine-recover-tab.png', 'Manager machine Recover tab', 'Machine Recover: open a repository, browse snapshots, restore to image, or bare metal.');
    $machLicense = docs_figure($b, 'manager-machine-licensing-card.png', 'Manager machine License tab', 'Machine License: view status, activate, refresh, or clear cache remotely.');
    $machCommands = docs_figure($b, 'manager-machine-commands-tab.png', 'Manager machine Commands tab', 'Machine Commands: queue and monitor operations on this agent.');
    $machLogs = docs_figure($b, 'manager-machine-logs-tab.png', 'Manager machine Logs tab', 'Machine Logs: event timeline for this agent.');
    $remoteFsModal = docs_figure($b, 'manager-remote-fs-modal.png', 'Manager remote filesystem modal', 'Browse agent computer: navigate drives and folders on the agent remotely.');
    $machReports = docs_figure($b, 'manager-machine-reports-tab.png', 'Manager machine Reports tab', 'Machine Reports: email notification settings for this agent.');

    return '<p class="docs-intro">BSAFE Manager is a secure <strong>web dashboard</strong> you host on your network. Operators use it to enrol agents, monitor backup health across the fleet, trigger remote commands, browse agent filesystems, and manage licensing centrally.</p>

<h4 class="mt-2">Installation</h4>
<p>Download the Manager installer from the <a href="' . $b . '/downloads">Downloads</a> page. Install it on a central machine (your workstation, a server, or a VM). The Manager runs as a local HTTPS web server that agents connect to.</p>

<h4 class="mt-2">Sign in</h4>
<p>Open your Manager URL in a web browser (e.g. <code>https://manager.internal:8443</code>) and sign in with your operator credentials. On first use you may be prompted to change the default password.</p>' . $login . '

<h4 class="mt-2">Dashboard</h4>
<p>The <strong>Dashboard</strong> is the first screen after sign-in. It provides a high-level overview of your fleet:</p>
<ul class="docs-list">
  <li><strong>Summary cards</strong> - Registered agents, active operations, alerts, total reports, and success/failure counts. Click any card to jump to the relevant section.</li>
  <li><strong>Fleet alerts</strong> - Warnings from agents that need attention (backup failures, stale heartbeats, retention issues).</li>
  <li><strong>Live activity</strong> - Real-time view of backups and operations in progress. Click an activity card to open that machine.</li>
</ul>' . $dash . '

<h4 class="mt-2">Agents</h4>
<p>The <strong>Agents</strong> panel shows all registered agents as cards. Click an agent card to open its machine detail view. Features include:</p>
<ul class="docs-list">
  <li><strong>Filter agents</strong> - Search by machine name.</li>
  <li><strong>Bulk actions</strong> (operators) - Select multiple agents and trigger Backup All, Status All, or Refresh License All in one action.</li>
  <li><strong>Machines from reports</strong> - Machines that have sent reports but may not be directly registered.</li>
</ul>' . $agents . '

<h4 class="mt-2">Joining machines</h4>
<p>To register agents with the Manager:</p>
<ol class="docs-list">
  <li>In <strong>Settings</strong>, copy the <strong>Connection Key</strong>.</li>
  <li>On each Agent machine, open <strong>Manage</strong> in the BSAFE Agent app, paste the Manager URL and Connection Key, then click <strong>Save</strong>.</li>
  <li>The machine appears in the Agents panel within seconds.</li>
</ol>
<p>For headless or scripted deployment, use: <code>bsafe.exe set-server --server-url https://manager:8443 --api-key YOUR_KEY</code></p>

<h4 class="mt-2">Reports</h4>
<p>The <strong>Reports</strong> panel shows recent operation reports (backups, restores, verifications) from all managed agents in a table. Use <strong>Export CSV</strong> to download the data. When opened from a dashboard metric, a filter bar appears showing only the selected result type.</p>' . $reports . '

<h4 class="mt-2">Commands (global)</h4>
<p>The <strong>Commands</strong> panel shows all scheduled and queued commands across your fleet. Filter by machine name or status (pending, running, completed, failed). For pending commands you can <strong>Run now</strong>, <strong>Skip once</strong>, or <strong>Edit schedule</strong>.</p>' . $commands . '

<h4 class="mt-2">Sites</h4>
<p><strong>Sites</strong> lets you group machines into logical locations or departments. Create a site, then assign machines to it. This helps organise large fleets.</p>' . $sites . '

<h4 class="mt-2">Settings</h4>
<p>The <strong>Settings</strong> panel contains:</p>
<ul class="docs-list">
  <li><strong>Agent Enrollment</strong> - The Connection Key and a ready-to-use join command for agents.</li>
  <li><strong>Display</strong> - Date/time locale preferences.</li>
  <li><strong>Server Info</strong> - Manager version, data directory, TLS status, and connected agent count.</li>
</ul>' . $settings . '

<h4 class="mt-2">Licensing portal (optional)</h4>
<p>Connect your Manager to this website to manage licenses centrally. In the <strong>Licensing portal</strong> section, enter the <strong>Site URL</strong>, <strong>Manager app ID</strong>, and <strong>Manager key</strong> from <strong>My account > BSAFE Manager connection</strong> on this website. Once connected, you can view an overview of your portal account, see all licenses and activations, and revoke machines directly from the Manager.</p>' . $portal . '

<h4 class="mt-2">Audit Log</h4>
<p>The <strong>Audit Log</strong> records all sign-ins, administrative actions, command executions, and configuration changes. Use it to track who did what and when.</p>' . $audit . '

<h4 class="mt-2">Users</h4>
<p>The <strong>Users</strong> panel lets administrators create operator accounts, assign roles (which control what each operator can see and do), set machine and group scopes, and reset passwords.</p>' . $users . '

<h4 class="mt-2">Machine detail</h4>
<p>Click any agent or machine card to open its <strong>machine detail view</strong>. This view has seven sub-tabs:</p>

<h4 class="mt-2">Machine > Overview</h4>
<p>Summary cards showing the machine&apos;s OS, plan, license status, agent version, repository path, registration date, last heartbeat, live channel status, and report count. Click a card to jump to the relevant sub-tab. Recent reports for this machine are shown below.</p>' . $machOverview . '

<h4 class="mt-2">Machine > Backup</h4>
<p>Remotely manage this agent&apos;s backup configuration. The sub-tab mirrors the Agent&apos;s Backup section with <strong>Locations</strong>, <strong>Plan</strong>, and <strong>List</strong> cards. You can add or edit destinations, create plans, and trigger backups, all from the Manager. The <strong>Scheduler Status</strong> shows whether the agent&apos;s backup schedule is running, paused, or idle.</p>' . $machBackup . '

<h4 class="mt-2">Machine > Recover</h4>
<p>Browse and recover from this agent&apos;s backup repository remotely:</p>
<ul class="docs-list">
  <li>Enter or <strong>Browse</strong> for the repository path on the agent. <strong>Find bsafe.bst</strong> searches common locations.</li>
  <li>Three action cards: <strong>Browse Files</strong> (snapshot catalog and file browser), <strong>Restore to Image</strong>, and <strong>Bare Metal Recovery</strong>.</li>
  <li>The snapshot file browser lets you navigate folders, filter files, and queue file extraction to a path on the agent.</li>
</ul>
<p>Snapshot tables show <strong>Source size</strong> and <strong>Backup size</strong> for each restore point. Browsing is read-only; it does not modify backup data.</p>' . $machRecover . '

<h4 class="mt-2">Machine > Browse agent computer</h4>
<p>When browsing for a repository path or an extract destination, the <strong>Browse agent computer</strong> modal opens. It lists drives and folders on the remote machine. Navigate by clicking folders, use <strong>Go</strong> to jump to a typed path, <strong>New folder</strong> to create a directory, and <strong>Use folder</strong> to select the current path.</p>' . $remoteFsModal . '

<h4 class="mt-2">Machine > Reports</h4>
<p>Configure email notifications for this specific agent: SMTP settings, authentication (password or OAuth2), and which events trigger emails. Also set the scheduler catch-up grace window.</p>' . $machReports . '

<h4 class="mt-2">Machine > License</h4>
<p>View the agent&apos;s license status and perform license actions remotely: <strong>Activate</strong> with a key (optionally from the portal license dropdown if the Manager is connected to the portal), <strong>Refresh License</strong>, or <strong>Clear Cache</strong>.</p>' . $machLicense . '

<h4 class="mt-2">Machine > Commands</h4>
<p>Queue individual commands on this agent (backup, restore, verify, gc, repack, status, diagnostics, license operations, and more). Set an optional schedule or run immediately. The command queue table shows pending, running, and completed jobs with <strong>Remove</strong> and <strong>Clear all</strong> controls.</p>' . $machCommands . '

<h4 class="mt-2">Machine > Logs</h4>
<p>An event timeline for this specific agent showing backup results, errors, and administrative actions.</p>' . $machLogs;
}

function docs_portal() {
    $b = $GLOBALS['basePath'] ?? '';
    $figStore = docs_figure($b, 'portal-store.png', 'Portal Store page', 'Store: choose a plan and purchase or start a free trial.');
    $figLogin = docs_figure($b, 'portal-login.png', 'Portal Sign in page', 'Sign in to access your account, store, and downloads.');
    $figSignup = docs_figure($b, 'portal-signup.png', 'Portal Sign up page', 'Create a new account.');
    $figReset = docs_figure($b, 'portal-reset-password.png', 'Portal Reset password page', 'Reset your password if you have forgotten it.');
    $figAccount = docs_figure($b, 'portal-account-overview.png', 'Portal Account overview', 'Account: your licenses, machines, profile, and Manager connections.');
    $figManagerConn = docs_figure($b, 'portal-manager-connection.png', 'Portal BSAFE Manager connection', 'BSAFE Manager connection: generate app ID and key pairs for your Manager.');
    $figDownloads = docs_figure($b, 'portal-downloads.png', 'Portal Downloads page', 'Downloads: Agent, Manager, and PE Builder installers.');
    $figAlerts = docs_figure($b, 'portal-alerts.png', 'Portal Alerts page', 'Alerts: notifications about your licenses and account.');
    $figSupport = docs_figure($b, 'portal-support.png', 'Portal Support page', 'Support: submit a request or question.');

    return '<p class="docs-intro">This website is your <strong>licensing portal</strong>: create an account, purchase licenses, download installers, manage your machines, and connect your BSAFE Manager.</p>

<h4 class="mt-2">Sign in / Sign up</h4>
<p>Use <strong>Sign in</strong> in the navigation bar to access your account. If you do not have an account yet, click <strong>Sign up</strong> to create one with your email address. You can also sign in with Google or Microsoft if those options are available.</p>
<p>Forgot your password? Use <strong>Reset password</strong> to receive a password reset link by email.</p>' .
    (($figLogin !== '' && $figSignup !== '')
        ? '<div class="docs-figure-grid">' . $figLogin . $figSignup . '</div>'
        : $figLogin . $figSignup) .
    $figReset . '

<h4 class="mt-2">Store</h4>
<p>The <strong>Store</strong> page lists all available plans. Choose a plan and purchase a license:</p>
<ul class="docs-list">
  <li><strong>Free plans</strong> (Trial, Nonprofit) create a license immediately after sign-up, no payment needed.</li>
  <li><strong>Subscriptions</strong> (monthly) are billed automatically via Stripe. You can cancel any time and keep access until the paid period ends.</li>
  <li><strong>Perpetual</strong> licenses are a one-time payment. PayPal is available for perpetual purchases; subscriptions require a card through Stripe.</li>
</ul>
<p>See the <a href="' . $b . '/refund-policy">refund policy</a> for returns and billing questions.</p>' . $figStore . '

<h4 class="mt-2">Account</h4>
<p>Your <strong>Account</strong> page shows everything about your BSAFE setup:</p>
<ul class="docs-list">
  <li><strong>Licenses</strong> - All your license keys, their plans, seat counts, and expiry dates.</li>
  <li><strong>Machines</strong> - Every machine activated against your licenses. Click <strong>Revoke</strong> to deactivate a machine and free up a seat.</li>
  <li><strong>Profile</strong> - Update your name, email, and password.</li>
  <li><strong>Subscription and billing</strong> - If you have an active Stripe subscription, this opens Stripe&apos;s customer portal where you can update payment methods, download invoices, or cancel.</li>
</ul>' . $figAccount . '

<h4 class="mt-2">BSAFE Manager connection</h4>
<p>Under <strong>BSAFE Manager connection</strong> on your account page, you can generate <strong>app ID</strong> (<code>bsapp_...</code>) and <strong>key</strong> (<code>bsm_...</code>) pairs. Enter these into your BSAFE Manager&apos;s <strong>Licensing portal</strong> settings to link the Manager to your portal account. This enables remote license management, fleet-wide license status views, and the ability to activate or revoke licenses from the Manager dashboard.</p>
<p>You can create multiple connections (e.g. one per Manager instance) and revoke or rename them at any time.</p>' . $figManagerConn . '

<h4 class="mt-2">Downloads</h4>
<p>The <strong>Downloads</strong> page provides the latest installers:</p>
<ul class="docs-list">
  <li><strong>BSAFE Agent MSI</strong> - The backup engine for each Windows machine.</li>
  <li><strong>BSAFE Manager MSI</strong> - The web dashboard for fleet management.</li>
  <li><strong>BSAFE PE Builder MSI</strong> - Tool for creating WinPE recovery USB drives.</li>
</ul>
<p>New releases appear here when published. Check <strong>About > Check for updates</strong> in the Agent app, or the Manager dashboard, to see if you are on the latest version.</p>' . $figDownloads . '

<h4 class="mt-2">Alerts</h4>
<p>The <strong>Alerts</strong> page shows notifications about your licenses and account, such as upcoming expirations or payment issues.</p>' . $figAlerts . '

<h4 class="mt-2">Support</h4>
<p>Use the <strong>Support</strong> page to submit questions or report issues. Include your license key and a description of the problem for faster help.</p>' . $figSupport . '

<h4 class="mt-2">Documentation</h4>
<p>The <strong>Docs</strong> section (this page) provides user guides for all three products. Use the tabs at the top to navigate between sections. Each doc page includes screenshots where available; click any image to open a full-size preview.</p>';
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
    $b = $GLOBALS['basePath'] ?? '';
    return '<h4>Do I need internet for backups?</h4>
<p class="mt-1">No. After activation the license token is cached locally for up to 7 days. Backups run offline during that window. When the token expires, the agent needs to reach the licensing server once to refresh it.</p>

<h4 class="mt-2">What if the licensing server is down?</h4>
<p class="mt-1">Backups keep running as long as the cached token is valid. When it expires and the server is unreachable, new backups will pause until the server comes back online. Restoring data does not require a license at all: point the agent or recovery tools at an existing repository and restore, verify, browse, or list snapshots freely.</p>

<h4 class="mt-2">Can I move a license to another machine?</h4>
<p class="mt-1">Yes. Deactivate the old machine first (from your <a href="' . $b . '/account">Account</a> page or using the <strong>Revoke</strong> button), then activate the license on the new machine. The freed seat is available immediately.</p>

<h4 class="mt-2">Is my data encrypted?</h4>
<p class="mt-1">All communication between agents and the licensing server uses HTTPS. Backup data can optionally be encrypted <strong>at rest</strong> in the repository using AES-256-GCM. Enable encryption when creating a backup plan in the Agent and set a strong password. Without the password, encrypted data cannot be read.</p>

<h4 class="mt-2">What operating systems are supported?</h4>
<p class="mt-1">BSAFE Agent runs on Windows 10, Windows 11, and Windows Server 2016 or later (x64). The WinPE recovery environment supports the same hardware. The Manager dashboard runs on any machine with a modern web browser.</p>

<h4 class="mt-2">Can I back up to a network share?</h4>
<p class="mt-1">Yes. In <strong>Backup > Locations</strong>, enter a UNC path (e.g. <code>\\\\server\\share\\BSAFE</code>) and provide credentials if needed. Use <strong>Test read/write</strong> to verify access. The credentials are stored in Windows Credential Manager so scheduled backups can reach the share automatically.</p>

<h4 class="mt-2">How do I restore individual files?</h4>
<p class="mt-1">In the Agent, go to <strong>Recover</strong>, choose <strong>Browse Files</strong>, select a snapshot, and the Repo browser opens. Navigate to the files you need, select them, and click <strong>Save selected to folder...</strong> to extract them. You do not need to restore the entire volume. Optionally install <a href="' . $b . '/docs/flashback">BSAFE Flashback</a> for an Explorer right-click entry that checks recover permission for the selected path (full previous-versions extract from Explorer is coming later).</p>

<h4 class="mt-2">What is BSAFE Flashback?</h4>
<p class="mt-1"><strong>BSAFE Flashback</strong> is a separate MSI that adds a Windows Explorer menu for previous-versions style recover checks against your BSAFE Agent backups. It requires the Agent service. See <a href="' . $b . '/docs/flashback">Flashback</a>.</p>

<h4 class="mt-2">How much storage do backups use?</h4>
<p class="mt-1">BSAFE uses deduplication and compression, so only changed data is stored after the first backup. A typical incremental backup is much smaller than the source volume. The <strong>Backup size</strong> column in snapshot lists shows the actual repository footprint for each restore point.</p>

<h4 class="mt-2">Can I schedule backups?</h4>
<p class="mt-1">Yes. When creating or editing a plan, use the <strong>Schedule</strong> section to set which days, the time interval, and start/end hours. The BSAFEService Windows service runs backups automatically in the background.</p>

<h4 class="mt-2">What is the Manager and do I need it?</h4>
<p class="mt-1">BSAFE Manager is an optional web dashboard for managing multiple agents from one place. If you only have one or two machines, you can use the Agent app directly. For larger deployments, the Manager provides fleet monitoring, remote commands, and centralised license management.</p>

<h4 class="mt-2">How do I create a recovery USB?</h4>
<p class="mt-1">Install the Windows ADK and WinPE add-on on a build PC, then install the BSAFE PE Builder MSI. Open PE Builder, confirm it detects the ADK, choose USB or ISO, and start the build. See <a href="' . $b . '/docs/recovery">Recovery USB (WinPE)</a> for step-by-step instructions.</p>

<h4 class="mt-2">Can I use BSAFE from the command line?</h4>
<p class="mt-1">Yes. The <code>bsafe.exe</code> command-line tool supports all backup, restore, verify, browse, and administrative operations. It is installed to the system PATH by the Agent MSI. Run <code>bsafe.exe --help</code> for a list of commands.</p>';
}

/**
 * BSAFE Flashback: Explorer previous-versions add-on.
 */
function docs_flashback(): string {
    $b = $GLOBALS['basePath'] ?? '';
    return '<p class="docs-intro"><strong>BSAFE Flashback</strong> is an optional Windows add-on. After you install it, right-click a file or folder in Explorer and choose <strong>BSAFE Flashback</strong>. The app asks the BSAFE Agent service whether you have write permission on that path and maps it into the form used inside your backups.</p>'
        . docs_callout('tip', 'Agent required', 'Flashback talks to the local <code>BSAFEService</code>. Install or upgrade the BSAFE Agent first, then install <code>bsafe_flashback.msi</code>.')
        . '<h4 class="mt-2">Install</h4>
<ol class="docs-list">
  <li>Install a current <strong>BSAFE Agent</strong> (<code>bsafe_agent.msi</code>) so the service includes self-service recover support.</li>
  <li>Install <strong>BSAFE Flashback</strong> from <a href="' . $b . '/downloads">Downloads</a> when the package is published for your release channel (or from your admin).</li>
  <li>Confirm Start menu: <strong>BSAFE → BSAFE Flashback</strong>.</li>
</ol>
<pre>msiexec /i bsafe_flashback.msi /qn</pre>
<p class="mt-1">Files land in <code>C:\Program Files\BSAFE Flashback\</code>.</p>
<h4 class="mt-2">Use</h4>
<ol class="docs-list">
  <li>Right-click a file or folder in Explorer.</li>
  <li>Choose <strong>BSAFE Flashback</strong>.</li>
  <li>Review the status: allowed or denied write access, and the mapped NTFS / volume path.</li>
</ol>
<p>Command line:</p>
<pre>&quot;C:\Program Files\BSAFE Flashback\bsafe_flashback.exe&quot; &quot;D:\path\to\file.docx&quot;</pre>
<h4 class="mt-2">What this version does</h4>
<ul class="docs-list">
  <li>Checks that you can write the live file, or create in the parent folder if the file is gone.</li>
  <li>Shows the catalog path used inside BSAFE snapshots.</li>
  <li>Does <strong>not</strong> yet list snapshot times or extract older file content from Explorer.</li>
</ul>
<p>For extracting files today, use the Agent <a href="' . $b . '/docs/agent">Recover → Browse Files</a> flow or Manager remote recover.</p>
<h4 class="mt-2">Permissions</h4>
<ul class="docs-list">
  <li>Runs as your interactive user (no elevation prompt for normal use).</li>
  <li>Read-only rights are not enough; you need write/modify (or create in the parent).</li>
  <li>Network UNC paths are not supported in this version.</li>
</ul>
<h4 class="mt-2">Troubleshooting</h4>
<ul class="docs-list">
  <li><strong>Could not reach the BSAFE agent service</strong> — start <code>BSAFEService</code>; reinstall/upgrade Agent.</li>
  <li><strong>self-service recover is disabled</strong> — confirm Flashback is installed, or ask an admin about <code>SelfServiceRecoverForceOff</code>.</li>
  <li><strong>access denied</strong> — you need write permission on the path.</li>
  <li><strong>Menu missing</strong> — sign out or restart Explorer after install.</li>
</ul>';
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

/**
 * PUBLIC product roadmap (customer-facing). Keep this intentionally high level.
 * This is NOT the internal roadmap: do not paste internal plans, designs,
 * timelines, or unannounced features here. Only list themes we are happy to
 * share publicly. The detailed/internal roadmap lives in the source tree
 * (docs/developer/ROADMAP.html) and stays private.
 */
function docs_roadmap(): string {
    $b = $GLOBALS['basePath'] ?? '';
    return '<p class="docs-intro">A few things we are working toward. This is a <strong>high-level, public</strong> view of direction, shared so you can plan ahead. It is <strong>directional only</strong>: nothing here is a commitment to ship, and there are no dates.</p>'
        . docs_callout('note', 'Not a commitment', 'Roadmap items can change, merge, or be dropped. They are not part of any purchase or contract. Buy based on the features available today, described in the rest of these docs.') . '

<h4 class="mt-2">Hosted web manager</h4>
<p>Today <strong>BSAFE Manager</strong> is a dashboard you host yourself (see <a href="' . $b . '/docs/manager">Manager</a>). We are working toward a <strong>hosted, web-based Manager</strong> linked to your portal account, so you can monitor and control your fleet from a browser without running your own Manager server. The self-hosted Manager stays fully supported.</p>

<h4 class="mt-2">Explorer previous versions (Flashback)</h4>
<p><strong>BSAFE Flashback</strong> is available as an optional MSI: right-click recover checks from Explorer against your Agent backups. Snapshot list and one-click extract from that menu are rolling out next. See <a href="' . $b . '/docs/flashback">Flashback</a>.</p>

<h4 class="mt-2">Cloud storage destinations</h4>
<p>Backups today target local drives and network shares (see <a href="' . $b . '/docs/agent">Agent → Locations</a>). We are working toward backing up directly to <strong>cloud object storage</strong> (for example S3-compatible providers and Azure Blob) as a first-class destination.</p>

<p class="mt-2">There is more we are not ready to talk about yet. If there is something that would change your buying decision, tell us through <a href="' . $b . '/support">Support</a>.</p>';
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
