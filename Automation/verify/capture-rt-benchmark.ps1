[CmdletBinding()]
param(
    [string]$Phase = '00_baseline',
    [string[]]$Modes = @('stock', 'relight_probes'),
    [string[]]$Shots = @('inferno_courtyard', 'inferno_arch'),
    [int]$Port = 29010,
    [string]$OutputDir = 'Automation/output/rt-benchmark',
    [switch]$Launch,
    [switch]$SkipMapLoad,
    [switch]$QuitAfter,
    [string]$CopyToBrainDir = '',
    [string]$CopyToCoordinatorDir = ''
)
# Deterministic 1920x1080 live CS2 benchmark capture harness for the SourceMVM
# Replacement Lighting Renderer (Phases 0..6).
# Uses Automation\launch\launch-offline.ps1 (-insecure, +sv_lan 1, netcon 29010)
# and Automation\verify\capture-clean-frame.ps1 (mirv_streams HUD-free PNG).
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$outAbs = [IO.Path]::GetFullPath((Join-Path $repo $OutputDir))
New-Item -ItemType Directory -Force -Path $outAbs | Out-Null

. (Join-Path $PSScriptRoot 'verify-environment-competitive-maps.ps1') -LibraryOnly -Port $Port -OutputDir $OutputDir
$cleanCaptureScript = Join-Path $PSScriptRoot 'capture-clean-frame.ps1'

# Locked deterministic benchmark shots on de_inferno (exact 1920x1080, mirv_fov 110).
# Every phase (Baseline #0 through Phase 6) shoots these exact coordinates and bot poses.
$ShotSpecs = [ordered]@{
    'inferno_courtyard' = [ordered]@{
        map       = 'de_inferno'
        desc      = 'Cobblestones + archway/doorway + dark window glass + flower planters + frozen CT bot'
        botAimPos = 'setpos 2320 2025 138'
        botAimAng = 'setang 18 190 0'
        camPos    = 'setpos 2380 2020 138'
        camAng    = 'setang 5 196 0'
        expectedEye = @(2380.0, 2020.0, 202.0)
        expectedAng = @(5.0, -164.0)
    }
    'inferno_arch' = [ordered]@{
        map       = 'de_inferno'
        desc      = 'Backlit red-berry & cypress foliage + stone archway shadows + leaded glass + frozen CT bot'
        botAimPos = 'setpos 1350 610 155'
        botAimAng = 'setang 38 118 0'
        camPos    = 'setpos 1380 540 155'
        camAng    = 'setang 2 130 0'
        expectedEye = @(1380.0, 540.0, 219.0)
        expectedAng = @(2.0, 130.0)
    }
    'inferno_cellar' = [ordered]@{
        map       = 'de_inferno'
        desc      = 'Casa Auty indoor wine cellar: arched wood ceiling + warm pendant bulbs + stone alcoves + ceramic floor tiles'
        placeBot  = $false
        camPos    = 'setpos 2350 1390 155'
        camAng    = 'setang 5 -68 0'
        expectedEye = @(2350.0, 1390.0, 219.0)
        expectedAng = @(5.0, -68.0)
    }
    'inferno_viewmodel' = [ordered]@{
        map       = 'de_inferno'
        desc      = 'First-person held weapon + gloves/arms in wet courtyard with frozen CT bot'
        viewmodel = $true
        botAimPos = 'setpos 2320 2025 138'
        botAimAng = 'setang 18 190 0'
        camPos    = 'setpos 2380 2020 138'
        camAng    = 'setang 5 196 0'
        expectedEye = @(2380.0, 2020.0, 202.0)
        expectedAng = @(5.0, -164.0)
    }
}

