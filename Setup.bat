@echo off

%~dp0Engine\binaries\tools\ZenDependencies.exe install "%~dp0ZenDeps.json" --platform Windows

dotnet publish "%~dp0Engine\Tools\Sharpmake\Sharpmake.Application\Sharpmake.Application.csproj" -c Release -r win-x64 -o "%~dp0Engine\binaries\tools"

pause