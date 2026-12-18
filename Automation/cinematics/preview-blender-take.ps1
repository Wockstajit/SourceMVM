[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Blender,
    [Parameter(Mandatory)][string]$Project,
    [Parameter(Mandatory)][string]$Take,
    [Parameter(Mandatory)][string]$Output,
    [Parameter(Mandatory)][int[]]$Tick,
    [ValidateSet('optix','eevee')][string]$Engine = 'optix',
    [ValidateRange(1,75)][int]$Percentage = 75,
    [ValidateRange(1,8)][int]$Samples = 4,
    [ValidateRange(0,86400)][int]$WaitSeconds = 0
)

# Run selected frames sequentially in one process. The in-memory preview is never saved.
$ErrorActionPreference = 'Stop'
$exe = (Get-Item -LiteralPath $Blender).FullName
$file = Get-Item -LiteralPath $Project
$capture = (Get-Item -LiteralPath $Take).FullName
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$scriptPath = Join-Path $PSScriptRoot '..\..\Python\blender\blender_take_compare.py'
if ($file.Extension -ne '.blend' -or -not (Test-Path -LiteralPath (Join-Path $capture 'frames.csv'))) {
    throw 'Choose a Blender project and the corresponding capture folder.'
}
function Get-PreviewBlocker {
    if (Get-Process -Name blender -ErrorAction SilentlyContinue) { return 'Blender is already running.' }
    # Estimate from the packed file and leave room for the OS and GPU transfers.
    $os = Get-CimInstance Win32_OperatingSystem
    $budget = 2GB + 6 * $file.Length
    # Compact packed projects still expand to the same meshes and lighting atlases.
    if ($file.Length -ge 512MB) { $budget = [Math]::Max([long]$budget, [long]11GB) }
    if ($os.FreePhysicalMemory * 1KB -lt $budget -or $os.FreeVirtualMemory * 1KB -lt ($budget + 3GB)) {
        return "Low memory. This project needs about $([math]::Ceiling($budget / 1GB)) GiB of free RAM for a preview."
    }
    $gpu = & nvidia-smi --query-gpu=memory.free,utilization.gpu --format=csv,noheader,nounits | Select-Object -First 1
    if ($LASTEXITCODE -ne 0 -or $gpu -notmatch '^(\d+),\s*(\d+)$') { throw 'Cannot check NVIDIA GPU usage.' }
    if ([int]$Matches[1] * 1MB -lt (2GB + 3 * $file.Length) -or [int]$Matches[2] -gt 50) {
        return 'GPU is busy or has too little free memory for a preview.'
    }
    if (Get-Process -Name blender -ErrorAction SilentlyContinue) { return 'Another Blender instance started.' }
}

$lock = [Threading.Mutex]::new($false, 'Local\SourceMVMBlenderPreview')
$owned = $false
try {
    try { $owned = $lock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $owned = $true }
    if (-not $owned) { throw 'Another SourceMVM preview is active.' }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $ready = 0
    $lastReason = ''
    while ($true) {
        $reason = Get-PreviewBlocker
        if ($reason) {
            $ready = 0
        } else {
            $ready++
            if (-not $WaitSeconds -or $ready -ge 4) { break }
            $reason = 'Checking for 30 seconds of stable resources.'
        }
        $remaining = $WaitSeconds - $timer.Elapsed.TotalSeconds
        if ($remaining -le 0) { throw "$reason No preview was started." }
        if ($lastReason -ne $reason) { Write-Output $reason }
        $lastReason = $reason
        Start-Sleep -Seconds ([Math]::Min(10.0, $remaining))
    }
    & $exe -b --factory-startup -Y -t 4 $file.FullName --python-exit-code 1 --python $scriptPath -- `
        --take $capture --output $destination --ticks @Tick --modes editable "--$Engine" `
        --percentage $Percentage --samples $Samples --texture-limit 1024 --exclusive
    if ($LASTEXITCODE -ne 0) { throw 'Blender preview failed.' }
} finally {
    if ($owned) { $lock.ReleaseMutex() }
    $lock.Dispose()
}