# Built-in lighting modes. Additional modes (e.g. Phase 0..6 mirv_rt_* debug/full modes)
# can be passed as "name=cmd1;;cmd2" or added directly here as each phase lands.
$ModePresets = @{
    'stock' = @{
        commands = @(
            'mirv_filmmaker environment off',
            'mirv_relight off'
        )
        settleMs = 900
        verifyRelight = 0
        verifyGi = -1
    }
    'relight_probes' = @{
        commands = @(
            'mirv_filmmaker environment bind',
            'mirv_filmmaker environment on',
            'mirv_filmmaker environment climate enabled 1',
            'mirv_filmmaker environment climate relighting 1',
            'mirv_relight on',
            'mirv_relight probecheck 0',
            'mirv_relight shadows 1',
            'mirv_relight ao 1',
            'mirv_relight skyocclusion 1',
            'mirv_relight reflections 1',
            'mirv_relight bounce 1',
            'mirv_relight gi 1'
        )
        settleMs = 2500
        verifyRelight = 1
        verifyGi = 1
    }
}

function Test-NetconAlive {
    try {
        $c = [Net.Sockets.TcpClient]::new()
        $ar = $c.BeginConnect('127.0.0.1', $Port, $null, $null)
        $ok = $ar.AsyncWaitHandle.WaitOne(500)
        if ($ok) { $c.EndConnect($ar) }
        $c.Dispose()
        return $ok
    } catch { return $false }
}

function Ensure-Window1080p {
    $st = Send-Netcon @('mirv_filmmaker window status') 0.25
    if ($st -match 'swapchain\s*:\s*1920x1080') {
        Write-Host '[window] Swapchain already 1920x1080.' -ForegroundColor Green
        return
    }
    [void](Send-Netcon @('mirv_filmmaker window size 1920 1080') 0.35)
    $deadline = (Get-Date).AddSeconds(12)
    while ((Get-Date) -lt $deadline) {
        $st = Send-Netcon @('mirv_filmmaker window status') 0.25
        if ($st -match 'swapchain\s*:\s*1920x1080') {
            Write-Host '[window] Verified 1920x1080 swapchain.' -ForegroundColor Green
            return
        }
        Start-Sleep -Milliseconds 400
    }
    throw "CS2 swapchain did not reach 1920x1080: $(Send-Netcon @('mirv_filmmaker window status') 0.25)"
}

function Ensure-MapReady([string]$Map) {
    $needLoad = -not $SkipMapLoad
    if (-not $needLoad) {
        $st = Send-Netcon @('mirv_filmmaker environment status', 'status') 0.2
        if ($st -notmatch "current='$([regex]::Escape($Map))'" -or $st -notmatch '@ Current\s+:\s+game') {
            $needLoad = $true
        }
    }
    if ($needLoad) {
        Write-Host "[map] Loading $Map..." -ForegroundColor Cyan
        $loaded = $false
        for ($a = 0; $a -lt 3 -and -not $loaded; $a++) {
            [void](Send-Netcon @("map $Map") 0.15)
            try { [void](Wait-Map $Map 90); $loaded = $true } catch { Start-Sleep -Seconds 2 }
        }
        if (-not $loaded) { throw "$Map failed to load." }
        Start-Sleep -Seconds 2
        $joined = $false
        for ($i = 0; $i -lt 15 -and -not $joined; $i++) {
            $r = Send-Netcon @('sv_cheats 1', 'mp_team_intro_time 0', 'jointeam 3 1', 'getpos') 0.2
            $m = [regex]::Match($r, 'setpos\s+(-?[0-9.]+)\s+(-?[0-9.]+)\s+(-?[0-9.]+);setang')
            if ($m.Success -and ([math]::Abs([double]$m.Groups[1].Value) + [math]::Abs([double]$m.Groups[2].Value) -gt 1)) {
                $joined = $true
            } else { Start-Sleep -Seconds 1 }
        }
        if (-not $joined) { throw "Could not join team on $Map." }
        [void](Send-Netcon @('exec dev') 0.2)
        Start-Sleep -Seconds 4
    }

    # Deterministic clean HUD-free offline scene with one frozen standing CT bot.
    # End warmup FIRST and let the round restart settle so `MATCH START` clears and CS2 doesn't reset noclip/bots!
    [void](Send-Netcon @(
        'sv_cheats 1',
        'mp_freezetime 0',
        'mp_warmup_end',
        'mp_roundtime 60',
        'mp_roundtime_defuse 60',
        'mp_ignore_round_win_conditions 1',
        'mp_limitteams 0',
        'mp_autoteambalance 0',
        'mp_friendlyfire 0'
    ) 0.15)
    if ($needLoad) { Start-Sleep -Milliseconds 3000 }

    [void](Send-Netcon @(
        'r_show_build_info 0',
        'cl_hud_telemetry_frametime_show 0',
        'cl_hud_telemetry_ping_show 0',
        'cl_drawhud 0',
        'r_drawviewmodel 0',
        'mirv_filmmaker hud off',
        'bot_kick',
        'bot_quota 0',
        'bot_stop 1',
        'bot_dont_shoot 1',
        'bot_zombie 1'
    ) 0.15)
    Start-Sleep -Milliseconds 500
    [void](Send-Netcon @('bot_add_ct') 0.15)
    # NOTE: In CS2 `noclip` is a toggle (even `noclip 1` toggles OFF if already ON!).
    # Always inspect the netcon reply (`noclip ON` / `noclip OFF`) and re-toggle if OFF.
    $ncReply = Send-Netcon @('noclip') 0.25 'noclip\s+(ON|OFF)'
    if ($ncReply -match 'noclip\s+OFF') {
        [void](Send-Netcon @('noclip') 0.25 'noclip\s+ON')
    }
    Start-Sleep -Milliseconds 900
    Ensure-Window1080p
}

