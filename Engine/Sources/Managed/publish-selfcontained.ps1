# Publish the self-contained script runtime (no dependency on a machine-installed .NET)
# to <Engine>/binaries/managed-selfcontained. The C++ ScriptHost auto-detects the bundled
# hostfxr when ScriptHostDesc.managedDirectory points at this directory.
# NOTE: keep this file ASCII-only (Windows PowerShell 5.1 reads BOM-less files as ANSI).
param(
    [string]$Configuration = "Release"
)
$ErrorActionPreference = "Stop"
$engine = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)   # .../Engine
$out = Join-Path $engine "binaries/managed-selfcontained"
dotnet publish (Join-Path $PSScriptRoot "ZenManagedBundle/ZenManagedBundle.csproj") -c $Configuration -o $out
if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed" }
Write-Host "self-contained publish done: $out"
