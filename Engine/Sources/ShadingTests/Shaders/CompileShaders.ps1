# ShadingTests のシェーダを slangc で DXIL にコンパイルし、C++ バイト配列ヘッダへ埋め込む。
# シェーダ変更時に手動実行する: powershell -File CompileShaders.ps1
# (RhiTests と同じヘッダ埋め込み方式。テスト exe に .shaderpkg 依存を持ち込まないため)
#
# -I はエンジンのシェーダソースルート。import ZnShaders.Shading.Brdf をそこから解決する
# (= 出荷しているモジュールの実体をそのままテストする。写しは作らない)。

$ErrorActionPreference = 'Stop'
$engineRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$slangc = Join-Path $engineRoot 'Thirdparty/Slang/bin/slangc.exe'
$shaderRoot = Join-Path $engineRoot 'Shaders/Private'
if (-not (Test-Path -LiteralPath $slangc)) { throw "slangc not found: $slangc" }
$shaderDir = $PSScriptRoot
$genDir = Join-Path $shaderDir 'Generated'
New-Item -ItemType Directory -Force $genDir | Out-Null

# (ファイル, エントリ, ステージ, 変数名)
$entries = @(
    @{ File = 'BrdfEnergy.slang'; Entry = 'CsBrdfEnergy'; Stage = 'compute'; Var = 'g_CsBrdfEnergy' }
    @{ File = 'SpecularAa.slang'; Entry = 'CsSpecularAa'; Stage = 'compute'; Var = 'g_CsSpecularAa' }
)

$header = "// このファイルはCompileShaders.ps1によって自動生成されています。手で編集しないでください。`r`n#pragma once`r`n#include <cstdint>`r`n`r`nnamespace zen::test::shaders`r`n{`r`n"

$tmp = Join-Path $genDir '_tmp.dxil'
foreach ($e in $entries)
{
    $inputPath = Join-Path $shaderDir $e.File
    & $slangc $inputPath -I $shaderRoot -profile sm_6_6 -target dxil -entry $e.Entry -stage $e.Stage -o $tmp | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "slangc failed: $($e.File):$($e.Entry)" }

    $bytes = [System.IO.File]::ReadAllBytes($tmp)
    $header += "`tinline constexpr uint8_t $($e.Var)[] = {`r`n"
    for ($i = 0; $i -lt $bytes.Length; $i += 16)
    {
        $slice = $bytes[$i..([Math]::Min($i + 15, $bytes.Length - 1))]
        $header += "`t`t" + (($slice | ForEach-Object { "0x{0:x2}" -f $_ }) -join ', ') + ",`r`n"
    }
    $header += "`t};`r`n`r`n"
    Write-Host "compiled: $($e.File):$($e.Entry) -> $($bytes.Length) bytes"
}
$header += "}`r`n"

[System.IO.File]::WriteAllText((Join-Path $genDir 'ShadingTestShaders.h'), $header)
Remove-Item $tmp -ErrorAction SilentlyContinue
Write-Host "generated: $(Join-Path $genDir 'ShadingTestShaders.h')"
