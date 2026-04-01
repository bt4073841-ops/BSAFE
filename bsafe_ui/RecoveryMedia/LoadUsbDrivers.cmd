@echo off
setlocal EnableExtensions
rem BSAFE WinPE: load third-party drivers before the recovery GUI starts.
rem (1) Image: drop driver packages under a "Drivers" folder next to this script (under Program Files\<StagingName>\)
rem (2) USB:   create BSAFE-PE-Drivers on the USB volume root and add packages there

set "DR=%SystemRoot%\System32\drvload.exe"
if not exist "%DR%" (
  echo LoadUsbDrivers: drvload.exe not found.
  goto :eof
)

set "ROOT=%~dp0"
if exist "%ROOT%Drivers\" (
  echo BSAFE: scanning "%ROOT%Drivers" ...
  for /r "%ROOT%Drivers" %%I in (*.inf) do (
    echo   drvload "%%I"
    "%DR%" "%%I" 1>nul 2>&1
  )
)

rem Skip X: (WinPE RAM disk). Other letters may be USB, CD, or local disks.
for %%L in (A B C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
  if /I not "%%L"=="X" if exist "%%L:\BSAFE-PE-Drivers\" (
    echo BSAFE: scanning %%L:\BSAFE-PE-Drivers ...
    for /r "%%L:\BSAFE-PE-Drivers" %%I in (*.inf) do (
      echo   drvload "%%I"
      "%DR%" "%%I" 1>nul 2>&1
    )
  )
)

endlocal
