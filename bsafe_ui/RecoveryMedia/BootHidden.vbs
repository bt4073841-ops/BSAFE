Option Explicit
' WinPE shell entry: run wpeinit and driver load with no visible console, then start the recovery UI.
' Manual launch from Program Files\BSAFE, or fallback when winpeshl uses startnet.cmd. Image builds may use System32\BsafePeBoot.vbs for silent boot.
' Bottom bar (Windows-style status strip): System32\BsafePeBootSplash.hta via mshta while wpeinit runs (if present).
' Core boot sequence must match BootPeCoreFragment.vbs (see tools/Verify-PeBootScriptParity.ps1).
Dim sh, fso, base, exe, drvBat, drvVbs, ws, doneFlag, splashHta, tmpDir, df, netcfgExe, comspec, wpeExe, chain
Const Hidden = 0
Const ShowNormal = 1

Set sh = CreateObject("Wscript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
base = fso.GetParentFolderName(WScript.ScriptFullName)

doneFlag = sh.ExpandEnvironmentStrings("%SystemRoot%\Temp\BSAFE_wpeinit.done")
splashHta = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\BsafePeBootSplash.hta")

If fso.FileExists(splashHta) And fso.FileExists(sh.ExpandEnvironmentStrings("%SystemRoot%\System32\mshta.exe")) Then
  If fso.FileExists(doneFlag) Then fso.DeleteFile doneFlag, True
  sh.Run "%SystemRoot%\System32\mshta.exe """ & splashHta & """", 1, False
End If

' One hidden cmd for netcfg + wpeinit (fewer conhost flashes than two separate Run calls).
comspec = sh.ExpandEnvironmentStrings("%ComSpec%")
wpeExe = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\wpeinit.exe")
netcfgExe = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\netcfg.exe")
If fso.FileExists(netcfgExe) Then
  chain = Chr(34) & netcfgExe & Chr(34) & " -e -c p -i MS_NDISUIO && " & Chr(34) & wpeExe & Chr(34)
Else
  chain = Chr(34) & wpeExe & Chr(34)
End If
sh.Run comspec & " /c " & Chr(34) & chain & Chr(34), Hidden, True

' Prefer one hidden cmd + LoadUsbDrivers.cmd (single process). VBS driver loop only if .cmd is missing.
drvBat = base & "\LoadUsbDrivers.cmd"
drvVbs = base & "\LoadUsbDrivers.vbs"
ws = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\wscript.exe")
If fso.FileExists(drvBat) Then
  sh.Run comspec & " /c call """ & drvBat & """ >nul 2>&1", Hidden, True
ElseIf fso.FileExists(drvVbs) Then
  sh.Run Chr(34) & ws & Chr(34) & " //Nologo //B " & Chr(34) & drvVbs & Chr(34), Hidden, True
End If

exe = base & "\bsafe_recovery_ui.exe"
If Not fso.FileExists(exe) Then WScript.Quit 2
sh.CurrentDirectory = base

' HTA watches for this file and closes; create it only immediately before launching the UI so the bar stays through wpeinit + driver load.
If fso.FileExists(splashHta) Then
  tmpDir = sh.ExpandEnvironmentStrings("%SystemRoot%\Temp")
  If Not fso.FolderExists(tmpDir) Then fso.CreateFolder tmpDir
  Set df = fso.CreateTextFile(doneFlag, True)
  df.Close
  Set df = Nothing
End If

sh.Run Chr(34) & exe & Chr(34), ShowNormal, True
