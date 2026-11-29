[Diagnostics.CodeAnalysis.SuppressMessageAttribute("PSAvoidUsingPlainTextForPassword", "", Justification = "Smoke test script accepts short-lived test credentials.")]
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$ManagerUrl,
  [Parameter(Mandatory = $true)][string]$ApiKey,
  [Parameter(Mandatory = $true)][string]$Username,
  [Parameter(Mandatory = $true)][string]$Password,
  [string]$Machine = "",
  [string]$Plan = "",
  [string]$Command = "status",
  [switch]$KeepCommand,
  [switch]$SkipTlsValidation,
  [int]$PollSeconds = 20
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Set-InsecureTlsIfRequested {
  if (-not $SkipTlsValidation) { return }
  try {
    [System.Net.ServicePointManager]::ServerCertificateValidationCallback = { $true }
  } catch {
    Write-Warning "Could not enable TLS bypass using ServicePointManager."
  }
}

function Invoke-JsonRequest {
  param(
    [Parameter(Mandatory = $true)][string]$Method,
    [Parameter(Mandatory = $true)][string]$Url,
    [object]$Body = $null,
    [hashtable]$Headers = $null,
    [Microsoft.PowerShell.Commands.WebRequestSession]$Session = $null
  )

  $params = @{
    Method      = $Method
    Uri         = $Url
    ErrorAction = "Stop"
  }
  if ($Headers) { $params.Headers = $Headers }
  if ($Session) { $params.WebSession = $Session }
  if ($null -ne $Body) {
    $params.ContentType = "application/json"
    $params.Body = ($Body | ConvertTo-Json -Depth 8 -Compress)
  }

  if ($SkipTlsValidation -and (Get-Command Invoke-WebRequest).Parameters.ContainsKey("SkipCertificateCheck")) {
    $params.SkipCertificateCheck = $true
  }

  $resp = Invoke-WebRequest @params
  $json = $null
  if ($resp.Content -and $resp.Content.Trim().Length -gt 0) {
    $json = $resp.Content | ConvertFrom-Json
  }
  return [PSCustomObject]@{
    StatusCode = [int]$resp.StatusCode
    Json       = $json
    Raw        = $resp.Content
  }
}

function Assert-Property {
  param(
    [Parameter(Mandatory = $true)]$Obj,
    [Parameter(Mandatory = $true)][string]$Name
  )
  if (-not ($Obj.PSObject.Properties.Name -contains $Name)) {
    throw "Missing expected property '$Name' in response."
  }
}

Set-InsecureTlsIfRequested

$base = $ManagerUrl.TrimEnd("/")
$session = New-Object Microsoft.PowerShell.Commands.WebRequestSession

Write-Host "1) Logging into manager..."
$login = Invoke-JsonRequest -Method "POST" -Url "$base/auth/login" -Session $session -Body @{
  username = $Username
  password = $Password
}
if (-not $login.Json) { throw "Login returned empty response." }
if ($login.Json.mustChangePassword -eq $true) {
  throw "Login succeeded but account must change password before API operations."
}

Write-Host "2) Resolving target machine/plan..."
$agentsResp = Invoke-JsonRequest -Method "GET" -Url "$base/api/agents" -Session $session
if (-not $agentsResp.Json) { throw "Could not load agents list. Check credentials/session." }

$agents = @($agentsResp.Json)
if ($agents.Count -eq 0) { throw "No agents are registered. Cannot run replay smoke test." }

$target = $null
if ($Machine) {
  if ($Plan) {
    $target = $agents | Where-Object {
      $agentPlan = if ($_.PSObject.Properties.Name -contains "plan_name" -and $_.plan_name) { [string]$_.plan_name } else { "default" }
      $_.machine -eq $Machine -and $agentPlan -eq $Plan
    } | Select-Object -First 1
  } else {
    $target = $agents | Where-Object { $_.machine -eq $Machine } | Select-Object -First 1
  }
  if (-not $target) { throw "Could not find requested machine/plan in /api/agents." }
} else {
  $target = $agents | Select-Object -First 1
}

$targetMachine = [string]$target.machine
$targetPlan = if ($Plan) { $Plan } elseif ($target.plan_name) { [string]$target.plan_name } else { "default" }

Write-Host "   Target: $targetMachine / $targetPlan"

