# Starts the anticheat lab: a Paper 26.3 server with GrimAC on 127.0.0.1, hidden, small (a flat world, four chunks of view, no
# mobs or nether, a 1 GB heap, low process priority), and leaves it running for a client to join. Everything it needs is put in
# place first: the Paper jar and the Grim jar (downloaded and checked against their SHA-256 when missing), the settings in
# tools/anticheat/config, and the world spawn at 0,1,0 (the flat world's grass is y=0). It refuses to start a second copy, and it
# refuses to start if something else already listens on the port.
#
#   tools\anticheat\start-server.ps1                          # start on 25565, RCON 25575
#   tools\anticheat\start-server.ps1 -Port 25566 -RconPort 25576
#   tools\anticheat\start-server.ps1 -Memory 1536M             # a bigger heap (the default 1024M is the low-RAM setting)
#
# It prints the PID, the log, and Grim's version once the server says "Done". Stop it with tools\anticheat\stop-server.ps1.
param(
    [int] $Port = 25565,
    [int] $RconPort = 25575,
    [string] $Password = 'falconlab',
    [string] $Java = '',
    [string] $Memory = '1024M',
    [int] $ReadyTimeoutSeconds = 240,
    [switch] $NoDownload
)
$ErrorActionPreference = 'Stop'

# What the lab is: pinned builds, with the hashes the download is checked against (the Paper one is the SHA-256 the PaperMC API
# gives for build 273 of 26.3; the Grim one is the file the Grim project published for 2.3.75-2168f82).
$PaperName = 'paper-26.3-273.jar'
$PaperUrl = 'https://fill-data.papermc.io/v1/objects/2279e4e07120679c8847eee24565b37494b8189b7fd9f33767a3757f2f041364/paper-26.3-273.jar'
$PaperSha = '2279e4e07120679c8847eee24565b37494b8189b7fd9f33767a3757f2f041364'
$GrimName = 'GrimAC.jar'
# Two places the same build can be had from: Modrinth's CDN (whose links stopped answering on 2026-12-12, so it is tried first and
# its failure is not fatal), and GitHub's CI artifact through nightly.link, which was checked to hold the same jar byte for byte
# (SHA-256 below). The artifact expires after 90 days; if both are gone, take any newer Grim bukkit build and put its SHA-256 here.
$GrimUrls = @(
    'https://cdn.modrinth.com/data/LJNGWSVH/versions/U78MQ1Y4/grimac-bukkit-2.3.75-2168f82.jar',
    'https://nightly.link/GrimAnticheat/Grim/actions/runs/48730104604/grimac-bukkit.zip'
)
$GrimSha = '8f29f5a358c5a9dc283152a6d42540576df495f8cb91cf210351057b1aff0e47'

$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$ServerDir = Join-Path $Root 'server'
$ConfigDir = Join-Path $Root 'config'
$PidFile = Join-Path $ServerDir 'falcon-server.pid'
$LogFile = Join-Path $ServerDir 'logs\latest.log'
. (Join-Path $Root 'rcon.ps1')

function Get-JavaVersion {
    # `java -version` writes its version line to stderr, and PowerShell 5.1 turns a native command's stderr into an error record
    # (and a non-zero $?), so the line is taken from a file instead.
    param([string] $Exe)
    $out = [IO.Path]::GetTempFileName()
    $err = [IO.Path]::GetTempFileName()
    try {
        $process = Start-Process -FilePath $Exe -ArgumentList '-version' -PassThru -WindowStyle Hidden -RedirectStandardOutput $out -RedirectStandardError $err
        $process.WaitForExit(10000) | Out-Null
        $text = (Get-Content $out -Raw -ErrorAction SilentlyContinue) + (Get-Content $err -Raw -ErrorAction SilentlyContinue)
        if ($text -match 'version "(\d+)') { return [pscustomobject]@{ Major = [int]$matches[1]; Text = $text.Trim().Split("`n")[0].Trim() } }
    } finally {
        Remove-Item $out, $err -ErrorAction SilentlyContinue
    }
    return [pscustomobject]@{ Major = 0; Text = 'unknown version' }
}

