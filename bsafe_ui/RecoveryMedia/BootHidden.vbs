Option Explicit
' WinPE shell entry: run wpeinit and driver load with no visible console, then start the recovery UI.
' Manual launch from Program Files\BSAFE, or fallback when winpeshl uses startnet.cmd. Image builds may use System32\BsafePeBoot.vbs for silent boot.
' Full-screen curtain: System32\BsafePeBootSplash.hta via mshta while wpeinit runs (if present).
' Core boot sequence must match BootPeCoreFragment.vbs (see tools/Verify-PeBootScriptParity.ps1).
Dim sh, fso, base, exe, drvBat, drvVbs, ws, doneFlag, splashHta, tmpDir, df, netcfgExe, comspec, wpeExe, netExe, stackCmd
Const Hidden = 0
Const ShowNormal = 1

Set sh = CreateObject("Wscript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
base = fso.GetParentFolderName(WScript.ScriptFullName)

doneFlag = sh.ExpandEnvironmentStrings("%SystemRoot%\Temp\BSAFE_wpeinit.done")
splashHta = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\BsafePeBootSplash.hta")

If fso.FileExists(splashHta) And fso.FileExists(sh.ExpandEnvironmentStrings("%SystemRoot%\System32\mshta.exe")) Then
  If fso.FileExists(doneFlag) Then fso.DeleteFile doneFlag, True
  ' 3 = maximized: full-screen curtain while wpeinit and driver load run (style 1 left a normal window gap).
  sh.Run "%SystemRoot%\System32\mshta.exe """ & splashHta & """", 3, False
End If

' Run netcfg and wpeinit directly (hidden). Do not wrap in cmd.exe /c: WinPE often flashes a conhost window even when "hidden".
wpeExe = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\wpeinit.exe")
netcfgExe = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\netcfg.exe")
If fso.FileExists(netcfgExe) Then
  sh.Run Chr(34) & netcfgExe & Chr(34) & " -e -c p -i MS_NDISUIO", Hidden, True
End If
sh.Run Chr(34) & wpeExe & Chr(34), Hidden, True

' Prefer LoadUsbDrivers.vbs (no cmd). Fall back to hidden cmd + LoadUsbDrivers.cmd only if .vbs is absent.
drvBat = base & "\LoadUsbDrivers.cmd"
drvVbs = base & "\LoadUsbDrivers.vbs"
ws = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\wscript.exe")
comspec = sh.ExpandEnvironmentStrings("%ComSpec%")
If fso.FileExists(drvVbs) Then
  sh.Run Chr(34) & ws & Chr(34) & " //Nologo //B " & Chr(34) & drvVbs & Chr(34), Hidden, True
ElseIf fso.FileExists(drvBat) Then
  sh.Run comspec & " /c call """ & drvBat & """ >nul 2>&1", Hidden, True
End If

' WLAN: WinRE merge drops BSAFE_StartWlanStack.cmd (deps + prologue). Else RpcSs, nsi, Dhcp, NlaSvc, then wlansvc (reduces 1068).
netExe = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\net.exe")
stackCmd = base & "\BSAFE_StartWlanStack.cmd"
If fso.FileExists(netExe) Then
  If fso.FileExists(stackCmd) Then
    sh.Run comspec & " /c call """ & stackCmd & """", Hidden, True
  Else
    sh.Run Chr(34) & netExe & Chr(34) & " start RpcSs", Hidden, True
    sh.Run Chr(34) & netExe & Chr(34) & " start nsi", Hidden, True
    sh.Run Chr(34) & netExe & Chr(34) & " start Dhcp", Hidden, True
    sh.Run Chr(34) & netExe & Chr(34) & " start NlaSvc", Hidden, True
    sh.Run Chr(34) & netExe & Chr(34) & " start wlansvc", Hidden, True
  End If
End If

exe = base & "\bsafe_recovery_ui.exe"
If Not fso.FileExists(exe) Then WScript.Quit 2
sh.CurrentDirectory = base

' HTA watches for this file and closes; create it only immediately before launching the UI so the curtain stays through wpeinit + driver load.
If fso.FileExists(splashHta) Then
  tmpDir = sh.ExpandEnvironmentStrings("%SystemRoot%\Temp")
  If Not fso.FolderExists(tmpDir) Then fso.CreateFolder tmpDir
  Set df = fso.CreateTextFile(doneFlag, True)
  df.Close
  Set df = Nothing
End If

sh.Run Chr(34) & exe & Chr(34), ShowNormal, True