Write-Host "3) Queueing command..."
$queue = Invoke-JsonRequest -Method "POST" -Url "$base/api/commands" -Session $session -Body @{
  machine   = $targetMachine
  plan_name = $targetPlan
  command   = $Command
  args      = ""
}
if (-not $queue.Json) { throw "Queue command returned empty response." }
Assert-Property -Obj $queue.Json -Name "id"
$cmdId = [string]$queue.Json.id
Write-Host "   Command id: $cmdId"

$agentHeaders = @{ "x-api-key" = $ApiKey }

Write-Host "4) Polling pending endpoint for queued command..."
$found = $false
for ($i = 0; $i -lt $PollSeconds; $i++) {
  $pendingUrl = "$base/api/commands/pending?machine=$([uri]::EscapeDataString($targetMachine))&plan=$([uri]::EscapeDataString($targetPlan))"
  $pending = Invoke-JsonRequest -Method "GET" -Url $pendingUrl -Headers $agentHeaders
  $list = @($pending.Json)
  $hit = $list | Where-Object { $_.id -eq $cmdId } | Select-Object -First 1
  if ($hit) { $found = $true; break }
  Start-Sleep -Seconds 1
}
if (-not $found) { throw "Queued command was not observed in pending list within $PollSeconds seconds." }

Write-Host "5) Sending duplicate ack calls..."
$ack1 = Invoke-JsonRequest -Method "POST" -Url "$base/api/commands/$cmdId/ack" -Headers $agentHeaders
$ack2 = Invoke-JsonRequest -Method "POST" -Url "$base/api/commands/$cmdId/ack" -Headers $agentHeaders

Write-Host "6) Sending duplicate result calls..."
$resultBody = @{
  status         = "completed"
  message        = "batch8 replay smoke"
  correlation_id = "batch8-smoke-$([DateTimeOffset]::UtcNow.ToUnixTimeSeconds())"
}
$res1 = Invoke-JsonRequest -Method "POST" -Url "$base/api/commands/$cmdId/result" -Headers $agentHeaders -Body $resultBody
$res2 = Invoke-JsonRequest -Method "POST" -Url "$base/api/commands/$cmdId/result" -Headers $agentHeaders -Body $resultBody

Write-Host "7) Verifying command counters from manager view..."
$cmdsUrl = "$base/api/commands?machine=$([uri]::EscapeDataString($targetMachine))&plan=$([uri]::EscapeDataString($targetPlan))"
$cmdsResp = Invoke-JsonRequest -Method "GET" -Url $cmdsUrl -Session $session
$cmd = @($cmdsResp.Json) | Where-Object { $_.id -eq $cmdId } | Select-Object -First 1
if (-not $cmd) { throw "Could not find queued command in manager command list for verification." }

$summary = [PSCustomObject]@{
  command_id        = $cmdId
  machine           = $targetMachine
  plan              = $targetPlan
  ack_first_dup     = $ack1.Json.duplicate
  ack_second_dup    = $ack2.Json.duplicate
  result_first_dup  = $res1.Json.duplicate
  result_second_dup = $res2.Json.duplicate
  ack_count         = [int]$cmd.ack_count
  dup_ack_count     = [int]$cmd.dup_ack_count
  result_count      = [int]$cmd.result_count
  dup_result_count  = [int]$cmd.dup_result_count
  final_status      = [string]$cmd.status
}

$ok =
  ($summary.ack_first_dup -eq $false) -and
  ($summary.ack_second_dup -eq $true) -and
  ($summary.result_first_dup -eq $false) -and
  ($summary.result_second_dup -eq $true) -and
  ($summary.ack_count -ge 2) -and
  ($summary.dup_ack_count -ge 1) -and
  ($summary.result_count -ge 2) -and
  ($summary.dup_result_count -ge 1) -and
  ($summary.final_status -eq "completed")

if (-not $KeepCommand) {
  Write-Host "8) Cleaning up command..."
  try {
    Invoke-JsonRequest -Method "DELETE" -Url "$base/api/commands/$cmdId" -Session $session | Out-Null
  } catch {
    Write-Warning "Cleanup failed for command $cmdId. You can delete it from Manager UI."
  }
}

Write-Host ""
Write-Host "Replay smoke summary:"
$summary | ConvertTo-Json -Depth 5

if (-not $ok) {
  throw "Replay smoke assertions failed. Review counters and duplicate flags above."
}

Write-Host ""
Write-Host "PASS: replay protocol counters and duplicate semantics verified."
