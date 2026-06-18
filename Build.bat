@echo off
setlocal

set "SCRIPT_DIR=%~dp0"
set "PROJECT_NAME=%~1"
set "CONFIGURATION=%~2"
set "PLATFORM=%~3"

if "%PROJECT_NAME%"=="" set "PROJECT_NAME=Entry"
if "%CONFIGURATION%"=="" set "CONFIGURATION=Debug"
if "%PLATFORM%"=="" set "PLATFORM=x64"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo vswhere.exe was not found. Install Visual Studio Installer.
    exit /b 1
)

set "VSINSTALLDIR="
for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -requires Microsoft.Component.MSBuild -property installationPath`) do (
    set "VSINSTALLDIR=%%I"
)

if "%VSINSTALLDIR%"=="" (
    echo Visual Studio with MSBuild was not found.
    exit /b 1
)

set "MSBUILD=%VSINSTALLDIR%\MSBuild\Current\Bin\amd64\MSBuild.exe"
if not exist "%MSBUILD%" set "MSBUILD=%VSINSTALLDIR%\MSBuild\Current\Bin\MSBuild.exe"

if not exist "%MSBUILD%" (
    echo MSBuild.exe was not found under "%VSINSTALLDIR%".
    exit /b 1
)

set "PROJECT_FILE=%SCRIPT_DIR%Engine\Intermediate\ProjectFiles\%PROJECT_NAME%\%PROJECT_NAME%_Win64.vcxproj"
if not exist "%PROJECT_FILE%" (
    echo Project file was not found: "%PROJECT_FILE%"
    echo Run GenerateProjectFiles.bat first, or pass a valid project name.
    exit /b 1
)

"%MSBUILD%" "%PROJECT_FILE%" /p:Configuration=%CONFIGURATION% /p:Platform=%PLATFORM% /m /nr:false
exit /b %ERRORLEVEL%
