param(
    [int]$Matches = 20,
    [int]$Ticks = 5400,
    [ValidateSet("all", "turf", "zones", "tower", "rainmaker")]
    [string]$Rule = "all",
    [string]$Stage = "all",
    [double]$LearningRate = 0.06,
    [double]$Sigma = 0.08,
    [ValidateRange(1, 8)]
    [int]$Workers = 1,
    [int]$BatchMatches = 4,
    [int]$SeedBase = 1000,
    [int]$StartIndex = 0,
    [int]$MatchTimeoutSec = 0,
    [switch]$Watch,
    [string]$SplatoonExe = "",
    [string]$ModsDir = "",
    [string]$LogCsv = "",
    [string]$AiToolExe = ""
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$GameDir = Join-Path (Split-Path -Parent $RepoRoot) "Game"

if ([string]::IsNullOrWhiteSpace($SplatoonExe)) {
    if ($Watch) {
        $cand = Join-Path $GameDir "Splatoon-headless.exe"
        if (Test-Path $cand) { $SplatoonExe = $cand } else { $SplatoonExe = Join-Path $GameDir "Splatoon-modapi.exe" }
    } else {
        $SplatoonExe = Join-Path $GameDir "Splatoon-headless.exe"
    }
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

$ArgsList = @("--fast-tick")
if (-not $Watch) {
    $ArgsList = @("--headless", "--fast-tick")
}

$EffectiveTimeoutSec = $MatchTimeoutSec
if ($EffectiveTimeoutSec -le 0) {
    $EffectiveTimeoutSec = [Math]::Max(180, [int][Math]::Ceiling($Ticks / 20.0))
}

if ($Workers -gt 1) {
    $osInfo = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
    if ($osInfo -and $osInfo.FreeVirtualMemory) {
        $freeVirtGb = [double]$osInfo.FreeVirtualMemory / 1MB
        $maxSafe = [Math]::Max(1, [int][Math]::Floor(($freeVirtGb - 1.5) / 2.5))
        if ($Workers -gt $maxSafe) {
            Write-Warning ("Only {0:N2} GB free virtual commit memory available; capping -Workers from {1} to {2} to prevent commit exhaustion (-1073740791)." -f $freeVirtGb, $Workers, $maxSafe)
            $Workers = $maxSafe
        }
    }
}

if ($Workers -le 1) {
    $env:OFFLINE_BATTLE_SELFPLAY = "1"
    $env:OFFLINE_BATTLE_SELFPLAY_MATCHES = "$Matches"
    $env:OFFLINE_BATTLE_SELFPLAY_TICKS = "$Ticks"
    $env:OFFLINE_BATTLE_SELFPLAY_RULE = $Rule
    $env:OFFLINE_BATTLE_SELFPLAY_STAGE = $Stage
    $env:OFFLINE_BATTLE_SELFPLAY_LR = "$LearningRate"
    $env:OFFLINE_BATTLE_SELFPLAY_SIGMA = "$Sigma"
    $env:OFFLINE_BATTLE_SELFPLAY_SEED = "$SeedBase"
    $env:OFFLINE_BATTLE_SELFPLAY_START_IDX = "$StartIndex"
    $env:OFFLINE_BATTLE_SELFPLAY_LOG = $LogCsv
    if (-not [string]::IsNullOrWhiteSpace($ModsDir)) {
        $env:RBREW_MODS_DIR = $EffectiveModsDir
    }

    Write-Host "Starting SplatPC Offline Battle Fast Self-Play:"
    Write-Host "  Executable : $SplatoonExe $($ArgsList -join ' ')"
    Write-Host "  Mods Dir   : $EffectiveModsDir"
    Write-Host "  Matches    : $Matches | Ticks/Match: $Ticks | Rule: $Rule | Stage: $Stage"
    Write-Host "  ES Params  : lr=$LearningRate sigma=$Sigma seed=$SeedBase"
    Write-Host ""

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $SplatoonExe
    $psi.Arguments = ($ArgsList -join " ")
    $psi.WorkingDirectory = $ExeDir
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = (-not $Watch)
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    if (-not $Watch) {
        $psi.EnvironmentVariables["RBREW_TRANSLATION_PRELOAD"] = "0"
        $psi.EnvironmentVariables["RBREW_SHADER_WARMUP"] = "0"
    }

    $proc = New-Object System.Diagnostics.Process
    $proc.StartInfo = $psi
    [void]$proc.Start()
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    try {
        while (-not $proc.HasExited) {
            Start-Sleep -Milliseconds 500
        }
    } finally {
        if (-not $proc.HasExited) {
            try { $proc.Kill() } catch {}
        }
    }
    $sw.Stop()
    $exitCode = $proc.ExitCode

    $outText = $outTask.GetAwaiter().GetResult()
    $errText = $errTask.GetAwaiter().GetResult()
    if (-not [string]::IsNullOrWhiteSpace($outText)) { Write-Host $outText }
    if (-not [string]::IsNullOrWhiteSpace($errText)) { [Console]::Error.WriteLine($errText) }

    $elapsedSec = [Math]::Max(0.01, $sw.Elapsed.TotalSeconds)
    $effTps = [Math]::Round(($Matches * $Ticks) / $elapsedSec, 1)
    Write-Host ""
    Write-Host "Self-play run exited with code $exitCode in $([Math]::Round($elapsedSec, 2))s (~$effTps effective tps)."
    Write-Host "  Learned model : $TargetModel"
    Write-Host "  Training log  : $LogCsv"
    exit $exitCode
}

if ($Watch) {
    Write-Warning "-Watch is ignored when -Workers > 1; parallel workers always run --headless --fast-tick."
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
        Copy-Item -Path $fallbackDll -Destination $DllPath -Force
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
if ($BatchMatches -lt 1) { $BatchMatches = 1 }

function Start-SelfPlayWorker {
    param(
        [int]$Index,
        [int]$WorkerMatches,
        [string]$WorkerDir,
        [string]$SaveDir,
        [string]$BaseModelPath,
        [bool]$HasBaseModel,
        [int]$WorkerSeed,
        [int]$WorkerStartIdx,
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
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_RULE"] = $Rule
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_STAGE"] = $Stage
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_LR"] = "$LearningRate"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_SIGMA"] = "$Sigma"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_SEED"] = "$WorkerSeed"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_START_IDX"] = "$WorkerStartIdx"
    $psi.EnvironmentVariables["OFFLINE_BATTLE_SELFPLAY_LOG"] = $wCsv

    $proc = New-Object System.Diagnostics.Process
    $proc.StartInfo = $psi
    [void]$proc.Start()
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()

    return [PSCustomObject]@{
        Index           = $Index
        Matches         = $WorkerMatches
        Seed            = $WorkerSeed
        StartIdx        = $WorkerStartIdx
        Retries         = $Retries
        Dir             = $WorkerDir
        Mods            = $wMods
        Csv             = $wCsv
        Proc            = $proc
        OutTask         = $outTask
        ErrTask         = $errTask
        ReportedRows    = 1
        LastProgressUtc = [DateTime]::UtcNow
        Finalized       = $false
        Succeeded       = $false
        TimedOut        = $false
    }
}

$WorkerRoot = Join-Path ([System.IO.Path]::GetTempPath()) "splatpc_sp_workers_$PID"
New-Item -ItemType Directory -Path $WorkerRoot -Force | Out-Null

Write-Host "Starting Parallel Batched Self-Play ($Workers workers):"
Write-Host "  Executable : $SplatoonExe --headless --fast-tick"
Write-Host "  AI Tool    : $AiToolExe"
Write-Host "  Mods Dir   : $EffectiveModsDir"
Write-Host "  VK Cache   : $VkCacheDir (RBREW_VK_CACHE_READONLY=1)"
Write-Host "  Matches    : $Matches total (batch/worker=$BatchMatches) | Ticks/Match: $Ticks | Rule: $Rule | Stage: $Stage | StallTimeout: ${EffectiveTimeoutSec}s"
Write-Host ""

$totalSw = [System.Diagnostics.Stopwatch]::StartNew()
$csvHeaderWritten = (Test-Path $LogCsv) -and ((Get-Item $LogCsv).Length -gt 0)
$activeProcs = @()

try {
    # Pre-seed isolated save dirs once per worker slot
    $WorkerSaveDirs = @()
    for ($w = 0; $w -lt $Workers; $w++) {
        $sdir = Join-Path $WorkerRoot "save_w$w"
        New-Item -ItemType Directory -Path $sdir -Force | Out-Null
        if (Test-Path $BaseSaveDir) {
            Copy-Item -Path (Join-Path $BaseSaveDir "*") -Destination $sdir -Recurse -Force
        }
        $WorkerSaveDirs += $sdir
    }

    $completedMatches = 0
    $nextMatchIdx = $StartIndex
    $waveIdx = 0
    while ($completedMatches -lt $Matches) {
        $waveIdx++
        $remaining = $Matches - $completedMatches
        $activeWorkers = [Math]::Min($Workers, $remaining)
        $maxWaveMatches = $activeWorkers * $BatchMatches
        $waveTarget = [Math]::Min($remaining, $maxWaveMatches)

        $baseQuota = [int][Math]::Floor($waveTarget / $activeWorkers)
        $extraQuota = $waveTarget % $activeWorkers

        $waveDir = Join-Path $WorkerRoot "wave_$waveIdx"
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
        for ($i = 0; $i -lt $activeWorkers; $i++) {
            $wMatches = $baseQuota
            if ($i -lt $extraQuota) { $wMatches++ }
            if ($wMatches -le 0) { continue }

            if ($i -gt 0) {
                Start-Sleep -Milliseconds 1000
            }

            $wDir = Join-Path $waveDir "w$i"
            $wSeed = $SeedBase + ($waveIdx - 1) * 100 + $i
            $workerStartIdx = $nextMatchIdx
            $nextMatchIdx += $wMatches
            $workerObj = Start-SelfPlayWorker -Index $i -WorkerMatches $wMatches -WorkerDir $wDir -SaveDir $WorkerSaveDirs[$i] -BaseModelPath $waveBaseModel -HasBaseModel $hasBase -WorkerSeed $wSeed -WorkerStartIdx $workerStartIdx -Retries 0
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
                                Write-Host ("  [Wave {0} | w{1}] match {2}/{3} stage={4} {5} ({6} tps, alpha={7} bravo={8})" -f $waveIdx, $w.Index, $cols[0], $w.Matches, $cols[1], $cols[2], ([Math]::Round([double]$cols[5], 1)), ([Math]::Round([double]$cols[7], 1)), ([Math]::Round([double]$cols[8], 1)))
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
                        Write-Warning ("[Wave {0} | w{1}] stalled > {2}s with no match progress; terminating worker." -f $waveIdx, $w.Index, $EffectiveTimeoutSec)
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
                        $tail = ($errText -split "`r?`n" | Select-Object -Last 15) -join "`n"
                        Write-Warning ("[Wave {0} | w{1}] failed (exit={2}, timeout={3}). Stderr tail:`n{4}" -f $waveIdx, $w.Index, $w.Proc.ExitCode, $w.TimedOut, $tail)
                        if ($w.Retries -lt 1) {
                            $retryNum = $w.Retries + 1
                            $retryDir = Join-Path $waveDir ("w{0}_retry{1}" -f $w.Index, $retryNum)
                            $retrySeed = $w.Seed + 50
                            Write-Host ("  [Wave {0} | w{1}] retrying worker (attempt {2}, seed={3})..." -f $waveIdx, $w.Index, $retryNum, $retrySeed)
                            $retryObj = Start-SelfPlayWorker -Index $w.Index -WorkerMatches $w.Matches -WorkerDir $retryDir -SaveDir $WorkerSaveDirs[$w.Index] -BaseModelPath $waveBaseModel -HasBaseModel $hasBase -WorkerSeed $retrySeed -WorkerStartIdx $w.StartIdx -Retries $retryNum
                            $newRetries += $retryObj
                            $activeProcs += $retryObj.Proc
                            $allDone = $false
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

        $workerModels = @()
        $waveActualMatches = 0
        $succeededCount = 0
        foreach ($w in $procs) {
            if (-not $w.Succeeded) { continue }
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
            if ($rowsDone -gt 0) {
                $waveActualMatches += $rowsDone
            } else {
                $waveActualMatches += $w.Matches
            }
            $succeededCount++
        }

        if ($workerModels.Count -eq 0) {
            throw "Wave $waveIdx failed: zero workers produced a trained model."
        }

        $mergeArgs = @("merge-models") + $workerModels + @("-o", $TargetModel)
        if ($hasBase) {
            $mergeArgs += @("--base", $waveBaseModel)
            if ($workerModels.Count -gt 1) {
                $mergeArgs += "--es-batch"
            }
        }
        $mergeOut = & $AiToolExe @mergeArgs 2>&1
        if ($LASTEXITCODE -ne 0) {
            throw "merge-models failed in wave $waveIdx (exit $LASTEXITCODE): $mergeOut"
        }

        $completedMatches += $waveActualMatches
        $waveSec = [Math]::Max(0.01, $waveSw.Elapsed.TotalSeconds)
        $waveTps = [Math]::Round(($waveActualMatches * $Ticks) / $waveSec, 1)
        Write-Host ("[Wave {0}] ok_workers={1} matches={2} total={3}/{4} elapsed={5:N2}s aggregate_tps={6}" -f $waveIdx, $succeededCount, $waveActualMatches, $completedMatches, $Matches, $waveSec, $waveTps)
    }

    $totalSw.Stop()
    $totalSec = [Math]::Max(0.01, $totalSw.Elapsed.TotalSeconds)
    $totalTps = [Math]::Round(($completedMatches * $Ticks) / $totalSec, 1)
    Write-Host ""
    Write-Host "Parallel self-play completed: $completedMatches matches in $([Math]::Round($totalSec, 2))s (~$totalTps aggregate tps)."
    Write-Host "  Learned model : $TargetModel"
    Write-Host "  Training log  : $LogCsv"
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
