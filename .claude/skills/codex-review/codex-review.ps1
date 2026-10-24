# Runs Codex CLI as a read-only reviewer. Each review "topic" keeps one Codex session so that follow-up rounds
# (Claude's answers to the findings, then a re-review) continue with the earlier context.
# ASCII only on purpose: Windows PowerShell 5.1 reads BOM-less scripts as ANSI (CP932), which breaks
# non-ASCII literals. Japanese instructions live in review-prompt.md / review-followup.md (read as UTF-8).
#
# First round (starts a session for the topic):
#   codex-review.ps1 -Topic cloud-sungrid -Mode paths -Paths Engine/Sources/Foo.cpp,Engine/Sources/Foo.h
#   codex-review.ps1 -Topic terrain-lod-design -Mode design -Paths Docs/Design/Terrain.md
#   codex-review.ps1 -Topic <name> -Mode commit -Commit <sha>  |  -Mode base -Base main  |  -Mode uncommitted
# Follow-up round (resumes the topic's session; ReplyFile = Claude's answers + what changed, UTF-8 markdown):
#   codex-review.ps1 -Topic cloud-sungrid -Resume -ReplyFile Saved\CodexReview\reply.md
# Model: -Tier standard (default: gpt-6-astra, reasoning medium) | -Tier light (gpt-6-luna, medium; clearly simple reviews).
#        A resumed round keeps the topic's tier unless -Tier is given. -Model overrides the tier's model.
#        -Effort <medium|high|ultra|...> sets the reasoning effort (default medium; not kept across rounds).
# Other: -Focus "<extra>"  -TimeoutMin 30  -New (discard the topic's session and start over)
#
# Sessions: Saved\CodexReview\sessions.json (topic -> Codex thread id). Outputs: Saved\CodexReview\<topic>\<round>\.
# Exit code: 0 = review written (last lines: REVIEW_FILE=..., THREAD_ID=...), 1 = failed, 2 = timed out.

param(
	[Parameter(Mandatory = $true)]
	[string]$Topic,
	[ValidateSet('paths', 'design', 'commit', 'base', 'uncommitted')]
	[string]$Mode = 'paths',
	[string[]]$Paths = @(),
	[string]$Commit = '',
	[string]$Base = 'main',
	[string]$Focus = '',
	[switch]$Resume,
	[string]$ReplyFile = '',
	[switch]$New,
	[int]$TimeoutMin = 30,
	[ValidateSet('standard', 'light')]
	[string]$Tier = 'standard',
	[string]$Model = '',
	# Reasoning effort passed to codex (model_reasoning_effort). Default medium; e.g. high / ultra for hard design questions.
	[string]$Effort = 'medium'
)

$ErrorActionPreference = 'Stop'

$script:topicLock = $null

# Every exit goes through here so the topic lock is released even when the script runs inside a long-lived host
# (`& .\codex-review.ps1` from an existing PowerShell does not end the process on `exit`).
function Stop-Script([int]$code)
{
	if ($script:topicLock) { $script:topicLock.Dispose(); $script:topicLock = $null }
	exit $code
}

function Fail([string]$message)
{
	Write-Host "[codex-review] FAILED: $message"
	Stop-Script 1
}

# Any terminating error not handled below (unreadable reply file, directory creation, process start, ...) also goes
# through Stop-Script, so the topic lock never outlives a failed run in a long-lived host.
trap
{
	Write-Host "[codex-review] FAILED: $($_.Exception.Message)"
	Stop-Script 1
}

$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if (-not (Test-Path (Join-Path $root 'AGENTS.md'))) { Fail "repo root not found from $PSScriptRoot" }
if ($Topic -notmatch '^[A-Za-z0-9._-]+$') { Fail "-Topic must be [A-Za-z0-9._-]+ (got '$Topic')" }

# Codex CLI: an executable on PATH (.exe preferred; a .ps1 wrapper cannot be started with redirected stdio),
# then the desktop app's bundled CLI (newest).
$codex = Get-Command codex -CommandType Application -ErrorAction SilentlyContinue |
	Sort-Object { if ($_.Extension -eq '.exe') { 0 } else { 1 } } | Select-Object -First 1 -ExpandProperty Source
if (-not $codex)
{
	$codex = Get-ChildItem "$env:LOCALAPPDATA\OpenAI\Codex\bin\*\codex.exe" -ErrorAction SilentlyContinue |
		Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $codex) { Fail 'codex CLI not found (install Codex or put codex on PATH)' }

# ---- session registry (topic -> thread id) ----
# Several reviews may run in parallel (different topics). Writes re-read the registry under a machine-wide mutex and
# replace the file atomically (temp file + File.Replace with a .bak), so one run never drops another run's entry and
# an interrupted write never leaves a truncated registry. Reads fall back to the .bak if the main file is unreadable.
$reviewRoot = Join-Path $root 'Saved\CodexReview'
New-Item -ItemType Directory -Force $reviewRoot | Out-Null
$registryPath = Join-Path $reviewRoot 'sessions.json'
$registryBackup = "$registryPath.bak"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

