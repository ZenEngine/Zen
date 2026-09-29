@echo off
setlocal

REM Returns Sharpmake's exit code (CI used to continue past a failed generation because of the trailing "pause").
REM "pause" only when run interactively (CI sets the CI environment variable).
call "%~dp0Engine\Binaries\tools\Sharpmake.Application.exe" /sources('Engine/Zen.Main.sharpmake.cs')
set "ZEN_EXIT=%errorlevel%"
if not "%ZEN_EXIT%"=="0" echo [GenerateProjectFiles] FAILED (exit %ZEN_EXIT%)
if not defined CI pause
exit /b %ZEN_EXIT%
