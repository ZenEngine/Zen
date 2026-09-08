# RhiTestsのシェーダをslangcでDXILにコンパイルし、C++バイト配列ヘッダへ埋め込む。
# シェーダ変更時に手動実行する: powershell -File CompileShaders.ps1
# (ランタイムのファイル依存を避けるため、ImGuiと同じくヘッダ埋め込み方式)

$ErrorActionPreference = 'Stop'
$slangc = 'E:\Zen\Engine\Thirdparty\Slang\bin\slangc.exe'
$shaderDir = $PSScriptRoot
$genDir = Join-Path $shaderDir 'Generated'
New-Item -ItemType Directory -Force $genDir | Out-Null

# (ファイル, エントリ, ステージ, 変数名)
$entries = @(
    # Geometry
    @{ File = 'Geometry.slang'; Entry = 'VsColor';      Stage = 'vertex';  Var = 'g_VsColor' },
    @{ File = 'Geometry.slang'; Entry = 'PsColor';      Stage = 'pixel';   Var = 'g_PsColor' },
    @{ File = 'Geometry.slang'; Entry = 'VsPull';       Stage = 'vertex';  Var = 'g_VsPull' },
    @{ File = 'Geometry.slang'; Entry = 'VsInstanced';  Stage = 'vertex';  Var = 'g_VsInstanced' },
    @{ File = 'Geometry.slang'; Entry = 'VsFullscreen'; Stage = 'vertex';  Var = 'g_VsFullscreenGeom' },
    @{ File = 'Geometry.slang'; Entry = 'VsFullscreenNear'; Stage = 'vertex'; Var = 'g_VsFullscreenNear' },
    @{ File = 'Geometry.slang'; Entry = 'VsFullscreenFar';  Stage = 'vertex'; Var = 'g_VsFullscreenFar' },
    @{ File = 'Geometry.slang'; Entry = 'PsPushColor';  Stage = 'pixel';   Var = 'g_PsPushColor' },
    @{ File = 'Geometry.slang'; Entry = 'PsAlpha';      Stage = 'pixel';   Var = 'g_PsAlpha' },
    @{ File = 'Geometry.slang'; Entry = 'PsDiscard';    Stage = 'pixel';   Var = 'g_PsDiscard' },
    @{ File = 'Geometry.slang'; Entry = 'PsMrt';        Stage = 'pixel';   Var = 'g_PsMrt' },
    @{ File = 'Geometry.slang'; Entry = 'PsMrtAlpha';   Stage = 'pixel';   Var = 'g_PsMrtAlpha' },
    # Compute
    @{ File = 'Compute.slang';  Entry = 'CsWrite2D';      Stage = 'compute'; Var = 'g_CsWrite2D' },
    @{ File = 'Compute.slang';  Entry = 'CsWrite2DArray'; Stage = 'compute'; Var = 'g_CsWrite2DArray' },
    @{ File = 'Compute.slang';  Entry = 'CsTextureLoad';  Stage = 'compute'; Var = 'g_CsTextureLoad' },
    @{ File = 'Compute.slang';  Entry = 'CsAtomics';      Stage = 'compute'; Var = 'g_CsAtomics' },
    @{ File = 'Compute.slang';  Entry = 'CsAtomicMax64';  Stage = 'compute'; Var = 'g_CsAtomicMax64' },
    @{ File = 'Compute.slang';  Entry = 'CsRoundProbe';   Stage = 'compute'; Var = 'g_CsRoundProbe' },
    # Sampling / buffer views
    @{ File = 'Sampling.slang'; Entry = 'VsFullscreen';    Stage = 'vertex'; Var = 'g_VsFullscreen' },
    @{ File = 'Sampling.slang'; Entry = 'PsSample2D';      Stage = 'pixel';  Var = 'g_PsSample2D' },
    @{ File = 'Sampling.slang'; Entry = 'PsSample2DHeapSampler'; Stage = 'pixel'; Var = 'g_PsSample2DHeapSampler' },
    @{ File = 'Sampling.slang'; Entry = 'PsSample3D';      Stage = 'pixel';  Var = 'g_PsSample3D' },
    @{ File = 'Sampling.slang'; Entry = 'PsConstantColor'; Stage = 'pixel';  Var = 'g_PsConstantColor' },
    @{ File = 'Sampling.slang'; Entry = 'PsByteAddress';   Stage = 'pixel';  Var = 'g_PsByteAddress' },
    @{ File = 'Sampling.slang'; Entry = 'PsSampleCube';    Stage = 'pixel';  Var = 'g_PsSampleCube' },
    @{ File = 'Compute.slang';  Entry = 'CsWriteCubeFaces'; Stage = 'compute'; Var = 'g_CsWriteCubeFaces' },
    # RayTracing(インライン RayQuery)
    @{ File = 'RayTracing.slang'; Entry = 'CsRayQuery';     Stage = 'compute'; Var = 'g_CsRayQuery' },
    # メッシュシェーダ(DispatchMesh / DispatchMeshIndirect)
    @{ File = 'Mesh.slang';       Entry = 'MsTriangle';     Stage = 'mesh';    Var = 'g_MsTriangle' },
    @{ File = 'Mesh.slang';       Entry = 'PsMeshPayload';  Stage = 'pixel';   Var = 'g_PsMeshPayload' }
)

$header = "// このファイルはCompileShaders.ps1によって自動生成されています。手で編集しないでください。`r`n#pragma once`r`n#include <cstdint>`r`n`r`nnamespace zen::test::shaders`r`n{`r`n"

$tmp = Join-Path $genDir '_tmp.dxil'
foreach ($e in $entries)
{
    $inputPath = Join-Path $shaderDir $e.File
    & $slangc $inputPath -profile sm_6_6 -target dxil -entry $e.Entry -stage $e.Stage -o $tmp | Out-Null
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

[System.IO.File]::WriteAllText((Join-Path $genDir 'TestShaders.h'), $header)
Remove-Item $tmp -ErrorAction SilentlyContinue
Write-Host "generated: $(Join-Path $genDir 'TestShaders.h')"