# Returns the registry as a hashtable. Missing files = empty registry (first run). An existing but unreadable file
# (empty, invalid JSON, non-object root) falls back to the .bak; if nothing existing can be read this throws instead of
# returning empty, so a later save never overwrites recoverable data (or the good .bak) with an empty registry.
function Read-Registry
{
	$anyExisting = $false
	foreach ($path in @($registryPath, $registryBackup))
	{
		if (-not (Test-Path $path)) { continue }
		$anyExisting = $true
		try
		{
			$text = [System.IO.File]::ReadAllText($path, $utf8NoBom)
			if ($text.Trim() -eq '') { throw 'empty file' }
			$json = $text | ConvertFrom-Json
			if ($json -isnot [System.Management.Automation.PSCustomObject]) { throw 'root is not an object' }
			$result = @{}
			foreach ($property in $json.PSObject.Properties) { $result[$property.Name] = $property.Value }
			if ($path -eq $registryBackup) { Write-Host "[codex-review] WARNING: using backup registry $path" }
			return $result
		}
		catch { Write-Host "[codex-review] WARNING: unreadable registry $path ($($_.Exception.Message))" }
	}
	if ($anyExisting) { throw "session registry is unreadable (and so is its backup): $registryPath" }
	return @{}
}

function Update-Registry([string]$topic, $entry)
{
	# $entry = $null removes the topic.
	$mutex = New-Object System.Threading.Mutex($false, 'ZenCodexReviewRegistry')
	try
	{
		# An owner that died while holding the mutex makes WaitOne throw AbandonedMutexException *with* ownership
		# granted. The registry itself is still consistent (writes are temp file + Replace), so continue as owner.
		try { [void]$mutex.WaitOne() } catch [System.Threading.AbandonedMutexException] { }
		$current = Read-Registry
		if ($null -eq $entry) { [void]$current.Remove($topic) } else { $current[$topic] = $entry }
		$temp = "$registryPath.tmp"
		[System.IO.File]::WriteAllText($temp, ([pscustomobject]$current | ConvertTo-Json -Depth 5), $utf8NoBom)
		if (Test-Path $registryPath) { [System.IO.File]::Replace($temp, $registryPath, $registryBackup) }
		else { [System.IO.File]::Move($temp, $registryPath) }
	}
	finally { $mutex.ReleaseMutex(); $mutex.Dispose() }
}

