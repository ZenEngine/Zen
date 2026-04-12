@echo off

echo %~dp0Engine\binaries\dotnet\ZenDependencies.exe

%~dp0Engine\binaries\dotnet\ZenDependencies.exe install "%~dp0ZenDeps.json" --platform Windows