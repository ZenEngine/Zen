# Zen ローカル一発検証: プロジェクト再生成 → ソリューションビルド → 全テスト実行。
# CI(.github/workflows/Windows.yml)と同じゲートをローカルで回す入口。
#
# 使い方:
#   .\Verify.ps1                      # Debug で全部(再生成 + ビルド + 全テスト)
#   .\Verify.ps1 -Config Profile      # 構成指定
#   .\Verify.ps1 -Filter Renderer     # テスト exe 名の部分一致で絞る(Zen-RendererTests のみ等)
#   .\Verify.ps1 -SkipBuild           # ビルド済み前提でテストだけ
#   .\Verify.ps1 -SkipTests           # ビルドまで
#   .\Verify.ps1 -TestTimeoutSec 300  # テスト exe ごとのタイムアウト(既定 900 秒)
#   .\Verify.ps1 -SkipBuild -SelfTest # 無人実行の自己検証(death test + ハング監視の検証)だけ
#   .\Verify.ps1 -AllowGpuSkip        # GPU の無い環境: デバイスが作れない GPU テストを SKIP のままにする
#   .\Verify.ps1 -SkipBuild -SkipTests -RenderChecks  # 実アセットで撮影して比べる(Docs/Design/RenderCheck.md。検証機のみ)
#   .\Verify.ps1 -PresubmitBase origin/main  # 規約チェックの差分の基準(既定 HEAD = 今の作業の変更だけ)
#   .\Verify.ps1 -SkipPresubmit       # 規約チェック(Docs/Design/Presubmit.md)を飛ばす
#
# 各テストの出力・タイムアウト時のスタック/ダンプは Saved\Verify\<日時>\ に残す(自動ループの証拠)。
#
# 注意: GPU 系テスト(Rhi/RenderCore/Renderer)は実 GPU が必要。cooked シーン系テストは
# CWD 依存で相対パスを引くため、各テストは必ず binaries ディレクトリを CWD にして実行する。

