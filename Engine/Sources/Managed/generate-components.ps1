# Regenerate the typed C# accessors for native components (run after adding/changing
# C++ components or reflected fields; same manual workflow as the HeaderTool).
# The source of truth is the C++ reflection schema (Zen-Entry --run=SchemaDump).
# NOTE: keep this file ASCII-only (Windows PowerShell 5.1 reads BOM-less files as ANSI).
param(
    [string]$Config = "debug"
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot            # .../Engine/Sources
$engine = Split-Path -Parent $root                  # .../Engine
$entry = Join-Path $engine "binaries/win64/$Config/Zen-Entry.exe"
if (-not (Test-Path $entry)) { throw "Zen-Entry.exe not found ($entry). Build the C++ engine first." }

$schema = Join-Path $env:TEMP "zen-schema-dump.json"
# Zen-Entry.exe is a GUI-subsystem app: the call operator (&) does not wait for it and leaves
# $LASTEXITCODE empty, so wait explicitly and check the real exit code.
$dump = Start-Process -FilePath $entry -ArgumentList @("--run=SchemaDump", "--out=$schema") -Wait -PassThru -NoNewWindow
if ($dump.ExitCode -ne 0 -or -not (Test-Path $schema)) { throw "SchemaDump failed (exit=$($dump.ExitCode))" }

$gen = Join-Path $PSScriptRoot "ZenComponentGen/ZenComponentGen.csproj"
$out = Join-Path $PSScriptRoot "ZenManaged/Generated/NativeComponents.g.cs"
dotnet run --project $gen -- --schema $schema --out $out
if ($LASTEXITCODE -ne 0) { throw "ZenComponentGen failed" }
