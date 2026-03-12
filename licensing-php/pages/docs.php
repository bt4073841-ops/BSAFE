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
<div class="wrap-wide">
  <h1>Documentation</h1>
  <p class="subtitle">BSAFE Agent, Manager, and licensing portal</p>
  <nav class="admin-tabs" aria-label="Doc sections">
    <?php foreach ($userSections as $key => $val): ?>
    <a href="<?= $base ?>/docs/<?= htmlspecialchars($key, ENT_QUOTES, 'UTF-8') ?>"<?= $key === $section ? ' class="admin-tab-active"' : '' ?>><?= esc_title($val['title']) ?></a>
    <?php endforeach; ?>
    <?php if ($showAdminDocs): foreach ($adminSections as $key => $val): ?>
    <a href="<?= $base ?>/docs/<?= htmlspecialchars($key, ENT_QUOTES, 'UTF-8') ?>"<?= $key === $section ? ' class="admin-tab-active"' : '' ?>><?= esc_title($val['title']) ?></a>
    <?php endforeach; endif; ?>
  </nav>
  <div class="card">
    <h3><?= esc_title($current['title']) ?></h3>
    <?= $current['html'] ?>
  </div>
</div>
<?php
function docs_overview() {
    global $BRANDING;
    $b = $GLOBALS['basePath'] ?? '';
    return '<p>BSAFE is a block-level backup and recovery solution for Windows. It has three main parts:</p>
<ul class="docs-list">
  <li><strong>Agent</strong> – The backup engine. A GUI app and CLI for backup, restore, and repository operations on each machine.</li>
  <li><strong>Manager</strong> – A GUI app to manage multiple machines, create join keys, and monitor backups.</li>
  <li><strong>Portal</strong> – This website: Store, Account, Downloads, and the licensing server.</li>
</ul>
<h4 class="mt-2">Quick start</h4>
<ol class="docs-list">
  <li>Create an account and get a license from the <a href="' . $b . '/store">Store</a>.</li>
  <li>Download the Agent from <a href="' . $b . '/downloads">Downloads</a>.</li>
  <li>Install and activate: <code>BSAFE.exe license-activate --license-key BSAFE-xxxx-xxxx-xxxx-xxxx --license-server ' . esc_attr($BRANDING['apiUrl'] ?? 'https://www.bsafesoft.com') . '</code></li>
  <li>Run a backup: <code>BSAFE.exe backup --repo .\\my-repo --source C:\\</code></li>
</ol>';
}

function docs_agent() {
    global $BRANDING;
    $b = $GLOBALS['basePath'] ?? '';
    return '<p>The BSAFE Agent is the backup engine. It runs as a GUI app or from the command line.</p>
<h4 class="mt-2">Installation</h4>
<ul class="docs-list">
  <li>Windows 10 / Server 2016 or later (x64)</li>
  <li>Administrator privileges for bare-metal and VSS</li>
  <li>Download from the <a href="' . $b . '/downloads">Downloads</a> page</li>
</ul>
<p class="mt-1">Silent install with optional pre-configuration:</p>
<pre>msiexec /i BSAFE_Installer.msi /qn LICENSE_SERVER_URL="https://api.example.com" MANAGER_JOIN_KEY="your-join-key"</pre>
<p class="mt-1">Use <code>/qn</code> for silent install. <code>NOSTART=1</code> skips launching the app after install.</p>
<h4 class="mt-2">Activation</h4>
<pre>BSAFE.exe license-activate --license-key BSAFE-xxxx-xxxx-xxxx-xxxx --license-server ' . esc_attr($BRANDING['apiUrl'] ?? 'https://www.bsafesoft.com') . '</pre>
<h4 class="mt-2">Backup</h4>
<pre>BSAFE.exe backup --repo .\\my-repo --source C:\\ --comment "Daily backup"</pre>
<h4 class="mt-2">Restore</h4>
<pre>BSAFE.exe restore --repo .\\my-repo --snapshot latest --target D:\\restore</pre>
<h4 class="mt-2">Other commands</h4>
<p class="mt-1"><code>list</code>, <code>verify</code>, <code>mount</code>, <code>gc</code>, <code>repack</code>, <code>report</code>. Run <code>BSAFE.exe &lt;command&gt; --help</code> for options.</p>';
}

function docs_manager() {
    $b = $GLOBALS['basePath'] ?? '';
    return '<p>The BSAFE Manager is a GUI app for managing multiple machines. It lets you:</p>
<ul class="docs-list">
  <li>Create and manage join keys so machines can register automatically</li>
  <li>View machines, licenses, and backup status</li>
  <li>Trigger remote commands (e.g. backup) on managed machines</li>
</ul>
<h4 class="mt-2">Installation</h4>
<p class="mt-1">Download the Manager from the <a href="' . $b . '/downloads">Downloads</a> page. Install on a central machine (e.g. your workstation or a server).</p>
<h4 class="mt-2">Joining machines</h4>
<p class="mt-1">Create a join key in the Manager. On each Agent machine, use the join key to register with the Manager. The Agent will then appear in the Manager dashboard.</p>
<h4 class="mt-2">Updates</h4>
<p class="mt-1">The Manager checks the portal for Agent updates. When a new release is published, managed Agents are notified.</p>';
}

