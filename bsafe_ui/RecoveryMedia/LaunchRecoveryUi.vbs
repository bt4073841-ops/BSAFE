Option Explicit
' Starts bsafe_recovery_ui.exe from this script's folder without a console window.
Dim sh, fso, base, exe
Set sh = CreateObject("Wscript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
base = fso.GetParentFolderName(WScript.ScriptFullName)
exe = base & "\bsafe_recovery_ui.exe"
If Not fso.FileExists(exe) Then WScript.Quit 1
sh.CurrentDirectory = base
' Wait for the GUI (True): if we return immediately, startnet.cmd reaches "exit" and WinPE shuts down.
sh.Run Chr(34) & exe & Chr(34), 1, True
