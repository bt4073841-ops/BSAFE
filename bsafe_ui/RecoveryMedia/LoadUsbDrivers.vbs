Option Explicit
' WinPE: load third-party drivers with at most one hidden cmd session (avoids a flash per .inf).
' Scans <this script's folder>\Drivers and <drive>:\BSAFE-PE-Drivers on ready fixed/removable/network drives (never X:).
Const Hidden = 0

Dim sh, fso, base, dr, comspec, tmpCmd, i, nInf, tf, line, d, p, tmpDir

Set sh = CreateObject("Wscript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
base = fso.GetParentFolderName(WScript.ScriptFullName)
dr = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\drvload.exe")
comspec = sh.ExpandEnvironmentStrings("%ComSpec%")

If Not fso.FileExists(dr) Then WScript.Quit 0

Dim infs()
nInf = 0

Sub PushInf(ByVal infPath)
  ReDim Preserve infs(nInf)
  infs(nInf) = infPath
  nInf = nInf + 1
End Sub

Sub CollectInfsRecursive(ByVal folderPath)
  Dim fld, f, sf
  On Error Resume Next
  Set fld = fso.GetFolder(folderPath)
  If Err.Number <> 0 Then
    Err.Clear
    On Error GoTo 0
    Exit Sub
  End If
  On Error GoTo 0
  For Each f In fld.Files
    If LCase(fso.GetExtensionName(f.Name)) = "inf" Then PushInf f.Path
  Next
  For Each sf In fld.SubFolders
    CollectInfsRecursive sf.Path
  Next
End Sub

If fso.FolderExists(base & "\Drivers") Then CollectInfsRecursive base & "\Drivers"

On Error Resume Next
For Each d In fso.Drives
  If Err.Number <> 0 Then
    Err.Clear
  Else
    If UCase(d.DriveLetter) <> "X" Then
      ' 1 removable, 2 fixed, 3 remote (network share)
      If d.DriveType = 1 Or d.DriveType = 2 Or d.DriveType = 3 Then
        If d.IsReady Then
          p = d.Path & "\BSAFE-PE-Drivers"
          If fso.FolderExists(p) Then CollectInfsRecursive p
        End If
      End If
    End If
  End If
Next
On Error GoTo 0

If nInf = 0 Then WScript.Quit 0

tmpDir = sh.ExpandEnvironmentStrings("%TEMP%")
If Not fso.FolderExists(tmpDir) Then
  tmpDir = sh.ExpandEnvironmentStrings("%SystemRoot%\Temp")
  If Not fso.FolderExists(tmpDir) Then fso.CreateFolder tmpDir
End If
tmpCmd = tmpDir & "\" & fso.GetTempName & "_bsafe_drv.cmd"

Set tf = fso.CreateTextFile(tmpCmd, True)
tf.WriteLine "@echo off"
For i = 0 To nInf - 1
  line = Chr(34) & dr & Chr(34) & " " & Chr(34) & infs(i) & Chr(34) & " 1>nul 2>&1"
  tf.WriteLine line
Next
tf.Close
Set tf = Nothing

sh.Run comspec & " /c """ & tmpCmd & """", Hidden, True

On Error Resume Next
fso.DeleteFile tmpCmd, True
On Error GoTo 0