function docs_portal() {
    $b = $GLOBALS['basePath'] ?? '';
    return '<p>This website (the portal) is where you sign up, buy licenses, and manage your account.</p>
<h4 class="mt-2">Sign in / Sign out</h4>
<p class="mt-1">Use <strong>Sign in</strong> in the nav to access your Account, Store checkout, and Downloads. When signed in, <strong>Sign out</strong> clears your session.</p>
<h4 class="mt-2">Store</h4>
<p class="mt-1">Choose a plan and get a license. Free plans (Trial, Nonprofit) create a license immediately. Paid plans use Stripe or PayPal.</p>
<h4 class="mt-2">Account</h4>
<p class="mt-1">View your licenses, machines, and profile. Revoke machines, update your details.</p>
<h4 class="mt-2">Downloads</h4>
<p class="mt-1">Get the Agent MSI and Manager installer. New releases appear here when published by an admin.</p>';
}

function docs_licensing() {
    return '<h4>How it works</h4>
<ol class="docs-list">
  <li><strong>Get a license</strong> – Store or admin assignment.</li>
  <li><strong>Activate</strong> on each machine: <code>BSAFE.exe license-activate --license-key BSAFE-xxxx --license-server https://...</code></li>
  <li>The server returns a signed <strong>entitlement token</strong> (JWT) with the plan policy.</li>
  <li>BSAFE caches the token. Tokens refresh automatically; valid up to 7 days before refresh is required.</li>
</ol>
<h4 class="mt-2">Plans</h4>
<table class="mt-1">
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
<p class="mt-1">No. After activation the token is cached for up to 7 days. Backups work offline during that window.</p>
<h4 class="mt-2">What if the licensing server is down?</h4>
<p class="mt-1">BSAFE uses the cached token for up to 7 days. After that, repo operations stop until the token can be refreshed. Contact support or generate an <strong>emergency token</strong> from your Account page. Place <code>bsafe-emergency.token</code> in the repo root for offline recovery. No expiry, no usage limit.</p>
<h4 class="mt-2">Can I move a license to another machine?</h4>
<p class="mt-1">Yes. Deactivate the old machine first (Account page or revoke), then activate on the new machine.</p>
<h4 class="mt-2">Is my data encrypted?</h4>
<p class="mt-1">License API uses HTTPS. Backup data is encrypted client-side (AES-256) before writing to the repo, when encryption is enabled on the plan.</p>';
}

function docs_api_reference() {
    return '<p class="text-muted mb-1">For site administrators and developers. API base path may include <code>/index.php</code> depending on server config.</p>
<h4>Authentication</h4>
<p class="mt-1">Authenticated endpoints need <code>Authorization: Bearer &lt;token&gt;</code>. Get a token via <code>POST /api/auth/login</code> with <code>{"email":"...","password":"..."}</code>.</p>
<h4 class="mt-2">License (Agent)</h4>
<table class="mt-1">
  <tr><th>Method</th><th>Path</th><th>Description</th></tr>
  <tr><td>POST</td><td><code>/api/licenses/activate</code></td><td>Activate license on a machine</td></tr>
  <tr><td>POST</td><td><code>/api/licenses/refresh</code></td><td>Refresh entitlement token</td></tr>
  <tr><td>POST</td><td><code>/api/licenses/emergency-token/upload</code></td><td>Agent uploads emergency token. Body: <code>{"licenseKey":"...","machineId":"...","repoPath":"...","tokenFile":"base64"}</code>. No auth; validates license and activation.</td></tr>
  <tr><td>GET</td><td><code>/api/plans</code></td><td>List plans (no auth)</td></tr>
</table>
<h4 class="mt-2">Account</h4>
<table class="mt-1">
  <tr><th>Method</th><th>Path</th><th>Description</th></tr>
  <tr><td>GET</td><td><code>/api/account/overview</code></td><td>Profile, licenses, machines</td></tr>
  <tr><td>POST</td><td><code>/api/account/profile</code></td><td>Update profile</td></tr>
  <tr><td>POST</td><td><code>/api/licenses/revoke</code></td><td>Deactivate a machine</td></tr>
  <tr><td>POST</td><td><code>/api/account/emergency-token</code></td><td>Generate and download <code>bsafe-emergency.token</code> for offline recovery. Body: <code>{"licenseId":"...","repoPath":"E:\\\\backups"}</code></td></tr>
</table>
<h4 class="mt-2">Store</h4>
<p><code>POST /api/store/create-checkout</code> – Start checkout (Stripe or PayPal). Free plans create license directly.</p>
<h4 class="mt-2">Updates</h4>
<p><code>POST /api/updates/check</code> – Agent/Manager check for new releases.</p>';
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
