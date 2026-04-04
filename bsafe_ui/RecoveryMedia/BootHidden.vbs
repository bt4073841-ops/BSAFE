Option Explicit
' WinPE shell entry: run wpeinit and driver load with no visible console, then start the recovery UI.
' Manual launch from Program Files\BSAFE, or fallback when winpeshl uses startnet.cmd. Image builds may use System32\BsafePeBoot.vbs for silent boot.
' Bottom bar (Windows-style status strip): System32\BsafePeBootSplash.hta via mshta while wpeinit runs (if present).
Dim sh, fso, base, exe, drvBat, doneFlag, splashHta, tmpDir, df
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

sh.Run "%SystemRoot%\System32\wpeinit.exe", Hidden, True

If fso.FileExists(splashHta) Then
  tmpDir = sh.ExpandEnvironmentStrings("%SystemRoot%\Temp")
  If Not fso.FolderExists(tmpDir) Then fso.CreateFolder tmpDir
  Set df = fso.CreateTextFile(doneFlag, True)
  df.Close
  Set df = Nothing
End If

drvBat = base & "\LoadUsbDrivers.cmd"
If fso.FileExists(drvBat) Then
  sh.Run "%ComSpec% /c call """ & drvBat & """", Hidden, True
End If

exe = base & "\bsafe_recovery_ui.exe"
If Not fso.FileExists(exe) Then WScript.Quit 2
sh.CurrentDirectory = base
sh.Run Chr(34) & exe & Chr(34), ShowNormal, True