try {
    if (-not (Test-NetconAlive)) {
        if (-not $Launch) {
            throw "CS2 is not listening on netcon port $Port. Launch CS2 or pass -Launch."
        }
        Write-Host '[launch] Starting offline CS2 via Automation\launch\launch-offline.ps1...' -ForegroundColor Cyan
        $launchLog = Join-Path $outAbs 'launch.log'
        $cmd = "chcp 1252 >nul && cd /d `"$repo`" && powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$repo\Automation\launch\launch-offline.ps1`""
        $proc = Start-Process cmd.exe -ArgumentList '/c', $cmd -RedirectStandardOutput $launchLog -RedirectStandardError "$launchLog.err" -PassThru -WindowStyle Hidden
        $null = $proc.Handle
        if (-not $proc.WaitForExit(180000)) { throw 'launch-offline.ps1 timed out after 180s.' }
        if ($proc.ExitCode -ne 0) { throw "launch-offline.ps1 failed (exit $($proc.ExitCode)). See $launchLog" }
    }

    $manifest = [Collections.Generic.List[object]]::new()
    $loadedMap = ''
    foreach ($shotName in $Shots) {
        if (-not $ShotSpecs.Contains($shotName)) { throw "Unknown shot '$shotName'. Valid: $($ShotSpecs.Keys -join ', ')" }
        $spec = $ShotSpecs[$shotName]
        if ($loadedMap -ne $spec.map) {
            Ensure-MapReady $spec.map
            $loadedMap = $spec.map
        }

        # Place frozen bot deterministically when requested, then snap camera to locked pose.
        $doBot = -not ($spec.Contains('placeBot') -and -not $spec.placeBot)
        if ($doBot) {
            [void](Send-Netcon @($spec.botAimPos, $spec.botAimAng) 0.15)
            Start-Sleep -Milliseconds 350
            [void](Send-Netcon @('bot_place') 0.15)
            Start-Sleep -Milliseconds 350
        }
        $vmVal = if ($spec.Contains('viewmodel') -and $spec.viewmodel) { '1' } else { '0' }
        $camCmds = @($spec.camPos, $spec.camAng, 'cl_drawhud 0', "r_drawviewmodel $vmVal", 'mirv_filmmaker hud off')
        if ($vmVal -eq '1') { $camCmds += 'slot1' }
        [void](Send-Netcon $camCmds 0.15)
        Start-Sleep -Milliseconds 700
        $poseReply = Send-Netcon @('getpos') 0.25 'setpos\s+.*;setang'
        $poseLine = ([regex]::Match($poseReply, 'setpos[^\r\n]+')).Value
        Write-Host ("[shot:{0}] {1}" -f $shotName, $poseLine) -ForegroundColor Cyan

        foreach ($modeEntry in $Modes) {
            $modeName = $modeEntry
            $modeCmds = @()
            $settleMs = 900
            $verifyRelight = -1
            $verifyGi = -1
            if ($modeEntry -match '^([^=]+)=(.+)$') {
                $modeName = $Matches[1].Trim()
                $modeCmds = @($Matches[2] -split ';;' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
            } elseif ($ModePresets.ContainsKey($modeName)) {
                $preset = $ModePresets[$modeName]
                $modeCmds = $preset.commands
                $settleMs = $preset.settleMs
                $verifyRelight = $preset.verifyRelight
                $verifyGi = $preset.verifyGi
            } else {
                throw "Unknown mode '$modeEntry'. Known presets: $($ModePresets.Keys -join ', ') or pass 'name=cmd1;;cmd2'."
            }

            if ($modeCmds.Count) {
                [void](Send-Netcon $modeCmds 0.2)
            }
            if ($verifyRelight -eq 1) {
                Wait-MapLighting $spec.map 120
                [void](Send-Netcon @('mirv_relight on', 'mirv_relight gi 1') 0.25 '  reflections=')
            }
            Start-Sleep -Milliseconds $settleMs
            if ($verifyRelight -ge 0) {
                [void](Assert-RelightState $spec.map $verifyRelight $verifyGi)
            }

            # Canonical output filename:
            # For primary shot inferno_courtyard: <Phase>_<modeName>.png (e.g. 00_baseline_stock.png)
            # For secondary shots: <Phase>_<shotName>_<modeName>.png (e.g. 00_baseline_inferno_arch_stock.png)
            $stem = if ($shotName -eq 'inferno_courtyard') { "${Phase}_${modeName}" } else { "${Phase}_${shotName}_${modeName}" }
            $rawName = $stem
            & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $cleanCaptureScript `
                -Name $rawName -OutputDir $OutputDir -Port $Port
            if ($LASTEXITCODE -ne 0) { throw "capture-clean-frame.ps1 failed for $stem" }

            $capturedPath = Join-Path $outAbs "frame-$rawName.png"
            $finalPath = Join-Path $outAbs "$stem.png"
            if (Test-Path -LiteralPath $finalPath) { Remove-Item -LiteralPath $finalPath -Force }
            Move-Item -LiteralPath $capturedPath -Destination $finalPath -Force

            # Hard verify exact 1920x1080 dimensions
            $bmp = [Drawing.Bitmap]::FromFile($finalPath)
            $w = $bmp.Width; $h = $bmp.Height
            $bmp.Dispose()
            if ($w -ne 1920 -or $h -ne 1080) {
                throw "Captured frame $finalPath is ${w}x${h}, expected 1920x1080!"
            }

            $copies = @()
            foreach ($destDir in @($CopyToBrainDir, $CopyToCoordinatorDir)) {
                if (-not [string]::IsNullOrWhiteSpace($destDir)) {
                    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
                    $destFile = Join-Path $destDir "$stem.png"
                    Copy-Item -LiteralPath $finalPath -Destination $destFile -Force
                    $copies += $destFile
                }
            }
            Write-Host ("[ok] {0} ({1}x{2})" -f $finalPath, $w, $h) -ForegroundColor Green
            $manifest.Add([ordered]@{
                shot = $shotName
                mode = $modeName
                map = $spec.map
                pose = $poseLine
                file = $finalPath
                width = $w
                height = $h
                copies = $copies
            })
        }
    }

    $manifestPath = Join-Path $outAbs "${Phase}_manifest.json"
    $manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    Write-Host "[done] Manifest written to $manifestPath" -ForegroundColor Green
} finally {
    if ($QuitAfter) {
        Write-Host '[quit] Closing CS2 cleanly over netcon...'
        try { [void](Send-Netcon @('mvm_debug stop', 'quit') 0.3) } catch { }
        for ($t = 0; $t -lt 30 -and (Get-Process -Name cs2 -ErrorAction SilentlyContinue); $t++) { Start-Sleep -Seconds 1 }
    }
}
