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
  <h1>Downloads</h1>
  <p class="subtitle">Manager (MSI/EXE) and Agent installers</p>
  <div class="card">
    <?php if (count($list) === 0): ?>
      <p class="text-muted">No releases are currently available for download. Check back later.</p>
    <?php else: ?>
      <table>
        <thead>
          <tr><th>Product</th><th>Version</th><th>SHA256</th><th></th></tr>
        </thead>
        <tbody>
          <?php foreach ($list as $r): ?>
            <tr>
              <td><?= htmlspecialchars($r['name']) ?></td>
              <td class="mono"><?= htmlspecialchars($r['version']) ?></td>
              <td><?php $sha = trim($r['sha256'] ?? ''); echo $sha ? '<code class="mono" style="font-size:0.85em;word-break:break-all">' . htmlspecialchars($sha) . '</code>' : '<span class="text-muted">-</span>'; ?></td>
              <td><?php $url = trim($r['downloadUrl'] ?? ''); echo ($url && downloads_safe_href($url)) ? '<a href="' . htmlspecialchars($url) . '" class="btn btn-green">Download</a>' : '<span class="text-muted">-</span>'; ?></td>
            </tr>
          <?php endforeach; ?>
        </tbody>
      </table>
    <?php endif; ?>
  </div>
  <div class="card mt-1">
    <h3 class="mb-1">Prerequisites</h3>
    <p class="text-muted mb-1">The BSAFE Configurator (GUI) requires .NET 8 Desktop Runtime. If it is not already installed on your system, download it from Microsoft:</p>
    <p><a href="https://dotnet.microsoft.com/en-us/download/dotnet/8.0" target="_blank" rel="noopener noreferrer" class="btn btn-outline">.NET 8 Desktop Runtime (Microsoft)</a></p>
  </div>
</div>
