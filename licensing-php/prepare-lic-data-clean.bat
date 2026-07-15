@echo off
setlocal EnableExtensions
cd /d "%~dp0"

if "%~1"=="" (
  echo.
  echo  Prepare clean lic-data from backup
  echo  =================================
  echo.
  echo  Keeps: site settings ^(Stripe, SMTP, secrets^), optional releases/
  echo  Drops: blocklist, rate limits, customer users, licenses, logs
  echo.
  set /p BACKUP="Path to backup lic-data folder: "
  set /p OUT="Path for NEW clean lic-data folder: "
  if "!BACKUP!"=="" exit /b 1
  if "!OUT!"=="" exit /b 1
  php scripts\prepare-lic-data-clean.php --backup="!BACKUP!" --output="!OUT!"
  exit /b %ERRORLEVEL%
)

php scripts\prepare-lic-data-clean.php %*
exit /b %ERRORLEVEL%
