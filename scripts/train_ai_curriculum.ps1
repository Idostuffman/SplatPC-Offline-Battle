param(
    [int]$MatchesPerPair = 15,
    [int]$Ticks = 2400,
    [ValidateRange(1, 8)]
    [int]$Workers = 2,
    [int]$BatchMatches = 2,
    [ValidateSet("interleaved", "per-map")]
    [string]$Order = "interleaved",
    [int[]]$Stages = @(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14),
    [switch]$IncludeStage15,
    [ValidateSet("turf", "zones", "tower", "rainmaker")]
    [string[]]$Rules = @("turf", "zones", "tower", "rainmaker"),
    [double]$LearningRate = 0.06,
    [double]$MinLearningRate = 0.025,
    [double]$Sigma = 0.08,
    [double]$MinSigma = 0.045,
    [switch]$NoDecay,
    [int]$SeedBase = 5000,
    [int]$MatchTimeoutSec = 0,
    [switch]$Reset,
    [switch]$ClearQuarantine,
    [switch]$NoBackup,
    [switch]$DryRun,
    [string]$SplatoonExe = "",
    [string]$ModsDir = "",
    [string]$LogCsv = "",
    [string]$AiToolExe = "",
    [string]$StateFile = ""
)

$ErrorActionPreference = "Stop"

$StageNames = @{
    0  = "Urchin Underpass"
    1  = "Walleye Warehouse"
    2  = "Saltspray Rig"
    3  = "Arowana Mall"
    4  = "Blackbelly Skatepark"
    5  = "Camp Triggerfish"
    6  = "Port Mackerel"
    7  = "Kelp Dome"
    8  = "Moray Towers"
    9  = "Bluefin Depot"
    10 = "Hammerhead Bridge"
    11 = "Flounder Heights"
    12 = "Museum d'Alfonsino"
    13 = "Ancho-V Games"
    14 = "Piranha Pit"
    15 = "Mahi-Mahi Resort"
}

function Convert-JsonObjectToHashtable {
    param($Obj)
    $ht = @{}
    if ($null -eq $Obj) { return $ht }
    if ($Obj -is [System.Collections.IDictionary]) {
        foreach ($k in $Obj.Keys) {
            $ht[[string]$k] = $Obj[$k]
        }
        return $ht
    }
    foreach ($prop in $Obj.PSObject.Properties) {
        $ht[[string]$prop.Name] = $prop.Value
    }
    return $ht
}

function Get-PairKey {
    param([int]$StageId, [string]$RuleName)
    return "${StageId}:${RuleName}"
}

function Get-StageLabel {
    param([int]$StageId)
    if ($StageNames.ContainsKey($StageId)) {
        return $StageNames[$StageId]
    }
    return "Stage $StageId"
}

function Format-Duration {
    param([double]$Seconds)
    if ($Seconds -lt 0) { $Seconds = 0 }
    $ts = [TimeSpan]::FromSeconds([Math]::Round($Seconds))
    if ($ts.TotalHours -ge 1.0) {
        return ("{0}h {1:D2}m" -f [int][Math]::Floor($ts.TotalHours), $ts.Minutes)
    }
    if ($ts.TotalMinutes -ge 1.0) {
        return ("{0}m {1:D2}s" -f $ts.Minutes, $ts.Seconds)
    }
    return ("{0}s" -f $ts.Seconds)
}

