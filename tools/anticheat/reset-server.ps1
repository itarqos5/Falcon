# Takes the lab back to a known state: the server is stopped, the world, the logs, Grim's violation history and everything else a
# run leaves behind are deleted, and the settings are put back from tools/anticheat/config. The download cache (Paper's libraries
# and the patched server jar) is kept, so the next start is quick. The server is not started again: start-server.ps1 does that.
#
#   tools\anticheat\reset-server.ps1                    # world, logs and Grim history gone
#   tools\anticheat\reset-server.ps1 -KeepWorld         # keep the world (and the terrain the tests changed)
#   tools\anticheat\reset-server.ps1 -KeepHistory       # keep /grim history from earlier runs
param(
    [int] $RconPort = 25575,
    [string] $Password = 'falconlab',
    [switch] $KeepWorld,
    [switch] $KeepHistory
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$ServerDir = Join-Path $Root 'server'
$ConfigDir = Join-Path $Root 'config'

& (Join-Path $Root 'stop-server.ps1') -RconPort $RconPort -Password $Password -ForceKill

$removed = New-Object System.Collections.Generic.List[string]
function Remove-LabPath {
    param([string] $Path)
    if (Test-Path $Path) {
        Remove-Item -Recurse -Force $Path -ErrorAction SilentlyContinue
        $script:removed.Add($Path)
    }
}

if (-not $KeepWorld) {
    foreach ($world in 'world') { Remove-LabPath (Join-Path $ServerDir $world) }
}
foreach ($file in 'logs\latest.log', 'logs\stdout.log', 'logs\stderr.log', 'usercache.json', 'falcon-server.pid') {
    Remove-Item (Join-Path $ServerDir $file) -Force -ErrorAction SilentlyContinue
}
Get-ChildItem (Join-Path $ServerDir 'logs') -Filter '*.log.gz' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
foreach ($path in 'plugins\bStats', 'plugins\spark') { Remove-LabPath (Join-Path $ServerDir $path) }
if (-not $KeepHistory) { Remove-LabPath (Join-Path $ServerDir 'plugins\GrimAC\data') }

# The settings, put back exactly as the snapshot has them (the port and password are written by start-server.ps1 itself).
Copy-Item -Force (Join-Path $ConfigDir 'server.properties') (Join-Path $ServerDir 'server.properties')
if (Test-Path (Join-Path $ConfigDir 'paper')) {
    Copy-Item -Force (Join-Path $ConfigDir 'paper\paper-global.yml') (Join-Path $ServerDir 'config\paper-global.yml')
    Copy-Item -Force (Join-Path $ConfigDir 'paper\paper-world-defaults.yml') (Join-Path $ServerDir 'config\paper-world-defaults.yml')
}
New-Item -ItemType Directory -Force (Join-Path $ServerDir 'plugins\GrimAC') | Out-Null
Copy-Item -Force (Join-Path $ConfigDir 'grim-config.yml') (Join-Path $ServerDir 'plugins\GrimAC\config.yml')
Copy-Item -Force (Join-Path $ConfigDir 'grim-punishments.yml') (Join-Path $ServerDir 'plugins\GrimAC\punishments.yml')

if ($removed.Count -eq 0) { Write-Host 'the lab was already clean' } else { Write-Host "removed: $($removed -join ', ')" }
Write-Host 'the settings are back from tools\anticheat\config; start-server.ps1 brings it up'
