@echo off
setlocal

REM Publish the tools BEFORE using them. Previously the install step (below) ran first,
REM so a freshly-built ZenDependencies.exe was never used (the old exe kept running).
REM Every step checks its exit code: a failure stops here with a non-zero exit code
REM (CI used to continue past failures because the script always ended with "pause").
dotnet publish "%~dp0Engine\Tools\ZenDependencies\ZenDependencies.csproj" -c Release -r win-x64 --self-contained false /p:PublishSingleFile=true /p:UseAppHost=true -o "%~dp0Engine\binaries\tools" || goto :fail
dotnet publish "%~dp0Engine\Tools\Sharpmake\Sharpmake.Application\Sharpmake.Application.csproj" -c Release -r win-x64 -o "%~dp0Engine\binaries\tools" || goto :fail
REM .znproj entry point (Docs/Design/ProjectLauncher.md). Single file so it can be copied to %LOCALAPPDATA%\Zen\Bin.
dotnet publish "%~dp0Engine\Tools\ZenVersionSelector\ZenVersionSelector.csproj" -c Release -r win-x64 --self-contained false /p:PublishSingleFile=true -o "%~dp0Engine\binaries\tools" || goto :fail

REM Private packages (ZenThirdparty) need a GitHub token: GITHUB_TOKEN / GH_TOKEN, gh CLI, or git credentials.
"%~dp0Engine\binaries\tools\ZenDependencies.exe" install "%~dp0ZenDeps.json" --platform Windows || goto :fail

REM uv runs the repo's Python scripts (presubmit / clang_tidy_diff). Verify.ps1 and CI fail without it.
"%~dp0Engine\Thirdparty\uv\uv.exe" --version || goto :fail

REM Copy Slang tools (slangc.exe + dependent DLLs/locales) into binaries\tools;
REM the shader build looks for slangc.exe there. Without this a clean CI checkout fails.
xcopy /Y /E /I "%~dp0Engine\Thirdparty\Slang\bin" "%~dp0Engine\binaries\tools" || goto :fail

REM Register this engine in %LOCALAPPDATA%\Zen\Engines.json, install the shared selector and associate .znproj (HKCU).
REM Skipped on CI so build machines keep no per-user registration.
if not defined CI (
	"%~dp0Engine\binaries\tools\ZenVersionSelector.exe" --no-ui install "%~dp0." || goto :fail
)

echo [Setup] OK
if not defined CI pause
exit /b 0

:fail
set "ZEN_EXIT=%errorlevel%"
echo [Setup] FAILED (exit %ZEN_EXIT%)
if not defined CI pause
exit /b %ZEN_EXIT%
