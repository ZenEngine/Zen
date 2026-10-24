# RhiTestsのシェーダをslangcでDXILにコンパイルし、C++バイト配列ヘッダへ埋め込む。
# シェーダ変更時に手動実行する: powershell -File CompileShaders.ps1
# (ランタイムのファイル依存を避けるため、ImGuiと同じくヘッダ埋め込み方式)
# エントリの Header 省略時は Generated/TestShaders.h へ、指定時はそのヘッダへ出す(golden 照合テストは GoldenShaders.h)。
# このファイルは UTF-8(BOM 付き)で保存する(Windows PowerShell 5.1 は BOM 無しを CP932 として読み、日本語が化けるため)。

$ErrorActionPreference = 'Stop'
$slangc = Join-Path $PSScriptRoot '..\..\..\Thirdparty\Slang\bin\slangc.exe'
if (-not (Test-Path -LiteralPath $slangc)) { throw "slangc が見つかりません: $slangc" }
# DXIL 化に使う DXC はリポジトリの Engine/binaries/tools のものを明示する(指定しないと slangc は PATH 上の dxcompiler.dll を拾い、
# 環境ごとに版が変わる。SM 6.8 以上には DXC 1.8 以降が要る)。
$dxcDir = Join-Path $PSScriptRoot '..\..\..\binaries\tools'
if (-not (Test-Path -LiteralPath (Join-Path $dxcDir 'dxcompiler.dll'))) { throw "dxcompiler.dll が見つかりません: $dxcDir" }
$dxcDir = (Resolve-Path -LiteralPath $dxcDir).Path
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
    @{ File = 'Mesh.slang';       Entry = 'PsMeshPayload';  Stage = 'pixel';   Var = 'g_PsMeshPayload' },
    # golden 照合テスト(Generated/GoldenShaders.h)
    @{ File = 'Depth.slang'; Entry = 'VsDepthColumns';    Stage = 'vertex';  Var = 'g_VsDepthColumns';    Header = 'GoldenShaders.h' },
    @{ File = 'Depth.slang'; Entry = 'VsDepthFullscreen'; Stage = 'vertex';  Var = 'g_VsDepthFullscreen'; Header = 'GoldenShaders.h' },
    @{ File = 'Depth.slang'; Entry = 'PsDepthColor';      Stage = 'pixel';   Var = 'g_PsDepthColor';      Header = 'GoldenShaders.h' },
    @{ File = 'Blend.slang'; Entry = 'VsBlendColumns';    Stage = 'vertex';  Var = 'g_VsBlendColumns';    Header = 'GoldenShaders.h' },
    @{ File = 'Blend.slang'; Entry = 'VsBlendFullscreen'; Stage = 'vertex';  Var = 'g_VsBlendFullscreen'; Header = 'GoldenShaders.h' },
    @{ File = 'Blend.slang'; Entry = 'PsBlendColor';      Stage = 'pixel';   Var = 'g_PsBlendColor';      Header = 'GoldenShaders.h' },
    @{ File = 'Mrt.slang';   Entry = 'VsMrtFullscreen';   Stage = 'vertex';  Var = 'g_VsMrtFullscreen';   Header = 'GoldenShaders.h' },
    @{ File = 'Mrt.slang';   Entry = 'PsMrtRamps';        Stage = 'pixel';   Var = 'g_PsMrtRamps';        Header = 'GoldenShaders.h' },
    @{ File = 'Mrt.slang';   Entry = 'CsMrtAdd';          Stage = 'compute'; Var = 'g_CsMrtAdd';          Header = 'GoldenShaders.h' },
    # raster
    @{ File = 'Raster.slang'; Entry = 'VsRaster'; Stage = 'vertex'; Var = 'g_VsRaster'; Header = 'GoldenShaders.h' },
    @{ File = 'Raster.slang'; Entry = 'PsRaster'; Stage = 'pixel'; Var = 'g_PsRaster'; Header = 'GoldenShaders.h' },
    @{ File = 'Raster.slang'; Entry = 'VsRasterTriangle'; Stage = 'vertex'; Var = 'g_VsRasterTriangle'; Header = 'GoldenShaders.h' },
    @{ File = 'Raster.slang'; Entry = 'PsRasterTriangle'; Stage = 'pixel'; Var = 'g_PsRasterTriangle'; Header = 'GoldenShaders.h' },
    @{ File = 'RasterIndexed.slang'; Entry = 'VsRasterIndexed'; Stage = 'vertex'; Var = 'g_VsRasterIndexed'; Header = 'GoldenShaders.h' },
    @{ File = 'RasterIndexed.slang'; Entry = 'PsRasterIndexed'; Stage = 'pixel'; Var = 'g_PsRasterIndexed'; Header = 'GoldenShaders.h' },
    @{ File = 'RasterParams.slang'; Entry = 'VsRasterParams'; Stage = 'vertex'; Var = 'g_VsRasterParams'; Header = 'GoldenShaders.h' },
    @{ File = 'RasterParams.slang'; Entry = 'PsRasterParams'; Stage = 'pixel'; Var = 'g_PsRasterParams'; Header = 'GoldenShaders.h' },
    # raytracing
    @{ File = 'RayQueryGolden.slang'; Entry = 'CsRayGoldenTrace';      Stage = 'compute'; Var = 'g_CsRayGoldenTrace';      Header = 'GoldenShaders.h' },
    @{ File = 'RayQueryGolden.slang'; Entry = 'CsRayGoldenAttributes'; Stage = 'compute'; Var = 'g_CsRayGoldenAttributes'; Header = 'GoldenShaders.h' },
    @{ File = 'RayQueryGolden.slang'; Entry = 'CsRayGoldenOpacity';    Stage = 'compute'; Var = 'g_CsRayGoldenOpacity';    Header = 'GoldenShaders.h' },
    # sampling
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenSeedOps'; Stage = 'compute'; Var = 'g_CsSampleGoldenSeedOps'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenSeedArray'; Stage = 'compute'; Var = 'g_CsSampleGoldenSeedArray'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenSeed3D'; Stage = 'compute'; Var = 'g_CsSampleGoldenSeed3D'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGolden2D'; Stage = 'compute'; Var = 'g_CsSampleGolden2D'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGolden2DArray'; Stage = 'compute'; Var = 'g_CsSampleGolden2DArray'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGolden3D'; Stage = 'compute'; Var = 'g_CsSampleGolden3D'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenCube'; Stage = 'compute'; Var = 'g_CsSampleGoldenCube'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenGather'; Stage = 'compute'; Var = 'g_CsSampleGoldenGather'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'VsSampleGoldenDepthTriangle'; Stage = 'vertex'; Var = 'g_VsSampleGoldenDepthTriangle'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenDepth'; Stage = 'compute'; Var = 'g_CsSampleGoldenDepth'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenCmp'; Stage = 'compute'; Var = 'g_CsSampleGoldenCmp'; Header = 'GoldenShaders.h' },
    @{ File = 'SampleGolden.slang'; Entry = 'CsSampleGoldenLoadViews'; Stage = 'compute'; Var = 'g_CsSampleGoldenLoadViews'; Header = 'GoldenShaders.h' },
    # indirect_mesh
    @{ File = 'Indirect.slang'; Entry = 'CsIndirectProduceDraw';        Stage = 'compute';       Var = 'g_CsIndirectProduceDraw';        Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'CsIndirectProduceDrawIndexed'; Stage = 'compute';       Var = 'g_CsIndirectProduceDrawIndexed'; Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'CsIndirectProduceDrawMesh';    Stage = 'compute';       Var = 'g_CsIndirectProduceDrawMesh';    Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'CsIndirectProduceDispatch';    Stage = 'compute';       Var = 'g_CsIndirectProduceDispatch';    Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'VsIndirectColumn';             Stage = 'vertex';        Var = 'g_VsIndirectColumn';             Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'VsIndirectColumnIndexed';      Stage = 'vertex';        Var = 'g_VsIndirectColumnIndexed';      Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'PsIndirectColumn';             Stage = 'pixel';         Var = 'g_PsIndirectColumn';             Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'MsIndirectColumn';             Stage = 'mesh';          Var = 'g_MsIndirectColumn';             Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'AsIndirectColumn';             Stage = 'amplification'; Var = 'g_AsIndirectColumn';             Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'MsIndirectColumnPayload';      Stage = 'mesh';          Var = 'g_MsIndirectColumnPayload';      Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'PsIndirectColumnMesh';         Stage = 'pixel';         Var = 'g_PsIndirectColumnMesh';         Header = 'GoldenShaders.h' },
    @{ File = 'Indirect.slang'; Entry = 'CsIndirectColumn';             Stage = 'compute';       Var = 'g_CsIndirectColumn';             Header = 'GoldenShaders.h' },
    @{ File = 'MeshDraw.slang'; Entry = 'MsMeshDrawTwoTriangles';        Stage = 'mesh';          Var = 'g_MsMeshDrawTwoTriangles';        Header = 'GoldenShaders.h' },
    @{ File = 'MeshDraw.slang'; Entry = 'AsMeshDrawTwoTriangles';        Stage = 'amplification'; Var = 'g_AsMeshDrawTwoTriangles';        Header = 'GoldenShaders.h' },
    @{ File = 'MeshDraw.slang'; Entry = 'MsMeshDrawTwoTrianglesPayload'; Stage = 'mesh';          Var = 'g_MsMeshDrawTwoTrianglesPayload'; Header = 'GoldenShaders.h' },
    @{ File = 'MeshDraw.slang'; Entry = 'PsMeshDrawTriangle';            Stage = 'pixel';         Var = 'g_PsMeshDrawTriangle';            Header = 'GoldenShaders.h' },
    @{ File = 'Pipeline.slang'; Entry = 'VsPipelineHalf';          Stage = 'vertex';        Var = 'g_VsPipelineHalf';          Header = 'GoldenShaders.h' },
    @{ File = 'Pipeline.slang'; Entry = 'MsPipelineHalf';          Stage = 'mesh';          Var = 'g_MsPipelineHalf';          Header = 'GoldenShaders.h' },
    @{ File = 'Pipeline.slang'; Entry = 'AsPipelineHalf';          Stage = 'amplification'; Var = 'g_AsPipelineHalf';          Header = 'GoldenShaders.h' },
    @{ File = 'Pipeline.slang'; Entry = 'MsPipelineHalfPayload';   Stage = 'mesh';          Var = 'g_MsPipelineHalfPayload';   Header = 'GoldenShaders.h' },
    @{ File = 'Pipeline.slang'; Entry = 'PsPipelineTint';          Stage = 'pixel';         Var = 'g_PsPipelineTint';          Header = 'GoldenShaders.h' },
    @{ File = 'Pipeline.slang'; Entry = 'CsPipelineDepthToFloat4'; Stage = 'compute';       Var = 'g_CsPipelineDepthToFloat4'; Header = 'GoldenShaders.h' },
    # compute
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenTextureWrite'; Stage = 'compute'; Var = 'g_CsGoldenTextureWrite'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenTextureLoad'; Stage = 'compute'; Var = 'g_CsGoldenTextureLoad'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenWriteArray'; Stage = 'compute'; Var = 'g_CsGoldenWriteArray'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenWrite3D'; Stage = 'compute'; Var = 'g_CsGoldenWrite3D'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenLoadArray'; Stage = 'compute'; Var = 'g_CsGoldenLoadArray'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenLoad3D'; Stage = 'compute'; Var = 'g_CsGoldenLoad3D'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenWriteHdr'; Stage = 'compute'; Var = 'g_CsGoldenWriteHdr'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGolden.slang'; Entry = 'CsGoldenMultiDispatchTexture'; Stage = 'compute'; Var = 'g_CsGoldenMultiDispatchTexture'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenAtomics'; Stage = 'compute'; Var = 'g_CsGoldenAtomics'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenMultiDispatchBuffer'; Stage = 'compute'; Var = 'g_CsGoldenMultiDispatchBuffer'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenSharedMemory'; Stage = 'compute'; Var = 'g_CsGoldenSharedMemory'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenByteAddressWrite'; Stage = 'compute'; Var = 'g_CsGoldenByteAddressWrite'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenByteAddressReadback'; Stage = 'compute'; Var = 'g_CsGoldenByteAddressReadback'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenConstantBuffer'; Stage = 'compute'; Var = 'g_CsGoldenConstantBuffer'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenTextureFromBuffer'; Stage = 'compute'; Var = 'g_CsGoldenTextureFromBuffer'; Header = 'GoldenShaders.h' },
    @{ File = 'ComputeGoldenBuffer.slang'; Entry = 'CsGoldenBufferFromTexture'; Stage = 'compute'; Var = 'g_CsGoldenBufferFromTexture'; Header = 'GoldenShaders.h' },
    # copy_pass
    @{ File = 'PassActions.slang'; Entry = 'VsPassAction';      Stage = 'vertex';  Var = 'g_VsPassAction';      Header = 'GoldenShaders.h' },
    @{ File = 'PassActions.slang'; Entry = 'PsPassAction';      Stage = 'pixel';   Var = 'g_PsPassAction';      Header = 'GoldenShaders.h' },
    @{ File = 'Aliasing.slang';    Entry = 'CsAliasPattern';    Stage = 'compute'; Var = 'g_CsAliasPattern';    Header = 'GoldenShaders.h' },
    @{ File = 'Aliasing.slang';    Entry = 'CsAliasAccumulate'; Stage = 'compute'; Var = 'g_CsAliasAccumulate'; Header = 'GoldenShaders.h' },
    @{ File = 'Aliasing.slang';    Entry = 'CsAliasLongWrite';  Stage = 'compute'; Var = 'g_CsAliasLongWrite';  Header = 'GoldenShaders.h' },
    # start_instance
    @{ File = 'StartInstance.slang'; Entry = 'CsStartInstanceProduceDraw'; Stage = 'compute'; Var = 'g_CsStartInstanceProduceDraw'; Header = 'GoldenShaders.h' },
    @{ File = 'StartInstance.slang'; Entry = 'CsStartInstanceProduceDrawIndexed'; Stage = 'compute'; Var = 'g_CsStartInstanceProduceDrawIndexed'; Header = 'GoldenShaders.h' },
    @{ File = 'StartInstance.slang'; Entry = 'VsStartInstanceColumn'; Stage = 'vertex'; Var = 'g_VsStartInstanceColumn'; Header = 'GoldenShaders.h'; Profile = 'sm_6_8' },
    @{ File = 'StartInstance.slang'; Entry = 'VsStartInstanceColumnIndexed'; Stage = 'vertex'; Var = 'g_VsStartInstanceColumnIndexed'; Header = 'GoldenShaders.h'; Profile = 'sm_6_8' },
    @{ File = 'StartInstance.slang'; Entry = 'PsStartInstanceColumn'; Stage = 'pixel'; Var = 'g_PsStartInstanceColumn'; Header = 'GoldenShaders.h' }
)