function Resolve-Java {
    # Paper 26.3 needs Java 25 or newer. JAVA_HOME on this PC is an older JDK, so every candidate is asked its version and the
    # first one that is new enough is the one the server runs on.
    param([string] $Given)
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Given) { $candidates.Add($Given) }
    if ($env:JAVA_HOME) { $candidates.Add((Join-Path $env:JAVA_HOME 'bin\java.exe')) }
    $candidates.Add('C:\Program Files\Java\jdk-25\bin\java.exe')
    Get-ChildItem 'C:\Program Files\Java' -Directory -ErrorAction SilentlyContinue | ForEach-Object {
        $candidate = Join-Path $_.FullName 'bin\java.exe'
        if (Test-Path $candidate) { $candidates.Add($candidate) }
    }
    $onPath = Get-Command java.exe -ErrorAction SilentlyContinue
    if ($onPath) { $candidates.Add($onPath.Source) }
    $seen = @{}
    $tooOld = New-Object System.Collections.Generic.List[string]
    foreach ($candidate in $candidates) {
        if (-not (Test-Path $candidate)) { continue }
        $full = (Resolve-Path $candidate).Path
        if ($seen.ContainsKey($full)) { continue }
        $seen[$full] = $true
        $version = Get-JavaVersion $full
        if ($version.Major -ge 25) { return [pscustomobject]@{ Exe = $full; Version = $version.Text } }
        $tooOld.Add("$full ($($version.Text))")
    }
    $found = if ($tooOld.Count -gt 0) { " (seen: $($tooOld -join '; '))" } else { '' }
    throw "no Java 25 or newer found$found; pass -Java <path to a jdk-25 java.exe>"
}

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

function Get-FileSha {
    param([string] $Path)
    return (Get-FileHash -Algorithm SHA256 -Path $Path).Hash.ToLowerInvariant()
}

function Get-Resource {
    # One file under $Path, from the first of $Urls that answers. A URL may be a zip of the jar (GitHub's artifacts are), which is
    # opened here; either way the bytes are checked against $Sha before they are used, so the lab runs the build it names.
    param([string] $Path, [string[]] $Urls, [string] $Sha, [string] $What)
    if ((Test-Path $Path) -and ((Get-Item $Path).Length -gt 1MB)) {
        $actual = Get-FileSha $Path
        if ($actual -eq $Sha) { return }
        Write-Host "$What at $Path does not match its SHA-256 ($actual): fetching it again"
    }
    if ($NoDownload) { throw "$What is missing from $Path and -NoDownload was given (it is at $($Urls -join ', '))" }
    $temp = "$Path.part"
    foreach ($url in $Urls) {
        Write-Host "downloading $What from $url"
        Remove-Item $temp, "$Path.unpack" -Recurse -Force -ErrorAction SilentlyContinue
        try {
            Invoke-WebRequest -Uri $url -OutFile $temp -UseBasicParsing -TimeoutSec 600
        } catch {
            Write-Host "  could not be fetched: $($_.Exception.Message)"
            continue
        }
        $file = $temp
        $stream = [IO.File]::OpenRead($temp)
        try {
            $magic = New-Object byte[] 2
            $null = $stream.Read($magic, 0, 2)
        } finally {
            $stream.Dispose()
        }
        if ($magic[0] -eq 0x50 -and $magic[1] -eq 0x4B) {  # "PK": a zip, as GitHub's artifact download is
            try {
                # (Expand-Archive only takes a file whose name ends in .zip)
                Copy-Item -Force $temp "$Path.zip"
                Expand-Archive -LiteralPath "$Path.zip" -DestinationPath "$Path.unpack" -Force
                $file = Get-ChildItem "$Path.unpack" -Filter '*.jar' -Recurse | Select-Object -First 1 | ForEach-Object { $_.FullName }
                if (-not $file) { throw 'the zip holds no jar' }
            } catch {
                Write-Host "  could not be opened: $($_.Exception.Message)"
                Remove-Item "$Path.zip" -Force -ErrorAction SilentlyContinue
                continue
            }
            Remove-Item "$Path.zip" -Force -ErrorAction SilentlyContinue
        }
        $actual = Get-FileSha $file
        if ($actual -ne $Sha) {
            Write-Host "  came down with SHA-256 $actual, not $Sha (the build has moved; update this script)"
            continue
        }
        Move-Item -Force $file $Path
        Remove-Item $temp, "$Path.unpack" -Recurse -Force -ErrorAction SilentlyContinue
        return
    }
    throw "$What could not be fetched from any of: $($Urls -join ', ')"
}

