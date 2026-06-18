@echo off
setlocal

set SCRIPT_DIR=%~dp0
set TOOL_PROJECT=%SCRIPT_DIR%Engine\Tools\ZenDependencies\ZenDependencies.csproj
set TOOL_RELEASE_DLL=%SCRIPT_DIR%Engine\Tools\ZenDependencies\bin\Release\net8.0\ZenDependencies.dll
set TOOL_DEBUG_DLL=%SCRIPT_DIR%Engine\Tools\ZenDependencies\bin\Debug\net8.0\ZenDependencies.dll
set TOOL_EXE=%SCRIPT_DIR%Engine\Binaries\tools\ZenDependencies.exe

set DOTNET_CLI_HOME=%SCRIPT_DIR%.dotnet
set NUGET_PACKAGES=%SCRIPT_DIR%.nuget\packages
set NUGET_HTTP_CACHE_PATH=%SCRIPT_DIR%.nuget\http-cache
set NUGET_PLUGINS_CACHE_PATH=%SCRIPT_DIR%.nuget\plugins-cache
set APPDATA=%SCRIPT_DIR%.dotnet\AppData\Roaming

if exist "%TOOL_RELEASE_DLL%" (
    dotnet "%TOOL_RELEASE_DLL%" thirdparty %*
) else if exist "%TOOL_DEBUG_DLL%" (
    dotnet "%TOOL_DEBUG_DLL%" thirdparty %*
) else (
    dotnet build "%TOOL_PROJECT%" -c Release
    if errorlevel 1 exit /b 1
    if not exist "%TOOL_RELEASE_DLL%" exit /b 1
    dotnet "%TOOL_RELEASE_DLL%" thirdparty %*
)
set RESULT=%ERRORLEVEL%

if not "%RESULT%"=="0" (
    echo.
    echo BuildThirdparty failed with exit code %RESULT%.
)

exit /b %RESULT%
