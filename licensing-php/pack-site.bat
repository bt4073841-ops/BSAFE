@echo off
setlocal EnableExtensions
cd /d "%~dp0"

set "MODE=Upgrade"
if /I "%~1"=="overwrite" set "MODE=Overwrite"
if /I "%~1"=="keep" set "MODE=Keep"
if /I "%~1"=="upgrade" set "MODE=Upgrade"
if /I "%~1"=="settings" set "MODE=Keep"
if /I "%~1"=="fresh" set "MODE=Overwrite"

if "%~1"=="" goto menu
if /I "%~1"=="-h" goto help
if /I "%~1"=="--help" goto help
if /I "%~1"=="/?" goto help
goto run

:menu
echo.
echo  BSAFE licensing portal - build upload zip
echo  ==========================================
echo.
echo   1  Upgrade   - code update, keep config + lic-data, auto-migrate schema [default]
echo   2  Keep      - code only, keep config.php and lic-data unchanged
echo   3  Overwrite - fresh install package (config.php + lic-data README)
echo.
set /p CHOICE="Choose 1-3 [1]: "
if "%CHOICE%"=="" set "CHOICE=1"
if "%CHOICE%"=="1" set "MODE=Upgrade"
if "%CHOICE%"=="2" set "MODE=Keep"
if "%CHOICE%"=="3" set "MODE=Overwrite"
goto run

:help
echo.
echo Usage: pack-site.bat [upgrade^|keep^|overwrite]
echo.
echo   upgrade   Keep config.php and lic-data on server; includes migrations (recommended)
echo   keep      Same as upgrade but DEPLOY text assumes code-only (no schema emphasis)
echo   overwrite Fresh install zip with config.php and lic-data/README.txt
echo.
echo Output: dist\bsafe-portal-{mode}-{timestamp}.zip
echo.
exit /b 0

:run
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\pack-site.ps1" -Mode %MODE%
set "EC=%ERRORLEVEL%"
if not "%EC%"=="0" (
  echo.
  echo pack-site failed with exit code %EC%
  exit /b %EC%
)
exit /b 0
