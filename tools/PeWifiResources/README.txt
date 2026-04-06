WinPE netsh wlan bundle (optional)
===================================

This folder is applied by tools\Build-RecoveryIso.ps1 when System32\wlancfg.dll is present.
Microsoft DLLs and registry content are NOT stored in git (.gitignore).

Setup (winre.wim must match your ADK WinPE generation, amd64):

  A) Automatic: Build-RecoveryIso.ps1 runs Export-PeWifiResourcesFromWinRe.ps1 for you when
     tools\PeWifiResources is empty but winre.wim is available on the build PC or resolved
     from install media. Use -SkipAutoPeWifiResourcesExport to disable.

  B) Manual: elevated PowerShell:
       .\tools\Export-PeWifiResourcesFromWinRe.ps1
     If %SystemRoot%\System32\Recovery\winre.wim is missing, mount Windows ISO/USB (so a drive has
     \sources\install.wim) and run again, or pass:
       .\tools\Export-PeWifiResourcesFromWinRe.ps1 -InstallWim "E:\sources\install.wim"
     Or point at winre.wim directly:
       .\tools\Export-PeWifiResourcesFromWinRe.ps1 -WinReWim "D:\path\winre.wim" -Index 1

  Then rebuild. The build copies all *.dll from System32\ here into PE, copies
  System32\en-US\*.mui satellites for those DLLs plus netsh.exe.mui (avoids netsh wlan
  "Error 235 in FormatMessages()" when string resources are missing), imports
  Microsoft-NetSh.reg into the offline SOFTWARE hive, and imports Wlansvc-Service.reg
  into the offline SYSTEM hive (wlansvc plus DependOnService closure from WinRE) when
  WinRE merge did not run. If WinRE merge already copied wlansvc into PE SYSTEM,
  Build-RecoveryIso skips this import (re-import often fails with "Error accessing the
  registry"). Otherwise key paths are remapped to PE's active control set. The boot
  script also runs "net start nsi" and "net start wlansvc" after USB drivers load.

If Microsoft-NetSh.reg is missing, wlancfg.dll may copy but netsh may still lack "wlan";
re-run the export script.

If you exported before MUI support was added, delete tools\PeWifiResources\System32 and
re-run the export script so en-US (or your -MuiLang) is populated.
