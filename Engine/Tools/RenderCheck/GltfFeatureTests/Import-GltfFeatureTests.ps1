# glTF Feature Tests の正解用ステージを Sandbox に作り、RenderCheck のシナリオを生成する(真実 = Docs/Design/GltfFeatureTests.md)。
#
#   1. zen.exe(ZenEditor.CLI)をビルド
#   2. モデルごとに `zen level import-scene <gltf> /Game/GltfFeatureTests --replace [--root-scale S]`(取り込み + レベル + 検証)
#   3. `zen cook <level> --runtime --closure`(Zen-Entry が読む cooked。解決できない参照があれば失敗)
#   4. glTF の AABB からカメラを計算し、Scenarios/gltf-feature-tests.json を書く(既知の差は取り込み結果から)
#
# Sandbox はリポジトリ管理外なので、レベルではなくこのスクリプトとシナリオがリポジトリの真実。
# サンプルの置き場所は環境ごとに違うので、引数か環境変数 ZEN_GLTF_SAMPLES(glTF-Sample-Models の 2.0 フォルダ)で渡す。
#
# 使い方: Engine\Tools\RenderCheck\GltfFeatureTests\Import-GltfFeatureTests.ps1 [-SamplesRoot <2.0 フォルダ>] [-Models A,B] [-SkipImport]