function Save-CurriculumState {
    param(
        [string]$Path,
        [int]$WaveIdx,
        [int]$SeedCursor,
        [hashtable]$Completed,
        [hashtable]$Failures,
        [hashtable]$Quarantined
    )
    $stateObj = [ordered]@{
        version     = 1
        updated_utc = [DateTime]::UtcNow.ToString("o")
        wave_idx    = $WaveIdx
        seed_cursor = $SeedCursor
        completed   = $Completed
        failures    = $Failures
        quarantined = @($Quarantined.Keys | Sort-Object)
    }
    $dir = Split-Path -Parent $Path
    if (-not [string]::IsNullOrWhiteSpace($dir) -and -not (Test-Path $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    $tmpPath = "$Path.tmp"
    $json = $stateObj | ConvertTo-Json -Depth 5
    [System.IO.File]::WriteAllText($tmpPath, $json, [System.Text.UTF8Encoding]::new($false))
    Move-Item -Path $tmpPath -Destination $Path -Force
}

$RepoRoot = Split-Path -Parent $PSScriptRoot
$GameDir = Join-Path (Split-Path -Parent $RepoRoot) "Game"

if ([string]::IsNullOrWhiteSpace($SplatoonExe)) {
    $SplatoonExe = Join-Path $GameDir "Splatoon-headless.exe"
}
if (-not (Test-Path $SplatoonExe)) {
    throw "Splatoon executable not found: $SplatoonExe"
}

$ExeDir = Split-Path -Parent $SplatoonExe
$EffectiveModsDir = if ([string]::IsNullOrWhiteSpace($ModsDir)) { Join-Path $ExeDir "mods" } else { $ModsDir }
if (-not (Test-Path $EffectiveModsDir)) {
    New-Item -ItemType Directory -Path $EffectiveModsDir -Force | Out-Null
}
if ([string]::IsNullOrWhiteSpace($LogCsv)) {
    $LogCsv = Join-Path $EffectiveModsDir "offline_battle_selfplay.csv"
}
$TargetModel = Join-Path $EffectiveModsDir "offline_battle_learned.bin"
if ([string]::IsNullOrWhiteSpace($StateFile)) {
    $StateFile = Join-Path $EffectiveModsDir "offline_battle_curriculum_state.json"
}

if ([string]::IsNullOrWhiteSpace($AiToolExe)) {
    $cand1 = Join-Path $RepoRoot "build\Release\offline_battle_ai_tool.exe"
    $cand2 = Join-Path $ExeDir "offline_battle_ai_tool.exe"
    if (Test-Path $cand1) {
        $AiToolExe = $cand1
    } elseif (Test-Path $cand2) {
        $AiToolExe = $cand2
    } else {
        throw "offline_battle_ai_tool.exe not found; pass -AiToolExe or build Release first."
    }
} elseif (-not (Test-Path $AiToolExe)) {
    throw "AiToolExe not found: $AiToolExe"
}

$DllPath = Join-Path $EffectiveModsDir "offline_battle.dll"
if (-not (Test-Path $DllPath)) {
    $fallbackDll = Join-Path $GameDir "mods\offline_battle.dll"
    if (Test-Path $fallbackDll) {
        if (-not $DryRun) {
            Copy-Item -Path $fallbackDll -Destination $DllPath -Force
        } else {
            $DllPath = $fallbackDll
        }
    } else {
        throw "offline_battle.dll not found in $EffectiveModsDir or $GameDir\mods"
    }
}
$IniPath = Join-Path $EffectiveModsDir "offline_battle.ini"
$VkCacheDir = $env:RBREW_VK_CACHE_DIR
if ([string]::IsNullOrWhiteSpace($VkCacheDir)) {
    $VkCacheDir = Join-Path $ExeDir "vulkan_cache"
}
$BaseSaveDir = Join-Path $ExeDir "save"

# Clamp counts and validate/deduplicate stages and rules
if ($MatchesPerPair -lt 1) { $MatchesPerPair = 1 }
if ($BatchMatches -lt 1) { $BatchMatches = 1 }
$EffectiveTimeoutSec = if ($MatchTimeoutSec -gt 0) { $MatchTimeoutSec } else { [Math]::Max(120, [int][Math]::Ceiling($Ticks / 20.0)) }

$UniqueStages = New-Object System.Collections.Generic.List[int]
$stageSeen = @{}
foreach ($st in $Stages) {
    if ($st -lt 0 -or $st -gt 15) {
        throw "Invalid stage id '$st'. Valid stage IDs are 0..15."
    }
    if (-not $stageSeen.ContainsKey($st)) {
        $stageSeen[$st] = $true
        [void]$UniqueStages.Add([int]$st)
    }
}
if ($IncludeStage15 -and -not $stageSeen.ContainsKey(15)) {
    $stageSeen[15] = $true
    [void]$UniqueStages.Add(15)
}
if ($UniqueStages.Count -eq 0) {
    throw "No valid stages selected."
}

$UniqueRules = New-Object System.Collections.Generic.List[string]
$ruleSeen = @{}
foreach ($r in $Rules) {
    $rl = $r.ToLowerInvariant()
    if (-not $ruleSeen.ContainsKey($rl)) {
        $ruleSeen[$rl] = $true
        [void]$UniqueRules.Add($rl)
    }
}
if ($UniqueRules.Count -eq 0) {
    throw "No valid rules selected."
}

if ($Workers -gt 1 -and -not $DryRun) {
    $osInfo = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
    if ($osInfo -and $osInfo.FreeVirtualMemory) {
        $freeVirtGb = [double]$osInfo.FreeVirtualMemory / 1MB
        $freePhysGb = if ($osInfo.FreePhysicalMemory) { [double]$osInfo.FreePhysicalMemory / 1MB } else { $freeVirtGb }
        $availGb = [Math]::Min($freeVirtGb, $freePhysGb)
        $maxSafe = [Math]::Max(1, [int][Math]::Floor(($availGb - 2.0) / 4.5))
        if ($Workers -gt $maxSafe) {
            Write-Warning ("Only {0:N2} GB free physical / {1:N2} GB free virtual memory available; capping -Workers from {2} to {3} to prevent memory exhaustion." -f $freePhysGb, $freeVirtGb, $Workers, $maxSafe)
            $Workers = $maxSafe
        }
    }
}

# Build canonical ordered (stage, rule) pair list
$AllPairs = New-Object System.Collections.Generic.List[object]
$pairOrderIdx = 0
if ($Order -eq "interleaved") {
    for ($r = 0; $r -lt $UniqueRules.Count; $r++) {
        for ($s = 0; $s -lt $UniqueStages.Count; $s++) {
            $stId = $UniqueStages[$s]
            $ruleName = $UniqueRules[($s + $r) % $UniqueRules.Count]
            [void]$AllPairs.Add([PSCustomObject]@{
                OrderIdx = $pairOrderIdx++
                Stage    = $stId
                Rule     = $ruleName
                Key      = (Get-PairKey -StageId $stId -RuleName $ruleName)
            })
        }
    }
} else {
    foreach ($stId in $UniqueStages) {
        foreach ($ruleName in $UniqueRules) {
            [void]$AllPairs.Add([PSCustomObject]@{
                OrderIdx = $pairOrderIdx++
                Stage    = $stId
                Rule     = $ruleName
                Key      = (Get-PairKey -StageId $stId -RuleName $ruleName)
            })
        }
    }
}

# Initialize or load resumable curriculum state
$Completed = @{}
$Failures = @{}
$Quarantined = @{}
$WaveIdx = 0
$SeedCursor = $SeedBase

foreach ($p in $AllPairs) {
    $Completed[$p.Key] = 0
    $Failures[$p.Key] = 0
}

if ($Reset -and (Test-Path $StateFile)) {
    if (-not $DryRun) {
        Remove-Item -Path $StateFile -Force
        Write-Host "Reset curriculum state file: $StateFile"
    } else {
        Write-Host "[DryRun] Would reset curriculum state file: $StateFile"
    }
} elseif (-not $Reset -and (Test-Path $StateFile)) {
    $rawState = Get-Content -Path $StateFile -Raw | ConvertFrom-Json
    if ($null -ne $rawState.wave_idx) { $WaveIdx = [int]$rawState.wave_idx }
    if ($null -ne $rawState.seed_cursor) { $SeedCursor = [int]$rawState.seed_cursor }

    $loadedComp = Convert-JsonObjectToHashtable $rawState.completed
    foreach ($k in $loadedComp.Keys) {
        $Completed[$k] = [Math]::Max(0, [int]$loadedComp[$k])
    }
    $loadedFail = Convert-JsonObjectToHashtable $rawState.failures
    foreach ($k in $loadedFail.Keys) {
        $Failures[$k] = [Math]::Max(0, [int]$loadedFail[$k])
    }
    if ($null -ne $rawState.quarantined) {
        foreach ($qk in $rawState.quarantined) {
            if (-not [string]::IsNullOrWhiteSpace([string]$qk)) {
                $Quarantined[[string]$qk] = $true
            }
        }
    }
    if ($ClearQuarantine) {
        $clearedCount = $Quarantined.Count
        $Quarantined.Clear()
        foreach ($fk in @($Failures.Keys)) {
            $Failures[$fk] = 0
        }
        Write-Host "Cleared $clearedCount quarantined pair(s) and reset failure counters (kept all completed matches)."
        if (-not $DryRun) {
            Save-CurriculumState -Path $StateFile -WaveIdx $WaveIdx -SeedCursor $SeedCursor -Completed $Completed -Failures $Failures -Quarantined $Quarantined
        }
    }
}

function Get-CurriculumTotals {
    $done = 0
    $target = $AllPairs.Count * $MatchesPerPair
    $activeRemaining = 0
    $quarCount = 0
    foreach ($p in $AllPairs) {
        $c = if ($Completed.ContainsKey($p.Key)) { [Math]::Min($MatchesPerPair, [int]$Completed[$p.Key]) } else { 0 }
        $done += $c
        if ($Quarantined.ContainsKey($p.Key)) {
            $quarCount++
        } elseif ($c -lt $MatchesPerPair) {
            $activeRemaining += ($MatchesPerPair - $c)
        }
    }
    return [PSCustomObject]@{
        Done            = $done
        Target          = $target
        ActiveRemaining = $activeRemaining
        Quarantined     = $quarCount
    }
}

$initTotals = Get-CurriculumTotals
Write-Host "Starting Curriculum Self-Play Training:"
Write-Host "  Executable    : $SplatoonExe --headless --fast-tick"
Write-Host "  AI Tool       : $AiToolExe"
Write-Host "  Mods Dir      : $EffectiveModsDir"
Write-Host "  State File    : $StateFile"
Write-Host "  Curriculum    : $($UniqueStages.Count) stages x $($UniqueRules.Count) modes = $($AllPairs.Count) pairs x $MatchesPerPair matches ($($initTotals.Target) total)"
Write-Host "  Progress      : $($initTotals.Done)/$($initTotals.Target) done | $($initTotals.ActiveRemaining) remaining | quarantined=$($initTotals.Quarantined)"
Write-Host "  Order / Batch : Order=$Order | Workers=$Workers | BatchMatches=$BatchMatches | Ticks/Match=$Ticks | StallTimeout=${EffectiveTimeoutSec}s"
if ($NoDecay) {
    Write-Host "  Schedule      : lr=$LearningRate sigma=$Sigma (fixed, -NoDecay)"
} else {
    Write-Host "  Schedule      : lr $LearningRate -> $MinLearningRate | sigma $Sigma -> $MinSigma"
}
if (-not $stageSeen.ContainsKey(15)) {
    Write-Host "  Note          : Stage 15 (Mahi-Mahi Resort) is excluded by default due to known headless load abort (-IncludeStage15 enables it)."
}
Write-Host ""

if ($DryRun) {
    # Approximate wall time based on ~48s per worker match / Workers throughput baseline scaled linearly by ticks
    $secPerMatchSingle = 48.0 * ($Ticks / 2400.0)
    $estSec = ($initTotals.ActiveRemaining * $secPerMatchSingle) / [Math]::Max(1, $Workers)
    Write-Host "[DryRun] Estimated remaining wall time (~$([Math]::Round($secPerMatchSingle / [Math]::Max(1, $Workers), 1))s effective/match with $Workers workers): $(Format-Duration $estSec)"
    Write-Host "[DryRun] Preview of next scheduled pairs:"
    $previewCandidates = @($AllPairs | Where-Object { (-not $Quarantined.ContainsKey($_.Key)) -and ($Completed[$_.Key] -lt $MatchesPerPair) })
    if ($Order -eq "interleaved") {
        $previewCandidates = @($previewCandidates | Sort-Object @{ Expression = { $Completed[$_.Key] } }, @{ Expression = { $_.OrderIdx } })
    }
    $previewList = @($previewCandidates | Select-Object -First 12)
    if ($previewList.Count -eq 0) {
        Write-Host "  (none - all non-quarantined pairs already reached $MatchesPerPair matches)"
    } else {
        $slot = 1
        foreach ($p in $previewList) {
            $cur = $Completed[$p.Key]
            Write-Host ("  #{0,2}: stage={1,2} {2,-20} | rule={3,-9} | progress={4}/{5}" -f $slot, $p.Stage, (Get-StageLabel $p.Stage), $p.Rule, $cur, $MatchesPerPair)
            $slot++
        }
    }
    exit 0
}

function Write-CoverageMatrix {
    Write-Host ""
    Write-Host "=== Curriculum Coverage Matrix (target=$MatchesPerPair per stage/mode) ==="
    Write-Host ("{0,-4} {1,-22} {2,-8} {3,-8} {4,-8} {5,-10} {6,-9}" -f "ID", "Stage", "turf", "zones", "tower", "rainmaker", "Total")
    Write-Host ("{0,-4} {1,-22} {2,-8} {3,-8} {4,-8} {5,-10} {6,-9}" -f "--", "-----", "----", "-----", "-----", "---------", "-----")

    foreach ($stId in $UniqueStages) {
        $cells = @{}
        $stDone = 0
        $stTarget = 0
        foreach ($rk in @("turf", "zones", "tower", "rainmaker")) {
            if (-not $ruleSeen.ContainsKey($rk)) {
                $cells[$rk] = "-"
                continue
            }
            $k = Get-PairKey -StageId $stId -RuleName $rk
            $c = if ($Completed.ContainsKey($k)) { [Math]::Min($MatchesPerPair, [int]$Completed[$k]) } else { 0 }
            $stDone += $c
            $stTarget += $MatchesPerPair
            if ($Quarantined.ContainsKey($k)) {
                $cells[$rk] = "SKIP($c)"
            } else {
                $cells[$rk] = "$c/$MatchesPerPair"
            }
        }
        Write-Host ("{0,-4} {1,-22} {2,-8} {3,-8} {4,-8} {5,-10} {6}/{7}" -f $stId, (Get-StageLabel $stId), $cells["turf"], $cells["zones"], $cells["tower"], $cells["rainmaker"], $stDone, $stTarget)
    }
}

if ($initTotals.ActiveRemaining -le 0) {
    Write-Host "All active (stage, rule) pairs have already reached $MatchesPerPair matches (use -Reset to start fresh)."
    Write-CoverageMatrix
    exit 0
}

# Pre-curriculum backup before first wave
if (-not $NoBackup -and (Test-Path $TargetModel) -and $WaveIdx -eq 0) {
    $stamp = Get-Date -Format "yyyyMMdd_HHmmss"
    $bakPath = Join-Path $EffectiveModsDir "offline_battle_learned.pre_curriculum_$stamp.bin.bak"
    Copy-Item -Path $TargetModel -Destination $bakPath -Force
    Write-Host "Created pre-curriculum backup: $bakPath"
}

function Start-CurriculumWorker {
    param(
        [int]$Index,
        [int]$StageId,
        [string]$RuleName,
        [int]$WorkerMatches,
        [string]$WorkerDir,
        [string]$SaveDir,
        [string]$BaseModelPath,
        [bool]$HasBaseModel,
        [int]$WorkerSeed,
        [double]$WaveLr,
        [double]$WaveSigma,
        [int]$Retries
    )

    $wMods = Join-Path $WorkerDir "mods"
    New-Item -ItemType Directory -Path $wMods -Force | Out-Null
    Copy-Item -Path $DllPath -Destination (Join-Path $wMods "offline_battle.dll") -Force
    if (Test-Path $IniPath) {
        Copy-Item -Path $IniPath -Destination (Join-Path $wMods "offline_battle.ini") -Force
    }
    if ($HasBaseModel) {
        Copy-Item -Path $BaseModelPath -Destination (Join-Path $wMods "offline_battle_learned.bin") -Force
    }

    $wCsv = Join-Path $WorkerDir "selfplay.csv"

    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $SplatoonExe
    $psi.Arguments = "--headless --fast-tick"
    $psi.WorkingDirectory = $ExeDir
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true

    $psi.EnvironmentVariables["RBREW_SAVE_DIR"] = $SaveDir
    $psi.EnvironmentVariables["RBREW_MODS_DIR"] = $wMods
    $psi.EnvironmentVariables["RBREW_VK_CACHE_DIR"] = $VkCacheDir
    $psi.EnvironmentVariables["RBREW_VK_CACHE_READONLY"] = "1"
    $psi.EnvironmentVariables["RBREW_TRANSLATION_PRELOAD"] = "0"
    $psi.EnvironmentVariables["RBREW_SHADER_WARMUP"] = "0"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY"] = "1"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_MATCHES"] = "$WorkerMatches"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_TICKS"] = "$Ticks"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_RULE"] = $RuleName
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_STAGE"] = "$StageId"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_LR"] = $WaveLr.ToString([System.Globalization.CultureInfo]::InvariantCulture)
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_SIGMA"] = $WaveSigma.ToString([System.Globalization.CultureInfo]::InvariantCulture)
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_SEED"] = "$WorkerSeed"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_LOG"] = $wCsv

    $proc = New-Object System.Diagnostics.Process
    $proc.StartInfo = $psi
    [void]$proc.Start()
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()

    return [PSCustomObject]@{
        Index           = $Index
        Stage           = $StageId
        Rule            = $RuleName
        PairKey         = (Get-PairKey -StageId $StageId -RuleName $RuleName)
        Matches         = $WorkerMatches
        Seed            = $WorkerSeed
        Retries         = $Retries
        Dir             = $WorkerDir
        Mods            = $wMods
        Csv             = $wCsv
        Proc            = $proc
        OutTask         = $outTask
        ErrTask         = $errTask
        ReportedRows    = 1
        LaunchUtc       = [DateTime]::UtcNow
        LastProgressUtc = [DateTime]::UtcNow
        Finalized       = $false
        Succeeded       = $false
        PartialSalvaged = $false
        TimedOut        = $false
    }
}

