@echo off

REM Publish the tools BEFORE using them. Previously the install step (below) ran first,
REM so a freshly-built ZenDependencies.exe was never used (the old exe kept running).
dotnet publish "%~dp0Engine\Tools\ZenDependencies\ZenDependencies.csproj" -c Release -r win-x64 --self-contained false /p:PublishSingleFile=true /p:UseAppHost=true -o "%~dp0Engine\binaries\tools"
dotnet publish "%~dp0Engine\Tools\Sharpmake\Sharpmake.Application\Sharpmake.Application.csproj" -c Release -r win-x64 -o "%~dp0Engine\binaries\tools"

%~dp0Engine\binaries\tools\ZenDependencies.exe install "%~dp0ZenDeps.json" --platform Windows

REM Copy Slang tools (slangc.exe + dependent DLLs/locales) into binaries\tools;
REM the shader build looks for slangc.exe there. Without this a clean CI checkout fails.
xcopy /Y /E /I "%~dp0Engine\Thirdparty\Slang\bin" "%~dp0Engine\binaries\tools"

pause