param(
	[string]$SamplesRoot = $env:ZEN_GLTF_SAMPLES,
	[string[]]$Models = @(),
	[switch]$SkipImport
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path
$projectFile = Join-Path $root 'Samples\Sandbox\Sandbox.znproj'
$scenarioPath = Join-Path $PSScriptRoot '..\Scenarios\gltf-feature-tests.json'
$folder = '/Game/GltfFeatureTests'
$resolution = @(1280, 720)
$fovDegrees = 60.0
# 正面からでは判定できないモデルの斜めカメラ(方位角・仰角[度])。OrientationTest = 3 面(+X/+Y/+Z)が見える右上手前から。
$cameraOrbits = @{ 'OrientationTest' = @(35.0, 30.0); 'MultiUVTest' = @(35.0, 30.0) }

# 対象(GltfFeatureTests.md §1)。除外 = 物理透過・薄膜干渉が見た目の主役のもの / 廃止ワークフロー。
$allModels = @(
	'AlphaBlendModeTest', 'BoomBoxWithAxes', 'MetalRoughSpheres', 'MetalRoughSpheresNoTextures', 'MultiUVTest',
	'NegativeScaleTest', 'NormalTangentTest', 'NormalTangentMirrorTest', 'OrientationTest', 'TextureCoordinateTest',
	'TextureLinearInterpolationTest', 'TextureSettingsTest', 'VertexColorTest', 'ClearCoatTest', 'EmissiveStrengthTest',
	'EnvironmentTest', 'TextureTransformTest', 'UnlitTest',
	# 実アセット(複数機能の組み合わせ。2026-10-02 追加)
	'ABeautifulGame', 'GlamVelvetSofa', 'LightsPunctualLamp', 'MaterialsVariantsShoe', 'SheenCloth', 'ToyCar')

if ([string]::IsNullOrWhiteSpace($SamplesRoot) -or -not (Test-Path $SamplesRoot))
{
	throw "glTF サンプルの 2.0 フォルダがありません(-SamplesRoot か環境変数 ZEN_GLTF_SAMPLES): '$SamplesRoot'"
}
if (-not (Test-Path $projectFile)) { throw "Sandbox プロジェクトがありません: $projectFile" }
$selected = if ($Models.Count -gt 0) { $Models } else { $allModels }
foreach ($model in $selected) { if ($allModels -notcontains $model) { throw "対象外のモデル: $model(GltfFeatureTests.md §1)" } }

# ===== glTF の AABB(既定シーンのノード階層を合成したワールド行列で、各 POSITION accessor の AABB の 8 隅を変換) =====

function New-Identity { return [double[]]@(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) } # column-major m[c*4+r]

function Multiply-Matrix([double[]]$a, [double[]]$b)
{
	$m = New-Object double[] 16
	for ($c = 0; $c -lt 4; ++$c) { for ($r = 0; $r -lt 4; ++$r)
	{
		$sum = 0.0
		for ($k = 0; $k -lt 4; ++$k) { $sum += $a[$k * 4 + $r] * $b[$c * 4 + $k] }
		$m[$c * 4 + $r] = $sum
	} }
	return $m
}

function Get-NodeMatrix($node)
{
	if ($null -ne $node.matrix) { return [double[]]@($node.matrix) }
	$t = if ($node.translation) { @($node.translation) } else { @(0, 0, 0) }
	$q = if ($node.rotation) { @($node.rotation) } else { @(0, 0, 0, 1) }
	$s = if ($node.scale) { @($node.scale) } else { @(1, 1, 1) }
	$x, $y, $z, $w = [double]$q[0], [double]$q[1], [double]$q[2], [double]$q[3]
	# M = T * R * S(column-major)。PowerShell はカンマが乗算より強く結び付くので、要素ごとに括弧で包む。
	return [double[]]@(
		((1 - 2 * ($y * $y + $z * $z)) * $s[0]), ((2 * ($x * $y + $z * $w)) * $s[0]), ((2 * ($x * $z - $y * $w)) * $s[0]), 0,
		((2 * ($x * $y - $z * $w)) * $s[1]), ((1 - 2 * ($x * $x + $z * $z)) * $s[1]), ((2 * ($y * $z + $x * $w)) * $s[1]), 0,
		((2 * ($x * $z + $y * $w)) * $s[2]), ((2 * ($y * $z - $x * $w)) * $s[2]), ((1 - 2 * ($x * $x + $y * $y)) * $s[2]), 0,
		([double]$t[0]), ([double]$t[1]), ([double]$t[2]), 1)
}

function Get-GltfBounds([string]$path)
{
	$gltf = Get-Content $path -Raw -Encoding UTF8 | ConvertFrom-Json
	$min = [double[]]@([double]::MaxValue, [double]::MaxValue, [double]::MaxValue)
	$max = [double[]]@(-[double]::MaxValue, -[double]::MaxValue, -[double]::MaxValue)
	$visit = $null
	$visit = {
		param([int]$index, [double[]]$parent)
		$node = $gltf.nodes[$index]
		$world = Multiply-Matrix $parent (Get-NodeMatrix $node)
		if ($null -ne $node.mesh)
		{
			foreach ($primitive in $gltf.meshes[$node.mesh].primitives)
			{
				$accessor = $gltf.accessors[$primitive.attributes.POSITION]
				foreach ($cx in $accessor.min[0], $accessor.max[0]) { foreach ($cy in $accessor.min[1], $accessor.max[1]) { foreach ($cz in $accessor.min[2], $accessor.max[2])
				{
					for ($r = 0; $r -lt 3; ++$r)
					{
						$v = $world[$r] * $cx + $world[4 + $r] * $cy + $world[8 + $r] * $cz + $world[12 + $r]
						if ($v -lt $min[$r]) { $min[$r] = $v }
						if ($v -gt $max[$r]) { $max[$r] = $v }
					}
				} } }
			}
		}
		foreach ($child in @($node.children)) { if ($null -ne $child) { & $visit $child $world } }
	}
	$sceneIndex = if ($null -ne $gltf.scene) { [int]$gltf.scene } else { 0 }
	foreach ($rootNode in $gltf.scenes[$sceneIndex].nodes) { & $visit $rootNode (New-Identity) }
	return @{ Min = $min; Max = $max }
}

# 正面(+Z 側から −Z 向き・Y 上・FOV 固定)で全体が収まるカメラ。距離 = 縦横の半幅が収まる大きい方 × 1.15 + 手前側の奥行き。
function Get-Camera($bounds, [double]$scale, [string]$model)
{
	$center = 0..2 | ForEach-Object { ($bounds.Min[$_] + $bounds.Max[$_]) * 0.5 * $scale }
	$half = 0..2 | ForEach-Object { ($bounds.Max[$_] - $bounds.Min[$_]) * 0.5 * $scale }
	$tanHalf = [math]::Tan($fovDegrees * 0.5 * [math]::PI / 180.0)
	$aspect = $resolution[0] / $resolution[1]
	if ($cameraOrbits.ContainsKey($model))
	{
		# 斜め: 外接球が縦の画角に収まる距離で、中心を向く(camera.set の yaw = 方位角・pitch = -仰角。向き = RotY(yaw)·RotX(pitch)·(0,0,-1))。
		$azimuth = $cameraOrbits[$model][0] * [math]::PI / 180.0
		$elevation = $cameraOrbits[$model][1] * [math]::PI / 180.0
		$radius = [math]::Sqrt($half[0] * $half[0] + $half[1] * $half[1] + $half[2] * $half[2])
		$orbit = $radius / [math]::Sin($fovDegrees * 0.5 * [math]::PI / 180.0) * 1.05
		$x = $center[0] + $orbit * [math]::Sin($azimuth) * [math]::Cos($elevation)
		$y = $center[1] + $orbit * [math]::Sin($elevation)
		$z = $center[2] + $orbit * [math]::Cos($azimuth) * [math]::Cos($elevation)
		return ('camera.set {0:0.####} {1:0.####} {2:0.####} {3} {4} {5}' -f $x, $y, $z, $cameraOrbits[$model][0], (-$cameraOrbits[$model][1]), $fovDegrees)
	}
	$distance = [math]::Max($half[1] / $tanHalf, $half[0] / ($tanHalf * $aspect)) * 1.15
	$z = $center[2] + $half[2] + $distance
	return ('camera.set {0:0.####} {1:0.####} {2:0.####} 0 0 {3}' -f $center[0], $center[1], $z, $fovDegrees)
}

# ===== zen.exe =====
$cliProject = Join-Path $root 'Engine\Sources\Editor\ZenEditor.CLI\ZenEditor.CLI.csproj'
$zen = Join-Path $root 'Engine\Sources\Editor\ZenEditor.CLI\bin\Debug\net10.0\zen.exe'
if (-not $SkipImport)
{
	Write-Host '[gltf] zen.exe をビルド'
	& dotnet build $cliProject -c Debug -v q -nologo | Out-Null
	if ($LASTEXITCODE -ne 0) { throw "ZenEditor.CLI のビルドに失敗(dotnet build $cliProject)" }
}
if (-not (Test-Path $zen)) { throw "zen.exe がありません: $zen" }

# ===== 取り込み・cook・カメラ =====
$entries = [ordered]@{}
foreach ($model in $selected)
{
	$gltfPath = Join-Path $SamplesRoot "$model\glTF\$model.gltf"
	if (-not (Test-Path $gltfPath)) { throw "glTF がありません: $gltfPath" }
	$bounds = Get-GltfBounds $gltfPath
	$extent = (0..2 | ForEach-Object { $bounds.Max[$_] - $bounds.Min[$_] } | Measure-Object -Maximum).Maximum
	# 極小モデル(BoomBox 2.6 cm・MetalRoughSpheresNoTextures 6 mm)はニア面に掛かり、cook の溶接・量子化でも潰れるので、
	# 取り込みの単位変換(cook の前の幾何)で最大辺 2 m 前後へ拡大する。
	$scale = if ($extent -lt 0.5) { [math]::Round(2.0 / $extent, 3) } else { 1.0 }
	$level = "$folder/PL_$model"
	$knownGaps = @()
	if (-not $SkipImport)
	{
		Write-Host "[gltf] $model 取り込み(meters-per-unit $scale)"
		$importArgs = @('--project', $projectFile, '--json', 'level', 'import-scene', $gltfPath, $folder, '--replace')
		if ($scale -ne 1.0) { $importArgs += @('--meters-per-unit', $scale.ToString([System.Globalization.CultureInfo]::InvariantCulture)) }
		$json = (& $zen @importArgs) -join "`n"
		$result = $json | ConvertFrom-Json
		if (-not $result.ok) { throw "$model の取り込みに失敗: $($result.error.message)" }
		$knownGaps = @($result.result.knownGaps)

		Write-Host "[gltf] $model cook"
		$cookOutput = & $zen --project $projectFile cook "$level.znasset" --runtime --closure 2>&1
		if ($LASTEXITCODE -ne 0) { throw "$model の cook に失敗:`n$($cookOutput -join "`n")" }
		$unresolved = @($cookOutput | Where-Object { "$_" -match 'unresolved import' })
		if ($unresolved.Count -gt 0) { throw "$model の cook に解決できない参照: $($unresolved -join ' | ')" }
	}
	elseif (Test-Path $scenarioPath)
	{
		$previous = Get-Content $scenarioPath -Raw -Encoding UTF8 | ConvertFrom-Json
		if ($previous.captures.$model.knownGaps) { $knownGaps = @($previous.captures.$model.knownGaps) }
	}
	$entries[$model] = @{ Level = $level; Camera = (Get-Camera $bounds $scale $model); KnownGaps = $knownGaps }
}

# ===== シナリオ(version 2)=====
$captures = [ordered]@{}
$checks = New-Object System.Collections.Generic.List[object]
foreach ($model in $entries.Keys)
{
	$entry = $entries[$model]
	$captures[$model] = [ordered]@{ level = $entry.Level; setup = @($entry.Camera); knownGaps = @($entry.KnownGaps) }
	$captures["${model}_legacy"] = [ordered]@{ level = $entry.Level; cvars = @('r.VisBuffer=0'); setup = @($entry.Camera); repeat = $false }
	# クラスタ表示(ビューモード 15)は背景が一定色(DebugMphBackground)= 空だけの撮影 1 枚と比べた変化率がモデルの画面占有率になる。
	$captures["${model}_clusters"] = [ordered]@{ level = $entry.Level; setup = @($entry.Camera, 'viewport.viewmode 15'); repeat = $false; nonBlackExempt = $true }
	$checks.Add([ordered]@{ type = 'similar'; a = $model; b = "${model}_legacy"; threshold = 24; maxChangedRatio = 0.12; minPsnr = 22
		why = 'メッシュレット経路が何かを描き落としていない(レガシー描画と比べる)' })
	$checks.Add([ordered]@{ type = 'differs'; a = "${model}_clusters"; b = 'empty_clusters'; threshold = 8; minChangedRatio = 0.05
		why = 'モデルが画面を占めている(クラスタ表示の背景は一定色 = 変化率が占有率。空のステージなら落ちる。GltfFeatureTests.md §6.3)' })
}
$firstLevel = $entries[@($entries.Keys)[0]].Level
$captures['empty_clusters'] = [ordered]@{ level = $firstLevel; setup = @('camera.set 0 1000 0 0 89 60', 'viewport.viewmode 15'); repeat = $false; nonBlackExempt = $true }

$scenario = [ordered]@{
	version = 2
	name = 'gltf-feature-tests'
	description = 'glTF 2.0 Feature Tests の正解用ステージ(Docs/Design/GltfFeatureTests.md)。Import-GltfFeatureTests.ps1 が生成する(手で編集しない)'
	project = 'Samples/Sandbox'
	level = $firstLevel
	resolution = $resolution
	frame = 120
	settleFrames = 30
	maxWaitFrames = 1800
	cvars = @('app.FixedDeltaSeconds=0.0166667', 'stats.FPS=0', 'r.AA=0', 'r.AutoExposure=0', 'r.AutoExposure.Compensation=2', 'r.VolumetricClouds=0',
		'r.VolumetricFog=0', 'r.SSR=0', 'r.VisBuffer.Occlusion=0', 'viz.Mode=0')
	setup = @('viewport.icons 0', 'viewport.viewaxes 0', 'viewport.grid 0')
	captures = $captures
	checks = $checks
}
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Resolve-Path (Split-Path $scenarioPath)).Path + '\gltf-feature-tests.json', ($scenario | ConvertTo-Json -Depth 8), $utf8NoBom)
Write-Host "[gltf] シナリオ: $scenarioPath($($entries.Count) モデル)"
