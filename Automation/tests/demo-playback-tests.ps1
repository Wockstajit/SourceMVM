$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'lib\DemoPlayback.ps1')

function Assert-PlaybackError([scriptblock]$Action, [string]$Pattern) {
    try { & $Action } catch {
        if ($_.Exception.Message -match $Pattern) { return }
        throw
    }
    throw "Expected an error matching $Pattern"
}

$fixture = [IO.Path]::GetTempFileName()
try {
    foreach ($entry in @{13947='unsupported'; 13948='upgrade'; 14141='upgrade'; 14142='check'; 14171='check'; 14172='play'}.GetEnumerator()) {
        $version = $entry.Key
        # PBDEMS2 header with an unrelated string field before the protocol.
        [byte[]]$header = [Text.Encoding]::ASCII.GetBytes('PBDEMS2') + ([byte[]]::new(9)) +
            @(1, 255, 255, 255, 255, 15, 6, 10, 1, 65, 16, (128 -bor ($version -band 127)), ($version -shr 7))
        [IO.File]::WriteAllBytes($fixture, $header)
        $actual = Get-DemoProtocol $fixture
        if ($actual -ne $version) { throw "Wrong protocol for $version" }
        if ($entry.Value -eq 'unsupported') {
            Assert-PlaybackError { Get-PlaybackAction $actual } 'predates'
        } elseif ((Get-PlaybackAction $actual) -ne $entry.Value) {
            throw "Wrong playback action for $version"
        } elseif ($entry.Value -eq 'play' -and (Resolve-PlaybackDemo $fixture '' '') -ne $fixture) {
            throw 'A current demo should keep its original path.'
        }
    }
    $project = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
    $demo = Join-Path $project 'game\csgo\replays\test.dem'
    if ((Get-PlaydemoArgument $demo $project) -ne 'replays/test') { throw 'Bad replay path' }
    $header[22] = 5
    [IO.File]::WriteAllBytes($fixture, $header)
    Assert-PlaybackError { Get-DemoProtocol $fixture } 'Invalid CS2 network protocol'
    [IO.File]::WriteAllBytes($fixture, [Text.Encoding]::ASCII.GetBytes('HL2DEMO' + [char]0))
    Assert-PlaybackError { Get-DemoProtocol $fixture } 'port picker'
    Write-Output 'Demo playback tests passed.'
} finally {
    [IO.File]::Delete($fixture)
}