# --- the files -----------------------------------------------------------------------------------------------------------
New-Item -ItemType Directory -Force $ServerDir, (Join-Path $ServerDir 'plugins'), (Join-Path $ServerDir 'logs'), (Join-Path $ServerDir 'config') | Out-Null
Get-Resource (Join-Path $ServerDir $PaperName) @($PaperUrl) $PaperSha 'the Paper 26.3 server'
Get-Resource (Join-Path $ServerDir 'plugins\GrimAC.jar') $GrimUrls $GrimSha 'GrimAC'
if (-not (Test-Path (Join-Path $ServerDir 'eula.txt'))) {
    Set-Content -Encoding ascii -Path (Join-Path $ServerDir 'eula.txt') -Value @('# The lab server accepts Mojang''s EULA (a throw-away test world, tools/anticheat/README.md).', 'eula=true')
}
# The settings are the snapshot in tools/anticheat/config, put back on every start: the server rewrites server.properties when it
# runs, and a run must begin from the same world and the same checks each time. The port and the RCON password are the two things
# a caller can change, and they are written in here rather than left to a later hand edit.
$properties = Get-Content (Join-Path $ConfigDir 'server.properties') -Raw
$properties = [regex]::Replace($properties, '(?m)^server-port=.*$', "server-port=$Port")
$properties = [regex]::Replace($properties, '(?m)^rcon\.port=.*$', "rcon.port=$RconPort")
$properties = [regex]::Replace($properties, '(?m)^rcon\.password=.*$', "rcon.password=$Password")
if ($properties -notmatch '(?m)^server-port=') { $properties += "`nserver-port=$Port`n" }
Set-Content -Encoding ascii -Path (Join-Path $ServerDir 'server.properties') -Value $properties
if (Test-Path (Join-Path $ConfigDir 'paper')) {
    Copy-Item -Force (Join-Path $ConfigDir 'paper\paper-global.yml') (Join-Path $ServerDir 'config\paper-global.yml')
    Copy-Item -Force (Join-Path $ConfigDir 'paper\paper-world-defaults.yml') (Join-Path $ServerDir 'config\paper-world-defaults.yml')
}
New-Item -ItemType Directory -Force (Join-Path $ServerDir 'plugins\GrimAC') | Out-Null
if (Test-Path (Join-Path $ConfigDir 'grim-config.yml')) { Copy-Item -Force (Join-Path $ConfigDir 'grim-config.yml') (Join-Path $ServerDir 'plugins\GrimAC\config.yml') }
if (Test-Path (Join-Path $ConfigDir 'grim-punishments.yml')) { Copy-Item -Force (Join-Path $ConfigDir 'grim-punishments.yml') (Join-Path $ServerDir 'plugins\GrimAC\punishments.yml') }

# --- already running? ----------------------------------------------------------------------------------------------------
if (Test-Path $PidFile) {
    $old = [int](Get-Content $PidFile -Raw).Trim()
    $process = Get-Process -Id $old -ErrorAction SilentlyContinue
    if ($process -and $process.ProcessName -eq 'java') {
        try {
            $list = Invoke-Rcon -Command 'list' -Port $RconPort -Password $Password -TimeoutMs 3000
            Write-Host "already running: PID $old, $($list.Trim())"
            Write-Host "  log: $LogFile"
            return
        } catch {
            Write-Host "PID $old is a Java process but RCON is not answering: stopping it first"
            & (Join-Path $Root 'stop-server.ps1') -Port $RconPort -Password $Password -ForceKill | Out-Null
        }
    }
    Remove-Item $PidFile -ErrorAction SilentlyContinue
}
if (Test-Port $Port) { throw "something already listens on 127.0.0.1:$Port (another server?); pass -Port <n> for the lab" }
if (Test-Port $RconPort) { throw "something already listens on RCON port $RconPort; pass -RconPort <n>" }