$WorkerRoot = Join-Path ([System.IO.Path]::GetTempPath()) "splatpc_curriculum_$PID"
New-Item -ItemType Directory -Path $WorkerRoot -Force | Out-Null

$totalSw = [System.Diagnostics.Stopwatch]::StartNew()
$sessionCompletedMatches = 0
$consecutiveZeroWaves = 0
$csvHeaderWritten = (Test-Path $LogCsv) -and ((Get-Item $LogCsv).Length -gt 0)
$activeProcs = @()

try {
    $WorkerSaveDirs = @()
    for ($w = 0; $w -lt $Workers; $w++) {
        $sdir = Join-Path $WorkerRoot "save_w$w"
        New-Item -ItemType Directory -Path $sdir -Force | Out-Null
        if (Test-Path $BaseSaveDir) {
            Copy-Item -Path (Join-Path $BaseSaveDir "*") -Destination $sdir -Recurse -Force
        }
        $WorkerSaveDirs += $sdir
    }

    while ($true) {
        $totals = Get-CurriculumTotals
        if ($totals.ActiveRemaining -le 0) { break }

        $waveJobs = New-Object System.Collections.Generic.List[object]
        if ($Order -eq "interleaved") {
            $candidates = @($AllPairs | Where-Object { (-not $Quarantined.ContainsKey($_.Key)) -and ($Completed[$_.Key] -lt $MatchesPerPair) } | Sort-Object @{ Expression = { $Completed[$_.Key] } }, @{ Expression = { $_.OrderIdx } })
            $pickedKeys = @{}
            $usedStages = @{}

            # First pass prefers distinct stages within the same wave
            foreach ($cand in $candidates) {
                if ($waveJobs.Count -ge $Workers) { break }
                if ($usedStages.ContainsKey($cand.Stage)) { continue }
                $need = $MatchesPerPair - $Completed[$cand.Key]
                $assign = [Math]::Min($BatchMatches, $need)
                [void]$waveJobs.Add([PSCustomObject]@{
                    Stage   = $cand.Stage
                    Rule    = $cand.Rule
                    Key     = $cand.Key
                    Matches = $assign
                })
                $pickedKeys[$cand.Key] = $true
                $usedStages[$cand.Stage] = $true
            }
            # Second pass fills remaining worker slots if fewer than $Workers distinct stages remain
            foreach ($cand in $candidates) {
                if ($waveJobs.Count -ge $Workers) { break }
                if ($pickedKeys.ContainsKey($cand.Key)) { continue }
                $need = $MatchesPerPair - $Completed[$cand.Key]
                $assign = [Math]::Min($BatchMatches, $need)
                [void]$waveJobs.Add([PSCustomObject]@{
                    Stage   = $cand.Stage
                    Rule    = $cand.Rule
                    Key     = $cand.Key
                    Matches = $assign
                })
                $pickedKeys[$cand.Key] = $true
            }
        } else {
            # per-map: focus all parallel workers on the first unfinished (stage, rule) pair
            $focusPair = $AllPairs | Where-Object { (-not $Quarantined.ContainsKey($_.Key)) -and ($Completed[$_.Key] -lt $MatchesPerPair) } | Select-Object -First 1
            if ($null -ne $focusPair) {
                $need = $MatchesPerPair - $Completed[$focusPair.Key]
                $waveWorkers = [Math]::Min($Workers, $need)
                $waveTarget = [Math]::Min($need, $waveWorkers * $BatchMatches)
                $baseQ = [int][Math]::Floor($waveTarget / $waveWorkers)
                $extraQ = $waveTarget % $waveWorkers
                for ($wi = 0; $wi -lt $waveWorkers; $wi++) {
                    $wm = $baseQ + $(if ($wi -lt $extraQ) { 1 } else { 0 })
                    if ($wm -gt 0) {
                        [void]$waveJobs.Add([PSCustomObject]@{
                            Stage   = $focusPair.Stage
                            Rule    = $focusPair.Rule
                            Key     = $focusPair.Key
                            Matches = $wm
                        })
                    }
                }
            }
        }

        if ($waveJobs.Count -eq 0) { break }

        $WaveIdx++
        $progress = if ($totals.Target -gt 0) { [Math]::Min(1.0, [Math]::Max(0.0, [double]$totals.Done / [double]$totals.Target)) } else { 1.0 }
        if ($NoDecay) {
            $waveLr = $LearningRate
            $waveSigma = $Sigma
        } else {
            $waveLr = [Math]::Round($LearningRate + ($MinLearningRate - $LearningRate) * $progress, 4)
            $waveSigma = [Math]::Round($Sigma + ($MinSigma - $Sigma) * $progress, 4)
        }

        $waveDir = Join-Path $WorkerRoot "wave_$WaveIdx"
        New-Item -ItemType Directory -Path $waveDir -Force | Out-Null

        $waveBaseModel = Join-Path $waveDir "base_model.bin"
        $hasBase = $false
        if (Test-Path $TargetModel) {
            Copy-Item -Path $TargetModel -Destination $waveBaseModel -Force
            $hasBase = $true
        }

        $waveSw = [System.Diagnostics.Stopwatch]::StartNew()
        $procs = @()
        $activeProcs = @()

        for ($i = 0; $i -lt $waveJobs.Count; $i++) {
            $job = $waveJobs[$i]
            if ($i -gt 0) {
                Start-Sleep -Milliseconds 2500
            }
            $wDir = Join-Path $waveDir "w$i"
            $wSeed = $SeedCursor++
            $workerObj = Start-CurriculumWorker `
                -Index $i `
                -StageId $job.Stage `
                -RuleName $job.Rule `
                -WorkerMatches $job.Matches `
                -WorkerDir $wDir `
                -SaveDir $WorkerSaveDirs[$i] `
                -BaseModelPath $waveBaseModel `
                -HasBaseModel $hasBase `
                -WorkerSeed $wSeed `
                -WaveLr $waveLr `
                -WaveSigma $waveSigma `
                -Retries 0
            $procs += $workerObj
            $activeProcs += $workerObj.Proc
        }

        while ($true) {
            $allDone = $true
            $newRetries = @()

            foreach ($w in $procs) {
                if ($w.Finalized) { continue }

                if (Test-Path $w.Csv) {
                    $rows = @(Get-Content -Path $w.Csv -ErrorAction SilentlyContinue)
                    if ($rows.Count -gt $w.ReportedRows) {
                        for ($r = $w.ReportedRows; $r -lt $rows.Count; $r++) {
                            $cols = $rows[$r] -split ','
                            if ($cols.Count -ge 9) {
                                $stLabel = Get-StageLabel ([int]$w.Stage)
                                Write-Host ("  [Wave {0} | w{1}] stage={2} {3} ({4}) match {5}/{6} ({7} tps, alpha={8} bravo={9})" -f `
                                    $WaveIdx, $w.Index, $w.Stage, $stLabel, $w.Rule, $cols[0], $w.Matches, `
                                    ([Math]::Round([double]$cols[5], 1)), ([Math]::Round([double]$cols[7], 1)), ([Math]::Round([double]$cols[8], 1)))
                            }
                        }
                        $w.ReportedRows = $rows.Count
                        $w.LastProgressUtc = [DateTime]::UtcNow
                    }
                }

                if (-not $w.Proc.HasExited) {
                    $idleSec = ([DateTime]::UtcNow - $w.LastProgressUtc).TotalSeconds
                    if ($idleSec -gt $EffectiveTimeoutSec) {
                        $w.TimedOut = $true
                        Write-Warning ("[Wave {0} | w{1}] stage={2} ({3}) stalled > {4}s with no match progress; terminating worker." -f $WaveIdx, $w.Index, $w.Stage, $w.Rule, $EffectiveTimeoutSec)
                        try { $w.Proc.Kill() } catch {}
                        $w.Proc.WaitForExit()
                    }
                }

                if ($w.Proc.HasExited) {
                    $w.Finalized = $true
                    $outText = $w.OutTask.GetAwaiter().GetResult()
                    $errText = $w.ErrTask.GetAwaiter().GetResult()
                    [System.IO.File]::WriteAllText((Join-Path $w.Dir "stdout.log"), $outText)
                    [System.IO.File]::WriteAllText((Join-Path $w.Dir "stderr.log"), $errText)

                    if (-not $w.TimedOut -and $w.Proc.ExitCode -eq 0) {
                        $w.Succeeded = $true
                    } else {
                        $partialRows = 0
                        if (Test-Path $w.Csv) {
                            $partialLines = @(Get-Content -Path $w.Csv -ErrorAction SilentlyContinue)
                            if ($partialLines.Count -gt 1) {
                                $partialRows = $partialLines.Count - 1
                            }
                        }
                        $partialModelPath = Join-Path $w.Mods "offline_battle_learned.bin"
                        $hasFreshPartialModel = (Test-Path $partialModelPath) -and ((Get-Item $partialModelPath).LastWriteTimeUtc -gt $w.LaunchUtc)

                        if ($partialRows -ge 1 -and $hasFreshPartialModel) {
                            $w.PartialSalvaged = $true
                            Write-Warning ("[Wave {0} | w{1}] stage={2} ({3}) exited early (exit={4}, timeout={5}) after completing {6}/{7} match(es); salvaging partial progress." -f $WaveIdx, $w.Index, $w.Stage, $w.Rule, $w.Proc.ExitCode, $w.TimedOut, $partialRows, $w.Matches)
                        } else {
                            $tail = ($errText -split "`r?`n" | Select-Object -Last 12) -join "`n"
                            Write-Warning ("[Wave {0} | w{1}] stage={2} ({3}) failed (exit={4}, timeout={5}). Stderr tail:`n{6}" -f $WaveIdx, $w.Index, $w.Stage, $w.Rule, $w.Proc.ExitCode, $w.TimedOut, $tail)
                            if ($w.Retries -lt 1) {
                                $retryNum = $w.Retries + 1
                                $retryDir = Join-Path $waveDir ("w{0}_retry{1}" -f $w.Index, $retryNum)
                                $retrySeed = $SeedCursor + 50
                                $SeedCursor++
                                Write-Host ("  [Wave {0} | w{1}] retrying stage={2} ({3}) (attempt {4}, seed={5})..." -f $WaveIdx, $w.Index, $w.Stage, $w.Rule, $retryNum, $retrySeed)
                                $retryObj = Start-CurriculumWorker `
                                    -Index $w.Index `
                                    -StageId $w.Stage `
                                    -RuleName $w.Rule `
                                    -WorkerMatches $w.Matches `
                                    -WorkerDir $retryDir `
                                    -SaveDir $WorkerSaveDirs[$w.Index] `
                                    -BaseModelPath $waveBaseModel `
                                    -HasBaseModel $hasBase `
                                    -WorkerSeed $retrySeed `
                                    -WaveLr $waveLr `
                                    -WaveSigma $waveSigma `
                                    -Retries $retryNum
                                $newRetries += $retryObj
                                $activeProcs += $retryObj.Proc
                                $allDone = $false
                            }
                        }
                    }
                } else {
                    $allDone = $false
                }
            }

            if ($newRetries.Count -gt 0) {
                $procs += $newRetries
            }
            if ($allDone) { break }
            Start-Sleep -Milliseconds 500
        }

        $activeProcs = @()
        $waveSw.Stop()

        # Group outcomes by worker index: keep final attempt per slot
        $slotFinal = @{}
        foreach ($w in $procs) {
            $slotFinal[$w.Index] = $w
        }

        $workerModels = @()
        $waveActualMatches = 0
        $succeededCount = 0
        $newlyQuarantined = 0

        foreach ($slotIdx in ($slotFinal.Keys | Sort-Object)) {
            $w = $slotFinal[$slotIdx]
            if ($w.Succeeded -or $w.PartialSalvaged) {
                $mPath = Join-Path $w.Mods "offline_battle_learned.bin"
                if (Test-Path $mPath) {
                    $workerModels += $mPath
                }
                $rowsDone = 0
                if (Test-Path $w.Csv) {
                    $lines = @(Get-Content -Path $w.Csv)
                    if ($lines.Count -gt 1) {
                        $rowsDone = $lines.Count - 1
                        if (-not $csvHeaderWritten) {
                            $lines | Set-Content -Path $LogCsv -Encoding UTF8
                            $csvHeaderWritten = $true
                        } else {
                            $lines | Select-Object -Skip 1 | Add-Content -Path $LogCsv -Encoding UTF8
                        }
                    }
                }
                if ($rowsDone -le 0) { $rowsDone = $w.Matches }
                if ($w.PartialSalvaged) {
                    Write-Host ("  Salvaged {0} partial match(es) from stage={1} {2} ({3})" -f $rowsDone, $w.Stage, (Get-StageLabel $w.Stage), $w.Rule)
                }
                $curDone = if ($Completed.ContainsKey($w.PairKey)) { [int]$Completed[$w.PairKey] } else { 0 }
                $Completed[$w.PairKey] = [Math]::Min($MatchesPerPair, $curDone + $rowsDone)
                $Failures[$w.PairKey] = 0
                $waveActualMatches += $rowsDone
                $sessionCompletedMatches += $rowsDone
                $succeededCount++
            } elseif ($w.TimedOut) {
                Write-Host ("  Note: stage={0} {1} ({2}) timed out with 0 completed rows; leaving unquarantined for retry in a future wave." -f $w.Stage, (Get-StageLabel $w.Stage), $w.Rule)
            } else {
                $curFail = if ($Failures.ContainsKey($w.PairKey)) { [int]$Failures[$w.PairKey] } else { 0 }
                $Failures[$w.PairKey] = $curFail + 1
                if ($Failures[$w.PairKey] -ge 3 -and -not $Quarantined.ContainsKey($w.PairKey)) {
                    $Quarantined[$w.PairKey] = $true
                    $newlyQuarantined++
                    Write-Warning ("Quarantining pair stage={0} {1} ({2}) after {3} consecutive non-timeout crash waves so curriculum training can continue." -f $w.Stage, (Get-StageLabel $w.Stage), $w.Rule, $Failures[$w.PairKey])
                }
            }
        }

        if ($workerModels.Count -gt 0) {
            $mergeArgs = @("merge-models") + $workerModels + @("-o", $TargetModel)
            if ($hasBase) {
                $mergeArgs += @("--base", $waveBaseModel)
                if ($workerModels.Count -gt 1) {
                    $mergeArgs += "--es-batch"
                }
            }
            $mergeOut = & $AiToolExe @mergeArgs 2>&1
            if ($LASTEXITCODE -ne 0) {
                throw "merge-models failed in wave $WaveIdx (exit $LASTEXITCODE): $mergeOut"
            }
        }

        Save-CurriculumState -Path $StateFile -WaveIdx $WaveIdx -SeedCursor $SeedCursor -Completed $Completed -Failures $Failures -Quarantined $Quarantined

        if (-not $NoBackup -and (Test-Path $TargetModel) -and ($WaveIdx % 10 -eq 0)) {
            $ckptPath = Join-Path $EffectiveModsDir "offline_battle_learned.latest_checkpoint.bin.bak"
            Copy-Item -Path $TargetModel -Destination $ckptPath -Force
            Write-Host "  Saved rolling checkpoint backup (wave $WaveIdx): $ckptPath"
        }

        # Prune completed wave temp folder to avoid disk buildup over long 900+ match runs
        Remove-Item -Path $waveDir -Recurse -Force -ErrorAction SilentlyContinue

        $afterTotals = Get-CurriculumTotals
        $pct = if ($afterTotals.Target -gt 0) { [Math]::Round(100.0 * $afterTotals.Done / $afterTotals.Target, 1) } else { 100.0 }
        $avgPerMatch = if ($sessionCompletedMatches -gt 0) { $totalSw.Elapsed.TotalSeconds / $sessionCompletedMatches } else { 16.0 }
        $etaSec = $afterTotals.ActiveRemaining * $avgPerMatch
        Write-Host ("[Wave {0}] ok={1}/{2} +{3} matches | total={4}/{5} ({6}%) | lr={7} sigma={8} | avg={9:N1}s/match | ETA={10}" -f `
            $WaveIdx, $succeededCount, $waveJobs.Count, $waveActualMatches, $afterTotals.Done, $afterTotals.Target, $pct, $waveLr, $waveSigma, $avgPerMatch, (Format-Duration $etaSec))

        if ($waveActualMatches -gt 0) {
            $consecutiveZeroWaves = 0
        } else {
            $consecutiveZeroWaves++
        }

        if ($consecutiveZeroWaves -ge 3 -and $newlyQuarantined -eq 0 -and $afterTotals.ActiveRemaining -gt 0) {
            throw "Wave $WaveIdx failed: $consecutiveZeroWaves consecutive waves produced zero completed matches with no pairs quarantined."
        }
    }

    $totalSw.Stop()
    $finalTotals = Get-CurriculumTotals
    Write-Host ""
    Write-Host "Curriculum self-play finished: +$sessionCompletedMatches session matches ($($finalTotals.Done)/$($finalTotals.Target) overall) in $(Format-Duration $totalSw.Elapsed.TotalSeconds)."
    Write-Host "  Learned model : $TargetModel"
    Write-Host "  Training log  : $LogCsv"
    Write-Host "  State file    : $StateFile"
    Write-CoverageMatrix
} finally {
    foreach ($p in $activeProcs) {
        if ($p -and -not $p.HasExited) {
            try { $p.Kill() } catch {}
        }
    }
    if (Test-Path $WorkerRoot) {
        Remove-Item -Path $WorkerRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
