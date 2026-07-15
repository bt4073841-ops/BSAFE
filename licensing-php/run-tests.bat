@echo off
setlocal
cd /d "%~dp0"
php tests\run_all.php
exit /b %ERRORLEVEL%
