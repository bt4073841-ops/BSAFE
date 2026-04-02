Option Explicit
' WinPE shell entry: run wpeinit and driver load with no visible console, then start the recovery UI.
' Launched from winpeshl.ini (Build-RecoveryIso.ps1). Paths follow this script's folder (supports -StagingName).
Dim sh, fso, base, exe, drvBat
Const Hidden = 0
Const ShowNormal = 1

Set sh = CreateObject("Wscript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
base = fso.GetParentFolderName(WScript.ScriptFullName)

sh.Run "%SystemRoot%\System32\wpeinit.exe", Hidden, True

drvBat = base & "\LoadUsbDrivers.cmd"
If fso.FileExists(drvBat) Then
  sh.Run "%ComSpec% /c call """ & drvBat & """", Hidden, True
End If

exe = base & "\bsafe_recovery_ui.exe"
If Not fso.FileExists(exe) Then WScript.Quit 2
sh.CurrentDirectory = base
sh.Run Chr(34) & exe & Chr(34), ShowNormal, True
