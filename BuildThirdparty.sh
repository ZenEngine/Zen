#!/usr/bin/env sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TOOL_PROJECT="$SCRIPT_DIR/Engine/Tools/ZenDependencies/ZenDependencies.csproj"
TOOL_RELEASE_DLL="$SCRIPT_DIR/Engine/Tools/ZenDependencies/bin/Release/net8.0/ZenDependencies.dll"
TOOL_DEBUG_DLL="$SCRIPT_DIR/Engine/Tools/ZenDependencies/bin/Debug/net8.0/ZenDependencies.dll"
TOOL_EXE="$SCRIPT_DIR/Engine/Binaries/tools/ZenDependencies"

export DOTNET_CLI_HOME="$SCRIPT_DIR/.dotnet"
export NUGET_PACKAGES="$SCRIPT_DIR/.nuget/packages"
export NUGET_HTTP_CACHE_PATH="$SCRIPT_DIR/.nuget/http-cache"
export NUGET_PLUGINS_CACHE_PATH="$SCRIPT_DIR/.nuget/plugins-cache"
export HOME="$SCRIPT_DIR/.dotnet/home"

if [ -f "$TOOL_RELEASE_DLL" ]; then
    dotnet "$TOOL_RELEASE_DLL" thirdparty "$@"
elif [ -f "$TOOL_DEBUG_DLL" ]; then
    dotnet "$TOOL_DEBUG_DLL" thirdparty "$@"
else
    dotnet build "$TOOL_PROJECT" -c Release
    test -f "$TOOL_RELEASE_DLL"
    dotnet "$TOOL_RELEASE_DLL" thirdparty "$@"
fi