param(
	[ValidateSet('Debug', 'Profile', 'Retail', 'Asan')]
	[string]$Config = 'Debug',
	[string]$Filter = '',
	[switch]$SkipRegen,
	[switch]$SkipBuild,
	[switch]$SkipTests,
	# テスト exe 1 個あたりの上限(秒)。超えたらスタック+ダンプを残してプロセスツリーごと落とし TIMEOUT 扱い。
	[int]$TestTimeoutSec = 900,
	# 無人実行の自己検証だけを走らせる(通常テストの代わり)。窓・クラッシュ・ハングで止まらず証拠が残るか。
	[switch]$SelfTest,
	# GPU の無い環境で回すときだけ付ける。既定はテスト exe へ --require-gpu を渡し「RHI デバイスが作れない」を失敗にする
	# (GPU テストはデバイス生成失敗で SKIP するので、配置やドライバが壊れても黙って緑になるのを防ぐ)。
	[switch]$AllowGpuSkip,
	# 実アセットの経路で撮影して比べる RenderCheck(Engine/Tools/RenderCheck)も回す。cooked の無い環境では失敗になる。
	[switch]$RenderChecks,
	[string]$RenderCheckFilter = '',
	# 規約の機械チェック(presubmit)を飛ばす。既定は毎回、ビルドより前に走る(数秒)。
	[switch]$SkipPresubmit,
	# presubmit の差分の基準。既定 HEAD = 未コミットの変更(+未追跡の新規ファイル)だけを見る。
	[string]$PresubmitBase = 'HEAD'
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$runDir = Join-Path $root ("Saved\Verify\" + (Get-Date -Format 'yyyyMMdd-HHmmss'))

function Fail([string]$message)
{
	Write-Host "`n[Verify] FAILED: $message" -ForegroundColor Red
	exit 1
}

# ---- 0) Presubmit(規約の機械チェック。差分の追加行だけ = Docs/Design/Presubmit.md。構造の上限 = Docs/Design/CodeMetrics.md)----
# ビルドより前・ビルドに依存しない(ビルドが壊れていても、エディタ起動中の LNK1104 でも回る)。
# 先に自分たちのテスト(差分の取得・clang-tidy ランナー・presubmit)を回し、壊れた検査で緑にしない。
if (-not $SkipPresubmit)
{
	$uv = "$root\Engine\Thirdparty\uv\uv.exe"
	if (-not (Test-Path $uv)) { Fail "uv が見つかりません: $uv(Setup.bat を実行してください)" }
	New-Item -ItemType Directory -Force $runDir | Out-Null
	$presubmitSteps = @(
		@{ Name = 'Presubmit.ZenDiffTests'; Script = 'Engine\Tools\Python\test_zen_diff.py'; Arguments = '' },
		@{ Name = 'Presubmit.ClangTidyDiffTests'; Script = 'Engine\Tools\ClangTidy\test_clang_tidy_diff.py'; Arguments = '' },
		@{ Name = 'Presubmit.SelfTests'; Script = 'Engine\Tools\Presubmit\test_presubmit.py'; Arguments = '' },
		@{ Name = 'Presubmit'; Script = 'Engine\Tools\Presubmit\presubmit.py'; Arguments = "--base `"$PresubmitBase`"" }
	)
	foreach ($step in $presubmitSteps)
	{
		Write-Host "[Verify] $($step.Name)..." -ForegroundColor Cyan
		# 出力は UTF-8 のファイルへ落としてから読む(PS 5.1 は native の stdout を CP932 として読み、stderr を ErrorRecord 化するため)。
		$log = Join-Path $runDir "$($step.Name).log"
		cmd /d /s /c "`"`"$uv`" run --script `"$root\$($step.Script)`" $($step.Arguments) > `"$log`" 2>&1`""
		$code = $LASTEXITCODE
		if (Test-Path $log) { Get-Content $log -Encoding UTF8 | Out-Host }
		if ($code -ne 0) { Fail "$($step.Name)(終了コード $code。ログ: $log)" }
	}

	# 構造の上限(ファイルの行数・関数の長さ・#include の数・グローバル変数。Docs/Design/CodeMetrics.md)。
	# 差分ではなく全ファイルを測り、上限超過のうち baseline に無いもの・baseline より増えたものを落とす。
	# エンジンのビルドとは別の小さな C# プロジェクト(依存なし)なので、エンジンのビルドが壊れていても回る。
	$dotnet = Get-Command dotnet -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
	if (-not $dotnet) { Fail 'dotnet が見つかりません(.NET SDK が要ります。構造の上限チェック = Engine\Tools\ZenCodeMetrics)' }
	$metricsDir = "$root\Engine\Tools\ZenCodeMetrics"
	$metricsDll = "$metricsDir\bin\Release\net10.0\zen-codemetrics.dll"
	$metricsSteps = @(
		@{ Name = 'CodeMetrics.Build'; Arguments = "build `"$metricsDir\ZenCodeMetrics.csproj`" -c Release -nologo -v q" },
		@{ Name = 'CodeMetrics.SelfTests'; Arguments = "`"$metricsDll`" selftest" },
		@{ Name = 'CodeMetrics'; Arguments = "`"$metricsDll`" check --root `"$root`" --config `"$metricsDir\metrics.json`"" }
	)
	foreach ($step in $metricsSteps)
	{
		Write-Host "[Verify] $($step.Name)..." -ForegroundColor Cyan
		$log = Join-Path $runDir "$($step.Name).log"
		# dotnet の場所は空白を含む(Program Files)ので、cmd の引用符に頼らず Start-Process でファイルへ落とす。
		$process = Start-Process -FilePath $dotnet -ArgumentList $step.Arguments -NoNewWindow -Wait -PassThru `
			-RedirectStandardOutput $log -RedirectStandardError "$log.err"
		$code = $process.ExitCode
		foreach ($file in @($log, "$log.err")) { if (Test-Path $file) { Get-Content $file -Encoding UTF8 | Out-Host } }
		if ($code -ne 0) { Fail "$($step.Name)(終了コード $code。ログ: $log)" }
	}
}

# ---- 1) プロジェクト再生成(数秒。新規/移動ソースの拾い漏れを防ぐため既定で毎回)----
if (-not $SkipRegen)
{
	Write-Host '[Verify] Sharpmake 再生成...' -ForegroundColor Cyan
	& "$root\Engine\binaries\tools\Sharpmake.Application.exe" "/sources('Engine/Zen.Main.sharpmake.cs')" | Out-Null
	if ($LASTEXITCODE -ne 0) { Fail 'Sharpmake 再生成' }
}

# ---- 2) ビルド ----
if (-not $SkipBuild)
{
	$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
	$msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe | Select-Object -First 1
	if (-not $msbuild) { Fail 'MSBuild が見つかりません' }

	Write-Host "[Verify] ビルド ($Config x64)..." -ForegroundColor Cyan
	& $msbuild "$root\Engine\Zen_Win64_DirectX12.sln" /t:Build /m /v:m /nologo `
		/p:Configuration=$Config /p:Platform=x64
	if ($LASTEXITCODE -ne 0) { Fail "ビルド ($Config)" }
}

# ---- 2b) リフレクションスキーマ再生成(エディタの Add Component / ドロップ配置が読む schema.json)----
# 手動成果物のまま放置すると、新コンポーネント(例: TerrainComponent)がエディタ側スキーマに無くて
# 「スキーマに ... がありません」で配置に失敗する。エンジンと各サンプルプロジェクトの分を毎回上書きする。
if (-not $SkipBuild)
{
	$entry = "$root\Engine\binaries\win64\$($Config.ToLower())\Zen-Entry.exe"
	if (Test-Path $entry)
	{
		$schemaTargets = @("$root\Engine\Intermediate\Reflection\schema.json")
		foreach ($proj in Get-ChildItem "$root\Samples\*\*.znproj" -ErrorAction SilentlyContinue)
		{
			$schemaTargets += Join-Path $proj.DirectoryName 'Intermediate\Reflection\schema.json'
		}
		foreach ($schema in $schemaTargets)
		{
			New-Item -ItemType Directory -Force (Split-Path $schema) | Out-Null
			Write-Host "[Verify] SchemaDump -> $schema" -ForegroundColor Cyan
			cmd /c "`"$entry`" --unattended --run=SchemaDump --out=`"$schema`" 2>&1" | Out-Null
			if ($LASTEXITCODE -ne 0) { Fail "SchemaDump ($schema)" }
		}
	}
}

# ---- 3) テスト実行(CWD = binaries。cooked シーン系の相対パス解決に必須)----
# テスト exe 1 本を監視付きで走らせる。時間切れならスタック+ミニダンプを残してプロセスツリーごと落とす。
function Invoke-ZenTest([System.IO.FileInfo]$exe, [string]$name, [string]$arguments, [int]$timeoutSec)
{
	Write-Host "[Verify] $name..." -ForegroundColor Cyan
	$t = [System.Diagnostics.Stopwatch]::StartNew()
	$log = Join-Path $runDir "$name.log"
	# 未処理例外のミニダンプ先(Core の無人実行ハンドラが起動引数から読む。WindowsCrashHandler.cpp)。exe ごとに分け、
	# 落ちたときだけ結果に載せる(death test の子が意図的に落ちて書くダンプは PASS なら無視)。
	# 起動時の指定は環境変数ではなく引数で渡す(AGENTS.md §7)。GoogleTest は知らない引数を無視し、death test の子へも引き継ぐ。
	$crashDir = Join-Path $runDir "$name.crash"
	$arguments += " `"--crash-dump-dir=$crashDir`""
	# rhi::CreateDevice が見る(DeviceD3D12.cpp)。-AllowGpuSkip のときは渡さない。
	if (-not $AllowGpuSkip) { $arguments += ' --require-gpu' }
	# cmd 経由で stderr を同じファイルへ時系列どおりマージする(PS5.1 は native の stderr を
	# ErrorRecord 化し、意図的な [Check] 出力のテストでも止まってしまうため直接は受けない)。
	$proc = Start-Process -FilePath $env:ComSpec -NoNewWindow -PassThru `
		-ArgumentList "/d /s /c `"`"$($exe.FullName)`" $arguments > `"$log`" 2>&1`""
	$null = $proc.Handle # 先にハンドルを掴まないと終了後の ExitCode が取れない(Start-Process の既知の罠)
	$timedOut = -not $proc.WaitForExit($timeoutSec * 1000)
	$hangReport = $null
	if ($timedOut)
	{
		$child = Get-CimInstance Win32_Process -Filter "ParentProcessId=$($proc.Id)" |
			Where-Object { $_.Name -eq $exe.Name } | Select-Object -First 1
		if ($child -and $cdb)
		{
			# 非侵襲アタッチ(-pvr)でスタックとダンプを取る。対象は凍結中なので安全に読める。
			# (native の stderr を PS で受けると Stop で例外になるので Start-Process でファイルへ直接出す。
			#  スタックを先に取るのでダンプが失敗しても証拠は残る。ダンプ先は空白なしのパス前提)
			#  /ma(全メモリ)は GPU テストで数 GB になるので、スタック・ハンドル・参照先メモリだけのミニダンプにする。
			$dump = Join-Path $runDir "$name.dmp"
			$hangReport = Join-Path $runDir "$name.hang.txt"
			Start-Process -FilePath $cdb -NoNewWindow -Wait -RedirectStandardOutput $hangReport `
				-ArgumentList "-p $($child.ProcessId) -pvr -y `"$binDir`" -c `"~*kc 40; .dump /mhit $dump; qd`""
		}
		Start-Process -FilePath taskkill.exe -ArgumentList "/T /F /PID $($proc.Id)" -NoNewWindow -Wait `
			-RedirectStandardOutput (Join-Path $runDir "$name.taskkill.txt")
		$proc.WaitForExit()
		if ($child) { Wait-Process -Id $child.ProcessId -Timeout 60 -ErrorAction SilentlyContinue }
	}
	$code = if ($timedOut) { $null } else { $proc.ExitCode }

	$skipped = 0
	if (Test-Path $log)
	{
		$lines = Get-Content $log -Encoding UTF8
		$lines | Out-Host
		# gtest の要約「[  SKIPPED ] N tests.」。PASS でも SKIP が多ければ表で目に入るようにする。
		$skipLine = $lines | Select-String -Pattern '^\[  SKIPPED \] (\d+) tests?\.' | Select-Object -Last 1
		if ($skipLine) { $skipped = [int]$skipLine.Matches[0].Groups[1].Value }
	}
	$result = if ($timedOut) { "TIMEOUT(${timeoutSec}s)" }
		elseif ($code -eq 0 -and $skipped -gt 0) { "PASS(skip $skipped)" }
		elseif ($code -eq 0) { 'PASS' }
		elseif ($code -lt 0 -or $code -gt 0xFFFF) { 'CRASH(0x{0:X8})' -f $code }
		else { "FAIL($code)" }
	if ($timedOut) { Write-Host "[Verify] ${name}: タイムアウト。スタック/ダンプ: $runDir" -ForegroundColor Red }
	$crashDumps = @(Get-ChildItem -LiteralPath $crashDir -Filter '*.dmp' -ErrorAction SilentlyContinue)
	if ($result -like 'CRASH*' -and $crashDumps.Count -gt 0)
	{
		Write-Host "[Verify] ${name}: クラッシュ。ミニダンプ: $($crashDumps[0].FullName)(スタックは $log)" -ForegroundColor Red
	}
	[pscustomobject]@{
		Test       = $name
		Result     = $result
		Seconds    = [math]::Round($t.Elapsed.TotalSeconds, 1)
		HangReport = $hangReport
	}
}

$results = @()
if (-not $SkipTests -or $SelfTest)
{
	$binDir = "$root\Engine\binaries\win64\$($Config.ToLower())"
	New-Item -ItemType Directory -Force $runDir | Out-Null

	# エラーモードは子プロセスへ継承される。テスト exe の main より前(DLL 不在など)の OS の窓もここで止める
	# (main 以降は各 exe の EnableUnattendedMode が同じ設定をする)。
	# SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX
	Add-Type -Namespace ZenVerify -Name Native -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetErrorMode(uint mode);'
	[void][ZenVerify.Native]::SetErrorMode(0x8003)

	# 呼び出し元のセッションに残さないよう、終わったら元の値へ戻す(下の finally)。
	$previousPath = $env:PATH

	# ASan 構成のテスト exe は ASan ランタイム DLL を要求する。場所は vswhere で引く
	# (Visual Studio のエディション・インストール先を決め打ちしない)。PATH も終わったら戻す。
	if ($Config -eq 'Asan')
	{
		$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
		$asanDll = & $vswhere -latest -products * -find 'VC\Tools\MSVC\**\bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll' |
			Select-Object -First 1
		if (-not $asanDll) { Fail 'ASan ランタイム DLL(clang_rt.asan_dynamic-x86_64.dll)が見つかりません(vswhere)' }
		$env:PATH = (Split-Path $asanDll) + ';' + $env:PATH
	}

	# ハング時の証拠取り(全スレッドのスタック + ミニダンプ)。cdb は PATH、無ければ Windows Kits のインストール先
	# (レジストリの KitsRoot10。場所を決め打ちしない)から探す。無ければ証拠無しで落とすだけ。
	$cdb = Get-Command cdb -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
	if (-not $cdb)
	{
		$kitsRoot = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -ErrorAction SilentlyContinue).KitsRoot10
		if ($kitsRoot)
		{
			$cdb = Get-ChildItem (Join-Path $kitsRoot 'Debuggers\x64\cdb.exe') -ErrorAction SilentlyContinue |
				Select-Object -First 1 -ExpandProperty FullName
		}
	}
	if (-not $cdb) { Write-Host '[Verify] cdb が見つかりません: ハング時のスタック/ダンプは取れません(Windows SDK の Debugging Tools)' -ForegroundColor Yellow }

	Push-Location $binDir
	try
	{
		if ($SelfTest)
		{
			# 無人実行の自己検証。① 窓/abort/クラッシュ系は CoreTests の death test(子プロセス)で、
			# ② ハング系はこの監視自身を、わざとハングするテストに短いタイムアウトで当てて確かめる。
			$coreTests = Get-Item "$binDir\Zen-CoreTests.exe" -ErrorAction SilentlyContinue
			if (-not $coreTests) { Fail "Zen-CoreTests.exe が見つかりません: $binDir" }

			$results += Invoke-ZenTest $coreTests 'SelfTest.DeathTests' '--gtest_filter=UnattendedDeathTest.*' $TestTimeoutSec

			$hang = Invoke-ZenTest $coreTests 'SelfTest.HangWatchdog' `
				'--gtest_filter=UnattendedProbe.DISABLED_HangsForever --gtest_also_run_disabled_tests' 15
			$problems = @()
			if ($hang.Result -notlike 'TIMEOUT*') { $problems += "TIMEOUT にならない($($hang.Result))" }
			if ($cdb)
			{
				if (-not $hang.HangReport -or -not (Select-String -Path $hang.HangReport -Pattern 'DISABLED_HangsForever' -Quiet))
				{
					$problems += 'スタックにハング中のテスト名が無い'
				}
			}
			if (Get-Process -Name $coreTests.BaseName -ErrorAction SilentlyContinue) { $problems += 'プロセスが残っている' }
			$results += [pscustomobject]@{
				Test       = $hang.Test
				Result     = if ($problems.Count -eq 0) { 'PASS' } else { 'FAIL: ' + ($problems -join ' / ') }
				Seconds    = $hang.Seconds
				HangReport = $hang.HangReport
			}
		}
		else
		{
			$testExes = Get-ChildItem "$binDir\Zen-*Tests.exe" -ErrorAction SilentlyContinue
			if ($Filter -ne '') { $testExes = $testExes | Where-Object { $_.BaseName -like "*$Filter*" } }
			if (-not $testExes) { Fail "テスト exe が見つかりません: $binDir (Filter='$Filter')" }
			foreach ($exe in $testExes)
			{
				$results += Invoke-ZenTest $exe $exe.BaseName '--gtest_brief=1' $TestTimeoutSec
			}
		}
	}
	finally
	{
		Pop-Location
		$env:PATH = $previousPath
	}
}

# ---- 3b) RenderCheck(実アセットで撮影して比べる。-RenderChecks のときだけ)----
if ($RenderChecks)
{
	if ($Config -eq 'Asan') { Fail 'RenderCheck は Asan 構成に対応していません(Debug / Profile / Retail)' }
	Write-Host '[Verify] RenderCheck...' -ForegroundColor Cyan
	$renderCheckResults = @(& "$root\Engine\Tools\RenderCheck\Invoke-RenderCheck.ps1" -Config $Config -Filter $RenderCheckFilter |
		Where-Object { $_ -is [pscustomobject] })
	if ($renderCheckResults.Count -eq 0) { Fail 'RenderCheck の結果がありません' }
	$results += $renderCheckResults
}

# ---- 4) 集計 ----
Write-Host ''
if ($results.Count -gt 0) { $results | Format-Table Test, Result, Seconds -AutoSize | Out-Host }
$failed = @($results | Where-Object { $_.Result -notlike 'PASS*' })
Write-Host ("[Verify] 合計 {0:n1} 分" -f $sw.Elapsed.TotalMinutes)
if ($failed.Count -gt 0)
{
	Fail ("テスト失敗: " + (($failed | ForEach-Object { $_.Test }) -join ', '))
}
Write-Host '[Verify] OK' -ForegroundColor Green
exit 0