# --- start ---------------------------------------------------------------------------------------------------------------
# (not $java: PowerShell names are not case sensitive, so that would be the [string] parameter -Java and the result would be
# turned into a string)
$resolved = Resolve-Java $Java
$javaExe = $resolved.Exe
Write-Host "java: $javaExe ($($resolved.Version))"
# Aikar's flags for a small server: the same shape as the full set, tuned down (no AlwaysPreTouch, which would hold every page of
# the heap for a test world), a 1 GB heap so the shared PC keeps its RAM, G1 and the rest as the Paper docs give them.
$flags = @(
    "-Xms512M", "-Xmx$Memory",
    '-XX:+UseG1GC', '-XX:+ParallelRefProcEnabled', '-XX:MaxGCPauseMillis=200',
    '-XX:+UnlockExperimentalVMOptions', '-XX:G1NewSizePercent=20', '-XX:G1MaxNewSizePercent=40', '-XX:G1HeapRegionSize=8M',
    '-XX:G1ReservePercent=15', '-XX:G1HeapWastePercent=5', '-XX:G1MixedGCCountTarget=4', '-XX:InitiatingHeapOccupancyPercent=15',
    '-XX:G1MixedGCLiveThresholdPercent=90', '-XX:G1RSetUpdatingPauseTimePercent=5', '-XX:SurvivorRatio=32', '-XX:MaxTenuringThreshold=1',
    '-XX:+PerfDisableSharedMem', '-XX:+DisableExplicitGC', '-XX:+UseCompactObjectHeaders',
    '-Dusing.aikars.flags=https://mcflags.emc.gs', '-Daikars.new.flags=true',
    '-jar', $PaperName, '--nogui'
)
$stdout = Join-Path $ServerDir 'logs\stdout.log'
$stderr = Join-Path $ServerDir 'logs\stderr.log'
$process = Start-Process -FilePath $javaExe -ArgumentList $flags -WorkingDirectory $ServerDir -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput $stdout -RedirectStandardError $stderr
try { $process.PriorityClass = 'BelowNormal' } catch { }
Set-Content -Encoding ascii -Path $PidFile -Value $process.Id
Write-Host "started PID $($process.Id) from $ServerDir; waiting for the server to say it is ready"

$deadline = (Get-Date).AddSeconds($ReadyTimeoutSeconds)
$ready = $false
while ((Get-Date) -lt $deadline) {
    if ($process.HasExited) { break }
    if (Test-Path $LogFile) {
        $text = Get-Content $LogFile -Raw -ErrorAction SilentlyContinue
        if ($text -match 'Done \(') { $ready = $true }
    }
    if ($ready) {
        try { Invoke-Rcon -Command 'list' -Port $RconPort -Password $Password -TimeoutMs 2000 | Out-Null; break } catch { $ready = $false }
    }
    Start-Sleep -Milliseconds 500
}
if (-not $ready) {
    Write-Host 'the server did not become ready; last lines of its log:'
    if (Test-Path $LogFile) { Get-Content $LogFile -Tail 30 }
    if (Test-Path $stderr) { Get-Content $stderr -Tail 10 }
    & (Join-Path $Root 'stop-server.ps1') -Port $RconPort -Password $Password -ForceKill | Out-Null
    throw "the server did not come up within $ReadyTimeoutSeconds seconds"
}

# The flat world puts its grass at y=0: the spawn is fixed so every test row starts in the same place, whatever the world was
# left at by the last run. It is written to level.dat, so it survives a restart.
$null = Invoke-Rcon -Command 'setworldspawn 0 1 0' -Port $RconPort -Password $Password
$null = Invoke-Rcon -Command 'gamerule doMobSpawning false' -Port $RconPort -Password $Password
$null = Invoke-Rcon -Command 'time set 6000' -Port $RconPort -Password $Password
$version = (Invoke-Rcon -Command 'grim version' -Port $RconPort -Password $Password) -replace "$([char]0xA7).", ''
Write-Host ($version.Trim())
Write-Host "ready: 127.0.0.1:$Port, RCON $RconPort, PID $($process.Id)"
Write-Host "  log: $LogFile"
