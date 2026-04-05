<?php
/** Public downloads page: auto-generated links from published releases (name, version, SHA256, download link). */
$base = $basePath ?? '';
$list = $downloadsList ?? [];
function downloads_safe_href(string $url): bool {
    $u = trim($url);
    if ($u === '') return false;
    if (strpos($u, '/') === 0 && strpos($u, '//') !== 0) return true;
    $uLower = strtolower($u);
    if (strpos($uLower, 'javascript:') === 0 || strpos($uLower, 'data:') === 0 || strpos($uLower, 'vbscript:') === 0) return false;
    return (bool) preg_match('#^https?://#', $u);
}
?>
<div class="wrap-wide">
  <header class="portal-page-header">
  <h1>Downloads</h1>
  <p class="subtitle">Manager (MSI/EXE) and Agent installers</p>
  </header>
  <div class="card">
    <?php if (count($list) === 0): ?>
      <p class="text-muted">No releases are currently available for download. Check back later.</p>
    <?php else: ?>
      <table>
        <thead>
          <tr><th>Product</th><th>Version</th><th>Checksum</th><th></th></tr>
        </thead>
        <tbody>
          <?php foreach ($list as $r): ?>
            <tr>
              <td><?= htmlspecialchars($r['name']) ?></td>
              <td class="mono"><?= htmlspecialchars($r['version']) ?></td>
              <td><?php
                $sha = trim($r['sha256'] ?? '');
                $rid = trim($r['releaseId'] ?? '');
                if ($sha !== '' && $rid !== '' && preg_match('/^[a-fA-F0-9]{64}$/', $sha)) {
                  $shaUrl = ($base !== '' ? $base : '') . '/downloads/sha256?id=' . rawurlencode($rid);
                  echo '<a href="' . htmlspecialchars($shaUrl) . '">SHA256.txt</a> <span class="text-muted" style="font-size:0.85em">(plain text, one line)</span>';
                } elseif ($sha !== '') {
                  echo '<code class="mono" style="font-size:0.85em;word-break:break-all">' . htmlspecialchars($sha) . '</code>';
                } else {
                  echo '<span class="text-muted">-</span>';
                }
              ?></td>
              <td><?php $url = trim($r['downloadUrl'] ?? ''); echo ($url && downloads_safe_href($url)) ? '<a href="' . htmlspecialchars($url) . '" class="btn btn-green">Download</a>' : '<span class="text-muted">-</span>'; ?></td>
            </tr>
          <?php endforeach; ?>
        </tbody>
      </table>
    <?php endif; ?>
  </div>
  <div class="card mt-1">
    <h3 class="mb-1">Prerequisites</h3>
    <p class="text-muted mb-1">Published Windows installers here are <strong>self-contained</strong>: the BSAFE Configurator (GUI) and its .NET runtime are bundled with the agent MSI, so you normally do not install .NET 8 Desktop Runtime separately. Manager and Rescue builds follow the same pattern when published as self-contained installers.</p>
  </div>
</div>