# One run per topic at a time (rounds and thread ids would race). The lock is held until this process exits.
$topicDir = Join-Path $reviewRoot $Topic
New-Item -ItemType Directory -Force $topicDir | Out-Null
try
{
	$script:topicLock = [System.IO.File]::Open((Join-Path $topicDir '.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
}
catch { Fail "topic '$Topic' is already being reviewed by another run" }

try
{
	if ($New) { Update-Registry $Topic $null }
	$registry = Read-Registry
}
catch { Fail $_.Exception.Message }
$session = if ($registry.ContainsKey($Topic)) { $registry[$Topic] } else { $null }

if ($Resume)
{
	if (-not $session) { Fail "no session for topic '$Topic' (run a first round without -Resume)" }
	if ($ReplyFile -eq '' -or -not (Test-Path $ReplyFile)) { Fail '-ReplyFile (Claude''s answers to the findings) is required with -Resume' }
}
else
{
	if ($session) { Fail "topic '$Topic' already has a session (use -Resume to continue, or -New to start over)" }
	if (($Mode -eq 'paths' -or $Mode -eq 'design') -and $Paths.Count -eq 0) { Fail "-Paths is required for -Mode $Mode" }
	if ($Mode -eq 'commit' -and $Commit -eq '') { Fail '-Commit is required for -Mode commit' }
}

# Tier -> model + reasoning effort. A resumed round keeps the session's tier unless -Tier was passed explicitly.
if ($session -and -not $PSBoundParameters.ContainsKey('Tier') -and $session.tier) { $Tier = $session.tier }
$tierModels = @{ standard = 'gpt-6-astra'; light = 'gpt-6-luna' }
$effectiveModel = if ($Model -ne '') { $Model } else { $tierModels[$Tier] }
$reasoningEffort = $Effort

$round = if ($session) { [int]$session.rounds + 1 } else { 1 }
$outDir = Join-Path $reviewRoot ("$Topic\" + ('{0:D2}' -f $round) + '-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Force $outDir | Out-Null
$reviewFile = Join-Path $outDir 'review.md'
$promptFile = Join-Path $outDir 'prompt.md'
$eventsFile = Join-Path $outDir 'events.jsonl'
$errFile = Join-Path $outDir 'codex.err'

# ---- prompt ----
if ($Resume)
{
	$prompt = (Get-Content (Join-Path $PSScriptRoot 'review-followup.md') -Encoding UTF8 -Raw) +
		"`n`n## Answers`n" + (Get-Content $ReplyFile -Encoding UTF8 -Raw)
}
else
{
	$prompt = Get-Content (Join-Path $PSScriptRoot 'review-prompt.md') -Encoding UTF8 -Raw
	$scope = switch ($Mode)
	{
		'paths'
		{
			"## Scope`n" +
			"Review ONLY the uncommitted changes in these files (run ``git diff HEAD -- <file>``; for untracked files read the whole file).`n" +
			"Other files may be read for context but are not under review.`n" +
			(($Paths | ForEach-Object { "- $_" }) -join "`n")
		}
		'design'
		{
			"## Scope`n" +
			"Review these design documents. Check internal consistency and whether they match the actual code they describe.`n" +
			(($Paths | ForEach-Object { "- $_" }) -join "`n")
		}
		# exec review's target flags and a custom prompt may be mutually exclusive, so every mode uses plain exec
		# with the target described here (the shared instructions must reach Codex).
		'commit' { "## Scope`nReview the changes introduced by commit $Commit (``git show $Commit``)." }
		'base' { "## Scope`nReview the changes on the current branch relative to $Base (``git diff $Base...HEAD``)." }
		'uncommitted' { "## Scope`nReview all uncommitted changes (``git diff HEAD`` plus untracked files from ``git status``)." }
	}
	$prompt += "`n`n$scope"
}
if ($Focus -ne '') { $prompt += "`n`n## Extra focus`n$Focus" }
[System.IO.File]::WriteAllText($promptFile, $prompt, (New-Object System.Text.UTF8Encoding($false)))

# ---- arguments ----
# Read-only sandbox and no approval prompts (non-interactive). The session is persisted (no --ephemeral) so that
# the next round can resume it; --json gives us the thread id.
$common = @('-c', 'sandbox_mode="read-only"', '-c', 'approval_policy="never"',
	'-c', "model_reasoning_effort=`"$reasoningEffort`"", '-m', $effectiveModel, '--json', '-o', "`"$reviewFile`"")

$arguments = if ($Resume)
{
	@('exec', 'resume', $session.threadId) + $common + @('-')
}
else
{
	@('exec', '-C', "`"$root`"") + $common + @('-')
}

Write-Host "[codex-review] codex: $codex"
Write-Host "[codex-review] topic: $Topic  round: $round  model: $effectiveModel ($reasoningEffort)  output: $outDir"
$proc = Start-Process -FilePath $codex -ArgumentList $arguments -WorkingDirectory $root -NoNewWindow -PassThru `
	-RedirectStandardInput $promptFile -RedirectStandardOutput $eventsFile -RedirectStandardError $errFile
$null = $proc.Handle # needed so ExitCode is available after exit (Start-Process quirk)
if (-not $proc.WaitForExit($TimeoutMin * 60 * 1000))
{
	Start-Process -FilePath taskkill.exe -ArgumentList "/T /F /PID $($proc.Id)" -NoNewWindow -Wait | Out-Null
	Write-Host "[codex-review] TIMEOUT after $TimeoutMin min. events: $eventsFile"
	Stop-Script 2
}

# Thread id from the first "thread.started" event.
$threadId = $null
foreach ($line in (Get-Content $eventsFile -Encoding UTF8 -ErrorAction SilentlyContinue))
{
	if ($line -match '"type"\s*:\s*"thread\.started".*"thread_id"\s*:\s*"([^"]+)"') { $threadId = $Matches[1]; break }
}

if ($proc.ExitCode -ne 0 -or -not (Test-Path $reviewFile) -or (Get-Item $reviewFile).Length -eq 0)
{
	Write-Host "[codex-review] codex exit=$($proc.ExitCode). err: $errFile"
	if (Test-Path $errFile) { Get-Content $errFile -Encoding UTF8 -Tail 20 | Out-Host }
	Stop-Script 1
}

if ($threadId)
{
	try
	{
		Update-Registry $Topic ([pscustomobject]@{
			threadId = $threadId
			mode     = if ($session) { $session.mode } else { $Mode }
			paths    = if ($session) { $session.paths } else { $Paths }
			rounds   = $round
			tier     = $Tier
			updated  = (Get-Date -Format 's')
		})
	}
	catch { Fail "review written ($reviewFile) but the session registry could not be updated: $($_.Exception.Message)" }
}
else
{
	Write-Host '[codex-review] WARNING: thread id not found in events; this topic cannot be resumed.'
}

Write-Host "REVIEW_FILE=$reviewFile"
Write-Host "THREAD_ID=$threadId"
Stop-Script 0
