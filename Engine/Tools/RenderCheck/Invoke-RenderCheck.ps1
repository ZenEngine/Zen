# RenderCheck ランナー(真実 = Docs/Design/RenderCheck.md)。
# シナリオ(Scenarios/*.json)ごとに Zen-Entry を無人起動して撮影し、撮影どうしを比べる。
# 結果は Saved/RenderCheck/<日時>/<シナリオ>/(画像・ログ・差分画像・report.json)。
#
# 使い方(リポジトリのどこからでも):
#   Engine\Tools\RenderCheck\Invoke-RenderCheck.ps1                   # 全シナリオ(Debug)
#   Engine\Tools\RenderCheck\Invoke-RenderCheck.ps1 -Filter streaming # 名前の部分一致
#   Verify.ps1 -RenderChecks                                          # ビルド・テストの後に回す
# 結果はシナリオごとの {Test, Result, Seconds} をパイプラインへ出す(Verify.ps1 の結果表に載る)。
# 終了コード: 0 = 全シナリオ PASS、1 = 失敗・無効あり。

param(
	[ValidateSet('Debug', 'Profile', 'Retail')]
	[string]$Config = 'Debug',
	[string]$Filter = '',
	[int]$CaptureTimeoutSec = 300,
	[string]$OutDir = '',
	# 検証用: Scenarios/ の代わりに指定したシナリオファイルを回す(わざと壊したシナリオで検出力を確かめる等)。
	[string[]]$ScenarioPath = @()
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$bin = Join-Path $root "Engine\binaries\win64\$($Config.ToLower())"
$entryExe = Join-Path $bin 'Zen-Entry.exe'
if (-not (Test-Path $entryExe)) { Write-Host "[RenderCheck] Zen-Entry.exe がありません: $entryExe" -ForegroundColor Red; exit 1 }
if ($OutDir -eq '') { $OutDir = Join-Path $root ('Saved\RenderCheck\' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
# 絶対パスにしておく(子の Zen-Entry は作業ディレクトリが違うので、相対のままだとダンプ先などが別の場所を指す)。
$OutDir = (New-Item -ItemType Directory -Force $OutDir).FullName

Add-Type -Path (Join-Path $PSScriptRoot 'ImageCompare.cs') -ReferencedAssemblies System.Drawing

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$knownCheckTypes = @('exact', 'differs', 'similar', 'palette')

function ConvertTo-StringArray($value)
{
	if ($null -eq $value) { return @() }
	return @($value | ForEach-Object { [string]$_ })
}

function Get-OrDefault($value, $default) { if ($null -ne $value) { return $value } else { return $default } }

# 起動前の検証: 版・必須項目・撮影名の参照・検査型。未知・参照切れは黙って無視せず止める。
function Test-Scenario($scenario)
{
	$errors = New-Object System.Collections.Generic.List[string]
	# version 2 = 撮影ごとの level / knownGaps とシナリオの resolution(RenderCheck.md §4)。古い形式に新しいキーがあれば拒否する
	# (version 1 のつもりで書いた新キーが黙って無視されない)。
	if ($scenario.version -ne 1 -and $scenario.version -ne 2) { $errors.Add("version は 1 か 2 であること(現在: $($scenario.version))") }
	foreach ($field in 'name', 'project', 'level', 'frame', 'captures', 'checks')
	{
		if ($null -eq $scenario.$field) { $errors.Add("必須項目がありません: $field") }
	}
	$captureNames = if ($scenario.captures) { @($scenario.captures.PSObject.Properties | ForEach-Object { $_.Name }) } else { @() }
	foreach ($captureName in $captureNames)
	{
		$capture = $scenario.captures.$captureName
		foreach ($key in 'level', 'knownGaps', 'cookedDir')
		{
			if ($null -ne $capture.$key -and $scenario.version -lt 2) { $errors.Add("撮影 $captureName の $key は version 2 のキー") }
		}
		if ($null -ne $capture.cookedDir -and -not (Test-Path (Join-Path $root ([string]$capture.cookedDir))))
		{
			$errors.Add("撮影 $captureName の cookedDir が見つからない: $($capture.cookedDir)")
		}
		# 撮影が実際に使うレベル(撮影の level、省略ならシナリオの level)を起動前に検証する。
		$level = Get-CaptureLevel $scenario $capture
		if ([string]::IsNullOrWhiteSpace($level) -or $level -notmatch '^/') { $errors.Add("撮影 $captureName の level が不正: '$level'") }
		elseif (-not (Test-LevelSource $scenario $level)) { $errors.Add("撮影 $captureName の level が見つからない: $level") }
	}
	if ($null -ne $scenario.resolution)
	{
		if ($scenario.version -lt 2) { $errors.Add('resolution は version 2 のキー') }
		elseif (@($scenario.resolution).Count -ne 2) { $errors.Add('resolution は [幅, 高さ]') }
	}
	# 空の撮影・検査は「何も確かめずに PASS」になるので拒否する。
	if ($captureNames.Count -eq 0) { $errors.Add('captures が空') }
	if (@($scenario.checks).Count -eq 0) { $errors.Add('checks が空') }
	# 許可する警告: 空・不正な正規表現は全警告に一致しうるので拒否する(理由も必須)。
	foreach ($rule in @($scenario.allowedWarnings) | Where-Object { $null -ne $_ })
	{
		if ([string]::IsNullOrWhiteSpace($rule.pattern)) { $errors.Add('allowedWarnings の pattern が空'); continue }
		if ([string]::IsNullOrWhiteSpace($rule.reason)) { $errors.Add("allowedWarnings の reason が空: $($rule.pattern)") }
		try { [void][regex]::new([string]$rule.pattern) } catch { $errors.Add("allowedWarnings の pattern が正規表現として不正: $($rule.pattern)") }
	}
	# CVar は "名前=値"(値は空でない・空白を含まない)だけ。コンソールは空白で区切るので値に空白は入らない。
	# 空白があると --cvars の引数がそこで切れて後ろの CVar が黙って落ちる。照会や形式違いは Entry でも警告になるが、起動前に弾く。
	$allCvars = @(ConvertTo-StringArray $scenario.cvars)
	foreach ($captureName in $captureNames) { $allCvars += @(ConvertTo-StringArray $scenario.captures.$captureName.cvars) }
	foreach ($cvar in $allCvars) { if ($cvar -notmatch '^[^=,"\s]+=[^,"\s]+$') { $errors.Add("CVar の形式が違う(名前=値。空白不可): '$cvar'") } }
	foreach ($check in @($scenario.checks))
	{
		if ($knownCheckTypes -notcontains $check.type) { $errors.Add("未知の検査: $($check.type)"); continue }
		$refs = if ($check.type -eq 'palette') { @($check.image) } else { @($check.a, $check.b) }
		foreach ($ref in $refs)
		{
			if ($captureNames -notcontains $ref) { $errors.Add("検査 $($check.type) が存在しない撮影を参照: $ref") }
		}
		switch ($check.type)
		{
			'differs' { if ($null -eq $check.minChangedRatio) { $errors.Add('differs には minChangedRatio が要る') } }
			'similar' { if ($null -eq $check.maxChangedRatio) { $errors.Add('similar には maxChangedRatio が要る') } }
			'palette'
			{
				if ($null -eq $check.classes -or $null -eq $check.limits) { $errors.Add('palette には classes と limits が要る') }
				foreach ($name in @(ConvertTo-StringArray $check.denominatorClasses))
				{
					if ($null -eq $check.classes.$name) { $errors.Add("palette の denominatorClasses に未定義の分類: $name") }
				}
			}
		}
	}
	return $errors
}

# レベルのソース(<project>/Assets 以下の .znasset)があるか。/Game = <project>/Assets(Sandbox の規約)。
function Test-LevelSource($scenario, [string]$level)
{
	if ($level -notmatch '^/Game/(.+)$') { return $false }
	$relative = $Matches[1] -replace '/', '\'
	if (-not $relative.EndsWith('.znasset')) { $relative += '.znasset' }
	return Test-Path (Join-Path (Join-Path (Join-Path $root $scenario.project) 'Assets') $relative)
}

# 撮影のレベル(撮影の level が優先。省略 = シナリオの level)。repeat も同じ解決結果を使う。
function Get-CaptureLevel($scenario, $capture) { if ($null -ne $capture.level) { return [string]$capture.level } else { return [string]$scenario.level } }

# ログの検査: エラーは必ず失敗。警告は scenario.allowedWarnings(pattern + reason)に一致したものだけ許す。
function Test-CaptureLog([string[]]$paths, $allowedWarnings, $allowedHits)
{
	$problems = New-Object System.Collections.Generic.List[string]
	foreach ($path in $paths)
	{
		if (-not (Test-Path $path)) { continue }
		foreach ($line in [System.IO.File]::ReadAllLines($path, $utf8NoBom))
		{
			if ($line -match '\]\[(Error|Fatal)\]') { $problems.Add("ログにエラー: $line"); continue }
			if ($line -match '\]\[Warning\]')
			{
				$allowed = $null
				foreach ($rule in @($allowedWarnings)) { if ($line -match $rule.pattern) { $allowed = $rule; break } }
				if ($allowed) { $allowedHits[$allowed.pattern] = [int](Get-OrDefault $allowedHits[$allowed.pattern] 0) + 1 }
				else { $problems.Add("ログに許可していない警告: $line") }
			}
		}
	}
	return $problems
}

# 1 回の撮影。成功したら画像のパスを返し、失敗は例外(理由付き)。
function Invoke-Capture($scenario, [string]$captureName, $capture, [string]$suffix, [string]$scenarioDir, $allowedHits)
{
	$projectDir = Join-Path $root $scenario.project
	$shotsDir = Join-Path $projectDir 'Saved\ScreenShots'
	$shotName = "rendercheck_$($scenario.name)_$captureName$suffix"
	$shotPath = Join-Path $shotsDir "$shotName.png"
	if (Test-Path $shotPath) { Remove-Item -LiteralPath $shotPath -Force } # 古い画像を誤って使わない

	# 撮影寸法は必ず r.SetRes で渡す(シナリオの resolution、無ければ窓の既定 1280x720)。ユーザー設定(Settings.toml の [Display])より強いので、
	# 開発者の表示設定で撮影寸法が変わらない。先頭に置く = シナリオ側で r.SetRes を書いたらそちらが勝つ(後勝ち)。
	$resolution = if ($null -ne $scenario.resolution) { @($scenario.resolution) } else { @(1280, 720) }
	# 撮影側の CVar・コンソール行は共通分の後ろ(同じ CVar なら撮影側が勝つ)。
	$cvars = @("r.SetRes=$([int]$resolution[0])x$([int]$resolution[1])") + @(ConvertTo-StringArray $scenario.cvars) + @(ConvertTo-StringArray $capture.cvars)
	$setup = @(ConvertTo-StringArray $scenario.setup) + @(ConvertTo-StringArray $capture.setup)
	foreach ($cvar in $cvars) { if ($cvar -match '[,"]') { throw "CVar に ',' か '`"' は使えません(--cvars の区切り): $cvar" } }
	foreach ($line in $setup) { if ($line -match '[;"]') { throw "コンソール行に ';' か '`"' は使えません(--exec-at の区切り): $line" } }

	# --screenshot-frame は「このフレーム以降」。読み込み・ストリーミングが settleFrames 続けて静かになってから撮り、
	# maxWaitFrames で落ち着かなければ Entry がエラーを出して撮らずに終える。--exit-frame はその上限。
	$frame = [int]$scenario.frame
	$settle = [int](Get-OrDefault $scenario.settleFrames 30)
	$maxWait = [int](Get-OrDefault $scenario.maxWaitFrames 1800)
	$arguments = "--unattended --noeditorlink --project=`"$projectDir`" --level=$(Get-CaptureLevel $scenario $capture)" +
		" --cvars=`"$($cvars -join ',')`"" +
		$(if ($setup.Count -gt 0) { " --exec-at=`"1:$($setup -join ';')`"" } else { '' }) +
		" --screenshot-frame=$frame --screenshot-settle-frames=$settle --screenshot-max-wait=$maxWait" +
		" --screenshot-name=$shotName --exit-frame=$($frame + $maxWait + 60)" +
		$(if ($scenario.gpuValidation -eq $true) { ' --gpuvalidation' } else { '' }) + # D3D12 の ERROR は無人実行で Check 失敗 = 撮影失敗
		# 撮影ごとの cooked の置き場(リポジトリ相対。cook の変種どうしを比べる = MeshletCookQuality.md §81.1)。無ければプロジェクトの既定。
		$(if ($null -ne $capture.cookedDir) { " --cooked-dir=`"$(Join-Path $root ([string]$capture.cookedDir))`"" } else { '' })
	$timeoutSec = [int](Get-OrDefault $scenario.captureTimeoutSec $CaptureTimeoutSec) # GPU-based validation は遅い
	$log = Join-Path $scenarioDir "$captureName$suffix.log"
	# 未処理例外のミニダンプ先(Core の無人実行ハンドラが起動引数から読む。環境変数では渡さない = AGENTS.md §7)。
	$crashDir = Join-Path $scenarioDir "$captureName$suffix.crash"
	$arguments += " `"--crash-dump-dir=$crashDir`""
	[System.IO.File]::WriteAllText("$log.args", $arguments, $utf8NoBom)

	$proc = Start-Process -FilePath $entryExe -ArgumentList $arguments -WorkingDirectory $bin -NoNewWindow -PassThru `
		-RedirectStandardOutput $log -RedirectStandardError "$log.err"
	$null = $proc.Handle # 先にハンドルを掴まないと終了後の ExitCode が取れない(Start-Process の既知の罠)
	if (-not $proc.WaitForExit($timeoutSec * 1000))
	{
		Start-Process -FilePath taskkill.exe -ArgumentList "/T /F /PID $($proc.Id)" -NoNewWindow -Wait | Out-Null
		throw "撮影 $captureName$suffix がタイムアウト(${timeoutSec}s)。ログ: $log"
	}
	if ($proc.ExitCode -lt 0 -or $proc.ExitCode -gt 0xFFFF)
	{
		$dump = Get-ChildItem -LiteralPath $crashDir -Filter '*.dmp' -ErrorAction SilentlyContinue | Select-Object -First 1
		throw ('撮影 {0}{1} の Zen-Entry がクラッシュ(0x{2:X8})。スタック: {3}.err{4}' -f $captureName, $suffix, $proc.ExitCode, $log,
			$(if ($dump) { " ミニダンプ: $($dump.FullName)" } else { '' }))
	}
	$logProblems = Test-CaptureLog @($log, "$log.err") $scenario.allowedWarnings $allowedHits
	if ($logProblems.Count -gt 0) { throw ("撮影 $captureName$suffix のログ: " + ($logProblems -join ' | ')) }
	if ($proc.ExitCode -ne 0) { throw "撮影 $captureName$suffix の Zen-Entry が終了コード $($proc.ExitCode)。ログ: $log" }
	if (-not (Test-Path $shotPath)) { throw "撮影 $captureName$suffix のスクリーンショットがありません($shotPath)。ログ: $log" }
	$dest = Join-Path $scenarioDir "$captureName$suffix.png"
	Move-Item -LiteralPath $shotPath -Destination $dest -Force
	# 実際に撮ったフレーム(待ち合わせで --screenshot-frame より後ろになる)を報告に残す。
	$shotLine = Select-String -Path "$log.err" -Pattern '\[screenshot\] フレーム (\d+) で撮影' -Encoding UTF8 | Select-Object -Last 1
	$script:lastCaptureFrame = if ($shotLine) { [int]$shotLine.Matches[0].Groups[1].Value } else { $null }
	return $dest
}

function Write-Report($report, [string]$scenarioDir)
{
	[System.IO.File]::WriteAllText((Join-Path $scenarioDir 'report.json'), ($report | ConvertTo-Json -Depth 8), $utf8NoBom)
}

function Invoke-Scenario([string]$path)
{
	$scenario = Get-Content $path -Encoding UTF8 -Raw | ConvertFrom-Json
	$timer = [System.Diagnostics.Stopwatch]::StartNew()
	$scenarioName = Get-OrDefault $scenario.name ([System.IO.Path]::GetFileNameWithoutExtension($path))
	$scenarioDir = Join-Path $OutDir $scenarioName
	New-Item -ItemType Directory -Force $scenarioDir | Out-Null
	$problems = New-Object System.Collections.Generic.List[string]
	$allowedHits = @{}
	$report = [ordered]@{ scenario = $scenarioName; captures = [ordered]@{}; checks = @() }
	Write-Host "[RenderCheck] $scenarioName" -ForegroundColor Cyan

	foreach ($message in (Test-Scenario $scenario)) { $problems.Add("シナリオ: $message") }
	# アセットが無い環境は SKIP ではなく失敗(黙って緑にしない)。
	$projectDir = Join-Path $root $scenario.project
	if ($problems.Count -eq 0 -and -not (Test-Path $projectDir)) { $problems.Add("プロジェクトがありません: $projectDir") }

	$images = @{}
	if ($problems.Count -eq 0)
	{
		try
		{
			foreach ($property in $scenario.captures.PSObject.Properties)
			{
				$name = $property.Name
				$capture = $property.Value
				Write-Host "  撮影: $name"
				$images[$name] = [ZenRenderCheck.ImageCompare]::Load((Invoke-Capture $scenario $name $capture '' $scenarioDir $allowedHits))
				$captureReport = [ordered]@{ frame = $script:lastCaptureFrame; level = (Get-CaptureLevel $scenario $capture) }
				if ($null -ne $capture.knownGaps) { $captureReport.knownGaps = @(ConvertTo-StringArray $capture.knownGaps) } # 合否には使わない
				# 撮影寸法: カメラの構図を計算した前提(resolution)と違えば失敗。
				if ($null -ne $scenario.resolution)
				{
					$expected = @($scenario.resolution)
					if ($images[$name].Width -ne [int]$expected[0] -or $images[$name].Height -ne [int]$expected[1])
					{
						$problems.Add(("撮影 {0} の寸法 {1}x{2} がシナリオの resolution {3}x{4} と違う" -f $name, $images[$name].Width, $images[$name].Height, $expected[0], $expected[1]))
					}
				}
				if (-not $capture.nonBlackExempt)
				{
					$ratio = [ZenRenderCheck.ImageCompare]::NonBlackRatio($images[$name], 16)
					$captureReport.nonBlackRatio = $ratio
					$minimum = [double](Get-OrDefault $scenario.minNonBlackRatio 0.2)
					if ($ratio -lt $minimum)
					{
						$problems.Add(("撮影 {0} がほぼ真っ黒(暗くない画素 {1:P2} < {2:P0})。レベル・カメラ・露出を確認" -f $name, $ratio, $minimum))
					}
				}
				# 決定性: 同じ設定で 2 回目を撮って完全一致を確かめる(既定で全撮影。repeat: false で省く)。
				# 一致しなければ、その実行の比較はすべて無効(比較の失敗を機能のせいにしない)。
				$repeat = [bool](Get-OrDefault $capture.repeat (Get-OrDefault $scenario.repeatAll $true))
				if ($repeat)
				{
					$again = [ZenRenderCheck.ImageCompare]::Load((Invoke-Capture $scenario $name $capture '_repeat' $scenarioDir $allowedHits))
					$determinism = [ZenRenderCheck.ImageCompare]::Compare($images[$name], $again, 0)
					$captureReport.repeatIdentical = $determinism.Identical
					if (-not $determinism.Identical)
					{
						[ZenRenderCheck.ImageCompare]::WriteDiffImage($images[$name], $again, (Join-Path $scenarioDir "diff_${name}_repeat.png"))
						$report.captures[$name] = $captureReport
						$report.invalid = "決定性が壊れている($name を 2 回撮って {0:P3} が不一致)" -f $determinism.ChangedRatio
						Write-Report $report $scenarioDir
						Write-Host "  無効: $($report.invalid)" -ForegroundColor Red
						return [pscustomobject]@{ Test = "RenderCheck.$scenarioName"; Result = "INVALID: $($report.invalid)"; Seconds = [math]::Round($timer.Elapsed.TotalSeconds, 1) }
					}
				}
				$report.captures[$name] = $captureReport
			}
		}
		catch { $problems.Add($_.Exception.Message) }
	}

	if ($problems.Count -eq 0)
	{
		foreach ($check in $scenario.checks)
		{
			$checkReport = [ordered]@{ type = $check.type; why = $check.why }
			$passed = $true
			if ($check.type -eq 'palette')
			{
				$checkReport.image = $check.image
				$classes = New-Object 'System.Collections.Generic.Dictionary[string,int[][]]'
				foreach ($property in $check.classes.PSObject.Properties)
				{
					$colors = @($property.Value | ForEach-Object { ,([int[]]@($_[0], $_[1], $_[2])) })
					$classes[$property.Name] = [int[][]]$colors
				}
				$ratios = [ZenRenderCheck.ImageCompare]::Classify($images[$check.image], $classes, [int](Get-OrDefault $check.tolerance 0))
				# 分母: denominatorClasses(判定対象の画素)の合計。対象外・未分類が増えても不足率が薄まらない。
				$denominatorNames = @(ConvertTo-StringArray $check.denominatorClasses)
				$denominator = 1.0
				if ($denominatorNames.Count -gt 0)
				{
					$denominator = 0.0
					foreach ($name in $denominatorNames) { $denominator += $ratios[$name] }
					$checkReport.coverage = [math]::Round($denominator, 6)
					if ($null -ne $check.minCoverage -and $denominator -lt [double]$check.minCoverage) { $passed = $false }
				}
				$checkReport.ratios = [ordered]@{}
				foreach ($key in $ratios.Keys) { $checkReport.ratios[$key] = [math]::Round($ratios[$key], 6) }
				$checkReport.relative = [ordered]@{}
				foreach ($limit in $check.limits.PSObject.Properties)
				{
					if (-not $ratios.ContainsKey($limit.Name)) { throw "palette の上下限に未定義の分類: $($limit.Name)" }
					# 分母付きの分類は判定対象に対する割合で見る(other は常に画像全体に対する割合)。
					$ratio = if ($limit.Name -ne 'other' -and $denominator -gt 0) { $ratios[$limit.Name] / $denominator } else { $ratios[$limit.Name] }
					$checkReport.relative[$limit.Name] = [math]::Round($ratio, 6)
					if ($null -ne $limit.Value.maxRatio -and $ratio -gt [double]$limit.Value.maxRatio) { $passed = $false }
					if ($null -ne $limit.Value.minRatio -and $ratio -lt [double]$limit.Value.minRatio) { $passed = $false }
				}
				$summary = "palette($($check.image)): 対象 {0:P2} / " -f $denominator +
					(($checkReport.relative.Keys | ForEach-Object { "{0} {1:P3}" -f $_, $checkReport.relative[$_] }) -join ' / ')
			}
			else
			{
				$checkReport.a = $check.a
				$checkReport.b = $check.b
				$c = [ZenRenderCheck.ImageCompare]::Compare($images[$check.a], $images[$check.b], [int](Get-OrDefault $check.threshold 0))
				$checkReport.changedRatio = $c.ChangedRatio
				$checkReport.maxDiff = $c.MaxDiff
				$checkReport.psnr = if ([double]::IsInfinity($c.Psnr)) { 'inf' } else { [math]::Round($c.Psnr, 2) }
				switch ($check.type)
				{
					'exact' { $passed = $c.SameSize -and $c.Identical }
					'differs' { $passed = $c.SameSize -and $c.ChangedRatio -ge [double]$check.minChangedRatio } # 寸法違いは条件の不成立
					'similar'
					{
						$passed = $c.SameSize -and $c.ChangedRatio -le [double]$check.maxChangedRatio
						if ($null -ne $check.minPsnr -and -not [double]::IsInfinity($c.Psnr)) { $passed = $passed -and $c.Psnr -ge [double]$check.minPsnr }
					}
				}
				if (-not $passed -and $check.type -ne 'differs')
				{
					[ZenRenderCheck.ImageCompare]::WriteDiffImage($images[$check.a], $images[$check.b], (Join-Path $scenarioDir "diff_$($check.a)_$($check.b).png"))
				}
				$summary = "{0}({1}, {2}): 変化 {3:P3} 最大差 {4} PSNR {5}" -f $check.type, $check.a, $check.b, $c.ChangedRatio, $c.MaxDiff, $checkReport.psnr
			}
			$checkReport.passed = $passed
			$report.checks += $checkReport
			Write-Host ("  {0} {1}" -f $(if ($passed) { 'PASS' } else { 'FAIL' }), $summary) -ForegroundColor $(if ($passed) { 'Green' } else { 'Red' })
			if (-not $passed) { $problems.Add($summary) }
		}
	}

	# 許可した警告は理由と回数を報告に残す(既知の問題が消えたら許可リストから外す)。
	$report.allowedWarnings = @(@($scenario.allowedWarnings) | Where-Object { $_ } | ForEach-Object {
			[ordered]@{ pattern = $_.pattern; reason = $_.reason; hits = [int](Get-OrDefault $allowedHits[$_.pattern] 0) } })
	foreach ($rule in $report.allowedWarnings) { if ($rule.hits -gt 0) { Write-Host "  既知の警告(許可): $($rule.reason) ×$($rule.hits)" -ForegroundColor Yellow } }
	$report.problems = @($problems)
	Write-Report $report $scenarioDir
	foreach ($problem in $problems) { Write-Host "  問題: $problem" -ForegroundColor Red }
	return [pscustomobject]@{
		Test    = "RenderCheck.$scenarioName"
		Result  = if ($problems.Count -eq 0) { 'PASS' } else { 'FAIL' }
		Seconds = [math]::Round($timer.Elapsed.TotalSeconds, 1)
	}
}

$scenarioFiles = if ($ScenarioPath.Count -gt 0) { @($ScenarioPath | ForEach-Object { Get-Item $_ }) }
	else { @(Get-ChildItem (Join-Path $PSScriptRoot 'Scenarios') -Filter '*.json' | Where-Object { $Filter -eq '' -or $_.BaseName -like "*$Filter*" }) }
if ($scenarioFiles.Count -eq 0) { Write-Host "[RenderCheck] シナリオがありません(Filter='$Filter')" -ForegroundColor Red; exit 1 }

$allPassed = $true
foreach ($file in $scenarioFiles)
{
	$result = try { Invoke-Scenario $file.FullName }
	catch { [pscustomobject]@{ Test = "RenderCheck.$($file.BaseName)"; Result = "FAIL: $($_.Exception.Message)"; Seconds = 0 } }
	if ($result.Result -ne 'PASS') { $allPassed = $false }
	$result
}
Write-Host "[RenderCheck] 出力: $OutDir"
exit $(if ($allPassed) { 0 } else { 1 })
