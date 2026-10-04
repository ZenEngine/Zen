param([string]$OutDir = $PSScriptRoot)
# Terrain baseline capture. Precondition: the editor is running with PL_TerrainBaseline open
# (zen editor start --allow-eval, then open /Game/AnalyticTest/PL_TerrainBaseline.znasset).
# Candidate captures for a FLIP comparison must pass -OutDir <dir> so the baselines are not overwritten,
# then run: python flip_compare.py <dir>
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path  # repository root
$Z = Join-Path $Root "Engine\Sources\Editor\ZenEditor.CLI\bin\Debug\net10.0\zen.exe"
$P = Join-Path $Root "Samples\Sandbox\Sandbox.znproj"
if (-not (Test-Path -LiteralPath $Z)) { throw "zen.exe not found (build ZenEditor.CLI first): $Z" }
$out = $OutDir
Set-Location $Root
New-Item -ItemType Directory -Force $out | Out-Null
Remove-Item "$out\probe.png" -ErrorAction SilentlyContinue

function Con($line) {
    $r = & $Z console exec $line --project $P 2>&1
    if ($LASTEXITCODE -ne 0) { throw "console exec failed ($LASTEXITCODE): $line`n$($r -join "`n")" }
}

# r.AutoExposure 0 = manual exposure (TonemapSettings default). Histogram auto exposure adapts over time and made
# Lit captures depend on the previous camera/scene state (pre-A2 baseline cam1 differed by ~4.6% uniformly, sky included).
foreach ($c in @("r.VisBuffer 1", "r.TAA 1", "r.DOF 0", "r.MotionBlur 0", "r.Bloom 1", "r.AutoExposure 0", "viewport.grid 0", "viewport.icons 0")) { Con $c }
Start-Sleep -Seconds 2

$cameras = @(
    @("cam1_far_oblique", "128 160 420 0 -25 60"),
    @("cam2_high_corner", "-54.59 193.32 127.48 -79.01 -41.91 60"),
    @("cam3_near_low", "128 40 330 0 -12 60"),
    @("cam4_top_down", "128 420 128 0 -89 60"),
    @("cam5_morph_band", "128 90 180 0 -30 60")
)
$modes = @(@(0, "lit"), @(3, "normal"), @(6, "wire"))

foreach ($cam in $cameras) {
    Con ("camera.set " + $cam[1])
    foreach ($m in $modes) {
        Con ("viewport.viewmode " + $m[0])
        Start-Sleep -Seconds 3
        $file = "$out\" + $cam[0] + "_" + $m[1] + ".png"
        $r = & $Z viewport screenshot --out $file --project $P 2>&1
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $file)) { throw "screenshot failed ($LASTEXITCODE): $file`n$($r -join "`n")" }
        Write-Output ("" + $cam[0] + "_" + $m[1] + ": " + ($r | Select-Object -First 1))
    }
}
Con "viewport.viewmode 0"
Con "viewport.grid 1"
Con "viewport.icons 1"
Con "r.AutoExposure 1"
Get-ChildItem $out -Filter *.png | Select-Object Name, Length