$tmp = Join-Path $genDir '_tmp.dxil'
$headers = [ordered]@{}
foreach ($e in $entries)
{
    $headerName = if ($e.ContainsKey('Header')) { $e.Header } else { 'TestShaders.h' }
    if (-not $headers.Contains($headerName))
    {
        $headers[$headerName] = New-Object System.Text.StringBuilder
        [void]$headers[$headerName].Append("// このファイルはCompileShaders.ps1によって自動生成されています。手で編集しないでください。`r`n#pragma once`r`n#include <cstdint>`r`n`r`nnamespace zen::test::shaders`r`n{`r`n")
    }
    $sb = $headers[$headerName]

    $inputPath = Join-Path $shaderDir $e.File
    # Profile 省略時は機能フロアの sm_6_6。それ以上を要るエントリだけ Profile で指定する。
    $profile = if ($e.ContainsKey('Profile')) { $e.Profile } else { 'sm_6_6' }
    & $slangc $inputPath -profile $profile -target dxil -entry $e.Entry -stage $e.Stage -dxc-path $dxcDir -o $tmp | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "slangc failed: $($e.File):$($e.Entry)" }

    $bytes = [System.IO.File]::ReadAllBytes($tmp)
    [void]$sb.Append("`tinline constexpr uint8_t $($e.Var)[] = {`r`n")
    for ($i = 0; $i -lt $bytes.Length; $i += 16)
    {
        $slice = $bytes[$i..([Math]::Min($i + 15, $bytes.Length - 1))]
        [void]$sb.Append("`t`t" + (($slice | ForEach-Object { "0x{0:x2}" -f $_ }) -join ', ') + ",`r`n")
    }
    [void]$sb.Append("`t};`r`n`r`n")
    Write-Host "compiled: $($e.File):$($e.Entry) -> $($bytes.Length) bytes"
}

