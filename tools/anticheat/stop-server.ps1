# Stops the lab server and leaves nothing running. It asks the server itself (RCON "stop"), which is what saves the world; only
# when that does not work within -TimeoutSeconds does it end the process, and only the process this lab started (the PID in
# server\falcon-server.pid, or with -ForceKill a Java process whose command line names the lab's own Paper jar). It never looks at
# any other Java process: the user's game and another server are not this script's business.
#
#   tools\anticheat\stop-server.ps1
#   tools\anticheat\stop-server.ps1 -ForceKill        # if the server is wedged (the world may not be saved)
param(
    [int] $RconPort = 25575,
    [string] $Password = 'falconlab',
    [int] $TimeoutSeconds = 45,
    [switch] $ForceKill,
    [switch] $Quiet
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$ServerDir = Join-Path $Root 'server'
$PidFile = Join-Path $ServerDir 'falcon-server.pid'
. (Join-Path $Root 'rcon.ps1')

function Test-Port {
    param([int] $Number, [string] $HostName = '127.0.0.1')
    $client = New-Object System.Net.Sockets.TcpClient
    try {
        $task = $client.ConnectAsync($HostName, $Number)
        return ($task.Wait(400) -and $client.Connected)
    } catch {
        return $false
    } finally {
        $client.Dispose()
    }
}

$process = $null
if (Test-Path $PidFile) {
    $recorded = 0
    if ([int]::TryParse((Get-Content $PidFile -Raw).Trim(), [ref] $recorded)) {
        $process = Get-Process -Id $recorded -ErrorAction SilentlyContinue
    }
    if ($process -and $process.ProcessName -ne 'java') { $process = $null }
}
if (-not $process -and $ForceKill) {
    # The lab's jar name is its own ("paper-26.3-273.jar"); another server on this PC uses another jar, so this cannot find it.
    $found = Get-CimInstance Win32_Process -Filter "Name='java.exe' OR Name='javaw.exe'" |
        Where-Object { $_.CommandLine -and $_.CommandLine -match 'paper-26\.3-273\.jar' }
    if ($found) {
        if (@($found).Count -gt 1) { throw "more than one process runs the lab's jar: $((@($found) | ForEach-Object ProcessId) -join ', '); not guessing" }
        $process = Get-Process -Id (@($found)[0].ProcessId) -ErrorAction SilentlyContinue
    }
}
if (-not $process) {
    if (Test-Port $RconPort) {
        throw "RCON answers on $RconPort but no PID was recorded: something else is running there; nothing was stopped"
    }
    if (-not $Quiet) { Write-Host 'the lab server is not running' }
    Remove-Item $PidFile -ErrorAction SilentlyContinue
    return
}

$pidNumber = $process.Id
if (-not $Quiet) { Write-Host "stopping PID $pidNumber" }
$asked = $false
try {
    $null = Invoke-Rcon -Command 'stop' -Port $RconPort -Password $Password -TimeoutMs 3000
    $asked = $true
} catch {
    if (-not $Quiet) { Write-Host "RCON could not ask the server to stop ($($_.Exception.Message))" }
}
if ($asked) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline -and -not $process.HasExited) { Start-Sleep -Milliseconds 300 }
}
if (-not $process.HasExited) {
    if (-not $ForceKill) {
        throw "PID $pidNumber is still running after ${TimeoutSeconds}s; run again with -ForceKill (the world may lose its last autosave)"
    }
    if (-not $Quiet) { Write-Host "ending PID $pidNumber" }
    Stop-Process -Id $pidNumber -Force -ErrorAction SilentlyContinue
    $process.WaitForExit(15000) | Out-Null
}
Remove-Item $PidFile -ErrorAction SilentlyContinue
if (-not $Quiet) { Write-Host 'the lab server is stopped' }
