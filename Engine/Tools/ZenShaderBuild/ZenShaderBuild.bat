@echo off
setlocal EnableExtensions

set "SCRIPT_DIR=%~dp0"
for %%I in ("%SCRIPT_DIR%..\..") do set "ENGINE_DIR=%%~fI"

if not defined ZEN_SHADERBUILD_CONFIGURATION (
    set "ZEN_SHADERBUILD_CONFIGURATION=Debug"
)

if not defined ZEN_SHADERBUILD_OUTPUT_DIR (
    set "ZEN_SHADERBUILD_OUTPUT_DIR=%ENGINE_DIR%\Binaries\Win64\%ZEN_SHADERBUILD_CONFIGURATION%"
)

set "ZEN_SHADERBUILD_EXE=%ZEN_SHADERBUILD_OUTPUT_DIR%\Zen-ShaderBuild.exe"

if not exist "%ZEN_SHADERBUILD_EXE%" (
    echo ZenShaderBuild: %ZEN_SHADERBUILD_EXE% was not found. Building tool...
    set "DOTNET_CLI_UI_LANGUAGE=en"
    set "VSLANG=1033"
    dotnet build "%SCRIPT_DIR%ZenShaderBuild.csproj" -c "%ZEN_SHADERBUILD_CONFIGURATION%" "-p:ZenShaderBuildOutputDir=%ZEN_SHADERBUILD_OUTPUT_DIR%" -nologo -v:q
    if errorlevel 1 exit /b %errorlevel%
)

if not exist "%ZEN_SHADERBUILD_EXE%" (
    echo ZenShaderBuild: expected tool was not produced at %ZEN_SHADERBUILD_EXE%.
    exit /b 1
)

"%ZEN_SHADERBUILD_EXE%" %*
exit /b %errorlevel%