$utf8NoBom = New-Object System.Text.UTF8Encoding $false
foreach ($headerName in $headers.Keys)
{
    [void]$headers[$headerName].Append("}`r`n")
    $outPath = Join-Path $genDir $headerName
    [System.IO.File]::WriteAllText($outPath, $headers[$headerName].ToString(), $utf8NoBom)
    Write-Host "generated: $outPath"
}
Remove-Item $tmp -ErrorAction SilentlyContinue

# Work Graph(SM 6.8 のノードシェーダ)は Slang に組み込みが無いので、HLSL を dxc で直接コンパイルして別ヘッダへ埋め込む。
# (ファイル, プロファイル, エントリ(lib は無し), 追加引数, 変数名)
$dxc = Join-Path $dxcDir 'dxc.exe'
if (-not (Test-Path -LiteralPath $dxc)) { throw "dxc.exe が見つかりません: $dxcDir" }
$dxcEntries = @(
    @{ File = 'WorkGraph.hlsl'; Profile = 'lib_6_8'; Entry = '';       Args = @('-D', 'ZEN_WORK_GRAPH_LIB'); Var = 'g_WorkGraphLib' },
    @{ File = 'WorkGraph.hlsl'; Profile = 'cs_6_6';  Entry = 'CsFlat'; Args = @();                            Var = 'g_CsWorkGraphFlat' }
)
$sb = New-Object System.Text.StringBuilder
[void]$sb.Append("// このファイルはCompileShaders.ps1によって自動生成されています。手で編集しないでください。`r`n#pragma once`r`n#include <cstdint>`r`n`r`nnamespace zen::test::shaders`r`n{`r`n")
foreach ($e in $dxcEntries)
{
    $inputPath = Join-Path $shaderDir $e.File
    $dxcArgs = @('-T', $e.Profile, '-O3', '-Fo', $tmp) + $e.Args
    if ($e.Entry -ne '') { $dxcArgs += @('-E', $e.Entry) }
    & $dxc @dxcArgs $inputPath | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "dxc failed: $($e.File):$($e.Profile)" }
    $bytes = [System.IO.File]::ReadAllBytes($tmp)
    [void]$sb.Append("`tinline constexpr uint8_t $($e.Var)[] = {`r`n")
    for ($i = 0; $i -lt $bytes.Length; $i += 16)
    {
        $slice = $bytes[$i..([Math]::Min($i + 15, $bytes.Length - 1))]
        [void]$sb.Append("`t`t" + (($slice | ForEach-Object { "0x{0:x2}" -f $_ }) -join ', ') + ",`r`n")
    }
    [void]$sb.Append("`t};`r`n`r`n")
    Write-Host "compiled(dxc): $($e.File):$($e.Profile) -> $($bytes.Length) bytes"
}
[void]$sb.Append("}`r`n")
$outPath = Join-Path $genDir 'WorkGraphShaders.h'
[System.IO.File]::WriteAllText($outPath, $sb.ToString(), $utf8NoBom)
Write-Host "generated: $outPath"
Remove-Item $tmp -ErrorAction SilentlyContinue
