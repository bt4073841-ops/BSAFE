Option Explicit
' WinPE: load third-party drivers without spawning cmd.exe (mirrors LoadUsbDrivers.cmd).
' Scans <this script's folder>\Drivers and <letter>:\BSAFE-PE-Drivers (all letters except X).
Const Hidden = 0

Dim sh, fso, base, dr, letter, rootUsb

Set sh = CreateObject("Wscript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
base = fso.GetParentFolderName(WScript.ScriptFullName)
dr = sh.ExpandEnvironmentStrings("%SystemRoot%\System32\drvload.exe")

If Not fso.FileExists(dr) Then WScript.Quit 0

Sub DrvloadRecursive(ByVal folderPath)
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
    If LCase(fso.GetExtensionName(f.Name)) = "inf" Then
      sh.Run Chr(34) & dr & Chr(34) & " " & Chr(34) & f.Path & Chr(34), Hidden, True
    End If
  Next
  For Each sf In fld.SubFolders
    DrvloadRecursive sf.Path
  Next
End Sub

If fso.FolderExists(base & "\Drivers") Then
  DrvloadRecursive base & "\Drivers"
End If

For letter = 65 To 90
  If letter <> 88 Then
    rootUsb = Chr(letter) & ":\BSAFE-PE-Drivers"
    If fso.FolderExists(rootUsb) Then DrvloadRecursive rootUsb
  End If
Next
