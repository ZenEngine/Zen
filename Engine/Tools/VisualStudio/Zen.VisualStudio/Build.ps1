<#
.SYNOPSIS
  Zen の Visual Studio 拡張(Zen.VisualStudio.vsix)をビルドする。Docs/Design/VisualStudioExtension.md。

.DESCRIPTION
  VSIX の作成タスク(VSSDK BuildTools)は .NET Framework の MSBuild でしか動かないので、dotnet build ではなく
  VS 同梱の MSBuild.exe を vswhere で探して呼ぶ。固定パスは書かない(AGENTS.md §7)。

.PARAMETER Configuration
  Debug / Release(既定 Release)。
.PARAMETER Deploy
  ビルド後に VS の実験インスタンス(devenv /rootsuffix Exp)へ配置する(拡張の開発・検証用)。
.PARAMETER Install
  ビルド後に VSIXInstaller で通常の VS へインストールする(VS を閉じてから。入れ替えは VS の再起動後に効く)。
#>
[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release")] [string]$Configuration = "Release",
    [switch]$Deploy,
    [switch]$Install
)
$ErrorActionPreference = "Stop"

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe が見つかりません(Visual Studio Installer が必要です): $vswhere"
}
$msbuild = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
if (-not $msbuild) {
    throw "MSBuild.exe が見つかりません(Visual Studio 2022 以降が必要です)"
}
$vsRoot = & $vswhere -latest -products * -property installationPath | Select-Object -First 1

$project = Join-Path $PSScriptRoot "Zen.VisualStudio.csproj"
$args = @($project, "/restore", "/nologo", "/v:m", "/p:Configuration=$Configuration")
if ($Deploy) {
    $args += "/p:DeployExtension=true"
}
Write-Host "[Zen.VisualStudio] $msbuild $($args -join ' ')"
& $msbuild @args
if ($LASTEXITCODE -ne 0) {
    throw "ビルドに失敗しました(exit $LASTEXITCODE)"
}

$vsix = Join-Path $PSScriptRoot "bin\$Configuration\net472\Zen.VisualStudio.vsix"
if (-not (Test-Path $vsix)) {
    throw "VSIX が出力されていません: $vsix"
}
Write-Host "[Zen.VisualStudio] 出力: $vsix"

if ($Install) {
    $installer = Join-Path $vsRoot "Common7\IDE\VSIXInstaller.exe"
    if (-not (Test-Path $installer)) {
        throw "VSIXInstaller.exe が見つかりません: $installer"
    }
    Write-Host "[Zen.VisualStudio] インストール: $installer /quiet $vsix"
    & $installer /quiet $vsix
    Write-Host "[Zen.VisualStudio] VSIXInstaller exit $LASTEXITCODE(1001 = 既に同じ版が入っている。反映は VS の再起動後)"
}
