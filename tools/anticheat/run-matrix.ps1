# Runs Falcon against the anticheat lab, row by row, and prints a pass/fail table. Each row is one action of the player (walk,
# throw a pearl, ride a boat ...) recorded in tools/anticheat/TESTS.md: the client is started hidden and scripted (--key, --press,
# --type), the server is steered over RCON while it runs (aim the player, summon what is attacked, teleport), and afterwards the
# client's own log and the server's log are read: an alert line from Grim, a "moved wrongly!" or a kick fails the row. The whole
# run is unattended and writes one folder: summary.md, results.csv, and each row's text.
#
#   tools\anticheat\run-matrix.ps1                          # every core row, from a clean server, then stops the server
#   tools\anticheat\run-matrix.ps1 -Only walk,sprint         # some rows
#   tools\anticheat\run-matrix.ps1 -List                     # the rows and what each does, nothing started
#   tools\anticheat\run-matrix.ps1 -ReuseServer              # use the server that is already up (no reset, no stop)
#   tools\anticheat\run-matrix.ps1 -IncludeOptional          # the rows that need tuning: mace, elytra, boat, minecart ...
#   tools\anticheat\run-matrix.ps1 -Exe dist\Falcon.exe -Assets D:\assets -Data D:\exports
#
# The client is the build in build\Falcon.exe (another agent owns dist/ while it builds); its assets and data tables come from the
# client's own defaults unless -Assets / -Data are given, and its scratch game folder is under %TEMP% unless -GameDir is given.
param(
    [string] $Exe = 'build\Falcon.exe',
    [string[]] $Only = @(),
    [switch] $IncludeOptional,
    [switch] $List,
    [string] $Assets = '',
    [string] $Data = '',
    [string] $GameDir = "$env:TEMP\falcon-anticheat\game",
    [string] $OutDir = '',
    [int] $Port = 25565,
    [int] $RconPort = 25575,
    [string] $Password = 'falconlab',
    [string] $Username = 'Tester',
    [double] $TimeoutScale = 1.0,
    [switch] $ReuseServer,
    [switch] $NoReset,
    [switch] $VerboseChecks,
    [switch] $KeepPngs
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$ServerDir = Join-Path $Root 'server'
$LogFile = Join-Path $ServerDir 'logs\latest.log'
. (Join-Path $Root 'rcon.ps1')

# --- the rows ------------------------------------------------------------------------------------------------------------
# Seconds is how long the client runs before it captures and exits (the join takes about five to ten seconds of it). Timeline
# entries are server commands sent while it runs: At is seconds into the client's run, Retry means "send it again a second later
# while the server says it cannot find the player". Expect is a list of regular expressions that must appear in the row's text;
# Forbid is what must not (on top of the checks every row gets: no Grim alert, no kick, no "moved wrongly").
$allRows = @(
    @{ Name = 'join'; Title = 'join and stand still'; Seconds = 14; Optional = $false
       Args = @()
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @('join: in the world')
       Note = 'the login, the configuration phase and Grim starting to watch: no alert at all is the pass.' },

    @{ Name = 'walk'; Title = 'walk forward, then stop'; Seconds = 20; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@15-')
       # (the world spawn is jittered: a movement row starts from a fixed place, or the distance it walked means nothing)
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'ServerboundMovePlayerPacket.Pos every tick while moving (threshold 4.0E-8, the 20-tick reminder); Grim Simulation.' },

    @{ Name = 'sprint'; Title = 'sprint forward'; Seconds = 22; Optional = $false
       Args = @('--key', '341@9+', '--key', '87@9.2+', '--key', '87@17-', '--key', '341@17.2-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'START_SPRINTING/STOP_SPRINTING and the player_input byte; Grim Sprint + Simulation (sprinting speed 0.13).' },

    @{ Name = 'sneak'; Title = 'sneak forward'; Seconds = 20; Optional = $false
       Args = @('--key', '340@9+', '--key', '87@9.2+', '--key', '87@15-', '--key', '340@15.2-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'the shift bit of player_input; Grim NoSlow (sneaking speed 0.3x) and the pose.' },

    @{ Name = 'stop'; Title = 'walk, stop, stand for three seconds'; Seconds = 22; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@13-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'after stopping, only the 20-tick position reminder goes; Grim Timer must see an idle client, not a fast one.' },

    @{ Name = 'jump'; Title = 'jump while walking'; Seconds = 22; Optional = $false
       Args = @('--key', '87@9+', '--key', '32@9.5', '--key', '32@11.5', '--key', '32@13.5', '--key', '87@17-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'onGround flips in the movement flags each landing; Grim Simulation/GroundSpoof read the same flags.' },

    @{ Name = 'step'; Title = 'walk over a one-block step'; Seconds = 22; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@15-')
       # The step is put two blocks south of the spawn, where the player walks into it.
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 8; Retry = $true; Rcon = 'setblock 0 1 2 stone' }, @{ At = 8.2; Retry = $true; Rcon = 'setblock 0 1 3 stone' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = '0.6 step-up: the server sees a y jump that Grim Simulation accepts.' },

    @{ Name = 'fall'; Title = 'fall eight blocks and land'; Seconds = 22; Optional = $false
       Args = @()
       Timeline = @(@{ At = 9; Retry = $true; Rcon = 'tp ' + $Username + ' 0 9 0 0 0' })
       # (one field at a time: a whole player NBT dump is truncated by RCON, and the truncated line has no Health in it)
       After = @(('data get entity ' + $Username + ' Health'), ('data get entity ' + $Username + ' Pos'))
       Expect = @()
       Check = {
           param($ctx)
           # A live player that was hurt: 0 is the death the fall was meant to avoid (and a dead player proves nothing).
           if ($ctx.AfterText -match 'entity data: ([0-9.]+)f') {
               $health = [double]$matches[1]
               if ($health -lt 20.0 -and $health -gt 0.0) { return @{ Ok = $true; Why = "health $health" } }
               if ($health -le 0.0) { return @{ Ok = $false; Why = 'the fall killed the player (health 0): the fall was too long' } }
           }
           return @{ Ok = $false; Why = 'health did not drop (fall damage not taken?)' }
       }
       Note = 'falling (no packet carries fall distance); Grim Simulation/NoFall compare the y delta with the ground.' },

    @{ Name = 'teleport'; Title = 'the server teleports the player while walking'; Seconds = 24; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@14-')
       Timeline = @(@{ At = 12; Retry = $true; Rcon = 'tp ' + $Username + ' 60 1 60 90 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           # The teleport landed at 60,60 (it was answered: the client walked on from there, so x is 60 or a little past it).
           if ($ctx.AfterText -match 'entity data: \[(-?[0-9.]+)d,') {
               $x = [double]$matches[1]
               if ([math]::Abs($x - 60.0) -lt 8.0) { return @{ Ok = $true; Why = "ended at x $x" } }
               return @{ Ok = $false; Why = "ended at x ${x}: the teleport did not land" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'player_position + accept_teleportation (id, x, y, z, yaw, pitch), then the movement that follows; Grim reads both.' },

    @{ Name = 'pearl'; Title = 'throw an ender pearl'; Seconds = 26; Optional = $false
       Args = @('--press', '320,180,1@13', '--release', '320,180,1@13.4')
       # (the throw is measured from a fixed place: the world spawn is jittered, and a spawn a few blocks out would pass the check by itself)
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 6.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with ender_pearl 4' },
                    @{ At = 9; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Check = {
           param($ctx)
           if ($ctx.AfterText -match 'entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               $x = [double]$matches[1]
               $z = [double]$matches[2]
               if (([math]::Abs($x) -gt 3.0) -or ([math]::Abs($z) -gt 3.0)) { return @{ Ok = $true; Why = "teleported to $x, $z" } }
               return @{ Ok = $false; Why = "did not move ($x, $z): the pearl never landed" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'use_item (with yaw/pitch), the pearl entity, then a server teleport to where it lands; Grim Simulation sees a position jump.' },

    @{ Name = 'wind_charge'; Title = 'wind charge, aimed down (a wind jump)'; Seconds = 26; Optional = $false
       Args = @('--press', '320,180,1@13', '--release', '320,180,1@13.4')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 6.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with wind_charge 4' },
                    @{ At = 9; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 90' })
       After = @('data get entity ' + $Username + ' Pos')
       Check = {
           param($ctx)
           if ($ctx.AfterText -match 'entity data: \[-?[0-9.]+d, (-?[0-9.]+)d') {
               $y = [double]$matches[1]
               if ($y -gt 1.5) { return @{ Ok = $true; Why = "thrown up to y $y" } }
               return @{ Ok = $false; Why = "still at y ${y}: no knockback" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'set_entity_motion from the burst, then the tick-by-tick fall that follows it; Grim Simulation checks the velocity spike.' },

    @{ Name = 'chat'; Title = 'type a chat line'; Seconds = 20; Optional = $false
       Args = @('--key', '84@11', '--type', 'hello falcon@12', '--key', '257@13')
       Timeline = @()
       After = @()
       Expect = @('hello falcon')
       Note = 'chat (signed when the session has a key) and the chat ack; the server''s own line in its log is what is checked.' },

    @{ Name = 'place_break'; Title = 'place a block and break it'; Seconds = 24; Optional = $false
       Args = @('--press', '320,180,1@13', '--release', '320,180,1@13.3', '--press', '320,180,0@15', '--release', '320,180,0@17')
       Timeline = @(@{ At = 6; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 6.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with stone 8' },
                    @{ At = 9; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 45' })
       After = @('data get entity ' + $Username)
       Expect = @()
       Note = 'use_item_on + player_action START/STOP_DESTROY with the sequence number; the block_changed_ack that follows.' },

    @{ Name = 'inventory'; Title = 'open and close the inventory'; Seconds = 20; Optional = $false
       Args = @('--key', '69@12', '--key', '69@15')
       Timeline = @()
       After = @()
       Expect = @()
       Note = 'no packet at all is sent; what is checked is that the server does not say "interacted with invalid menu".' },

    # --- the rows that need a loop of their own in phase 1 (aim, boarding, a mob to hit) --------------------------------------
    @{ Name = 'mace'; Title = 'fall onto a zombie with a mace'; Seconds = 30; Optional = $true
       Args = @('--press', '320,180,0@17', '--release', '320,180,0@17.3')
       Timeline = @(@{ At = 5; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 5.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with mace 1' },
                    @{ At = 5.6; Retry = $true; Rcon = 'summon zombie 0 1 2 {NoAI:1b,Silent:1b,Invulnerable:0b}' },
                    @{ At = 6; Retry = $true; Rcon = 'tp ' + $Username + ' 0 12 0 0 60' }, @{ At = 8; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 80' })
       After = @(('data get entity ' + $Username + ' Health'), ('data get entity ' + $Username + ' Pos'))
       Expect = @()
       Note = 'attack while falling: the smash is server-side, the client only swings; Grim KillAura/Reach and the fall are read.' },

    @{ Name = 'elytra'; Title = 'elytra glide from 40 blocks up'; Seconds = 34; Optional = $true
       Args = @('--key', '32@10', '--key', '32@11', '--key', '87@11.5+', '--key', '87@16-')
       Timeline = @(@{ At = 5; Retry = $true; Rcon = 'item replace entity ' + $Username + ' armor.chest with elytra 1' },
                    @{ At = 6; Retry = $true; Rcon = 'tp ' + $Username + ' 0 40 0 0 20' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'START_FALL_FLYING, then the gliding movement; Grim PredictionEngine has its own elytra check.' },

    @{ Name = 'riptide'; Title = 'riptide a trident in the rain'; Seconds = 30; Optional = $true
       Args = @('--press', '320,180,1@14', '--release', '320,180,1@16')
       Timeline = @(@{ At = 5; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 5.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with trident[enchantments={riptide:3}] 1' },
                    @{ At = 6; Retry = $true; Rcon = 'weather rain 9999' }, @{ At = 8; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 20' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'use_item, then the velocity the server gives the riptide; the same set_entity_motion path as a wind charge.' },

    @{ Name = 'boat'; Title = 'board a boat and paddle'; Seconds = 30; Optional = $true
       Args = @('--press', '320,180,1@12', '--release', '320,180,1@12.3', '--key', '87@14+', '--key', '87@20-')
       Timeline = @(@{ At = 5; Retry = $true; Rcon = 'tp ' + $Username + ' 0 1 0 0 0' }, @{ At = 5.3; Retry = $true; Rcon = 'summon oak_boat 0 1 3' },
                    @{ At = 8; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 40' })
       After = @(('data get entity ' + $Username + ' Pos'), ('data get entity @e[type=oak_boat,limit=1] Pos'))
       Expect = @()
       Note = 'paddle_boat, move_vehicle and the rider''s Rot-only movement; Grim VehicleA-D are the checks to watch.' },

    @{ Name = 'minecart'; Title = 'ride a minecart on a rail'; Seconds = 30; Optional = $true
       Args = @('--press', '320,180,1@12', '--release', '320,180,1@12.3')
       Timeline = @(@{ At = 5; Retry = $true; Rcon = 'fill -2 1 0 2 1 6 rail' }, @{ At = 5.3; Retry = $true; Rcon = 'summon minecart 0 1 3' },
                    @{ At = 6; Retry = $true; Rcon = 'tp ' + $Username + ' 0 1 0 0 30' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Note = 'the rider is a passenger: Rot only, and no position from the client at all.' },

    @{ Name = 'damage'; Title = 'a zombie hits the player (knockback)'; Seconds = 30; Optional = $true
       Args = @()
       Timeline = @(@{ At = 5; Retry = $true; Rcon = 'effect give ' + $Username + ' instant_health 1 100 true' },
                    @{ At = 6; Retry = $true; Rcon = 'summon zombie 1 1 1 {PersistenceRequired:1b}' })
       After = @('data get entity ' + $Username + ' Health')
       Expect = @()
       Check = {
           param($ctx)
           if ($ctx.AfterText -match 'entity data: ([0-9.]+)f') {
               $health = [double]$matches[1]
               if ($health -lt 20.0 -and $health -gt 0.0) { return @{ Ok = $true; Why = "health $health" } }
               if ($health -le 0.0) { return @{ Ok = $false; Why = 'the zombie killed the player (health 0)' } }
           }
           return @{ Ok = $false; Why = 'the zombie never landed a hit' }
       }
       Note = 'set_entity_motion for the knockback, then the client''s own physics; Grim Simulation.' },

    @{ Name = 'container'; Title = 'open a chest and move an item'; Seconds = 30; Optional = $true
       Args = @('--press', '320,180,1@13', '--release', '320,180,1@13.3', '--click', '320,200@16', '--key', '256@19')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'fill -4 1 -4 4 4 4 air' }, @{ At = 4.2; Retry = $true; Rcon = 'setblock 0 1 2 chest' },
                    @{ At = 4.4; Retry = $true; Rcon = 'item replace block 0 1 2 container.0 with diamond 5' }, @{ At = 9; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 40' })
       After = @('data get block 0 1 2')
       Expect = @()
       Note = 'container_click with the state id and the hashed stacks; the server answers with the slots it really has.' },

    @{ Name = 'creative_fly'; Title = 'creative: double-tap jump and fly (known gap)'; Seconds = 26; Optional = $true
       Args = @('--key', '32@10', '--key', '32@10.3', '--key', '32@14+', '--key', '32@17-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'gamemode creative ' + $Username }, @{ At = 5; Retry = $true; Rcon = 'tp ' + $Username + ' 0 6 0 0 0' })
       After = @(('data get entity ' + $Username + ' abilities'), ('data get entity ' + $Username + ' Pos'))
       Expect = @()
       Check = {
           param($ctx)
           # What proves the row: the server's own copy of the player's abilities says it is flying, and the y went up.
           $flying = $ctx.AfterText -match 'entity data: \{.*flying:1b'
           if ($ctx.AfterText -match 'entity data: \[-?[0-9.]+d, (-?[0-9.]+)d') {
               $y = [double]$matches[1]
               if ($flying -and $y -gt 6.0) { return @{ Ok = $true; Why = "flying on the server, y $y" } }
               if (-not $flying) { return @{ Ok = $false; Why = "the server does not have the player flying (y ${y}): no player_abilities packet" } }
               return @{ Ok = $false; Why = "flying on the server but at y ${y}" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'creative: the server must be told the player flies (ServerboundPlayerAbilitiesPacket, bit 2).' }
)

$rows = $allRows | Where-Object { if ($Only.Count -gt 0) { $Only -contains $_.Name } else { (-not $_.Optional) -or $IncludeOptional } }
if ($List) {
    $rows | ForEach-Object { '{0,-13} {1}{2}' -f $_.Name, $_.Title, $(if ($_.Optional) { '   (optional)' } else { '' }) }
    return
}
if ($rows.Count -eq 0) { throw 'no row was selected' }

$exePath = (Resolve-Path -LiteralPath $Exe -ErrorAction SilentlyContinue)
if (-not $exePath) {
    # A relative -Exe is taken from the repository's root, where the build is, not from the folder this script is in.
    $fromRoot = Join-Path (Split-Path -Parent $Root) $Exe
    $exePath = (Resolve-Path -LiteralPath $fromRoot -ErrorAction SilentlyContinue)
}
if (-not $exePath) { throw "no client at $Exe (build it with: cmake --build --preset release -j 3)" }
$Exe = $exePath.Path

# --- the run's folder -------------------------------------------------------------------------------------------------------
if (-not $OutDir) { $OutDir = Join-Path $Root ('runs\' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
New-Item -ItemType Directory -Force $OutDir | Out-Null
New-Item -ItemType Directory -Force $GameDir | Out-Null
$clientLog = Join-Path $GameDir 'logs\client.log'
Write-Host "client:  $Exe"
Write-Host "server:  127.0.0.1:$Port (RCON $RconPort)"
Write-Host "run:     $OutDir"

function Quote-Arg {
    param([string] $Value)
    if ($Value -match '[\s"]') { return '"' + ($Value -replace '"', '\"') + '"' }
    return $Value
}

function Get-ServerLogLines {
    if (-not (Test-Path $LogFile)) { return @() }
    return @(Get-Content $LogFile -ErrorAction SilentlyContinue)
}

function Get-GrimAlerts {
    # Grim prints one line per alert to the console (alerts.print-to-console: true): "Tester failed Simulation (x1) ...".
    param([string[]] $Lines, [string] $Who)
    $out = @()
    foreach ($line in $Lines) {
        if ($line -match [regex]::Escape($Who) -and $line -match 'failed') { $out += $line }
    }
    return $out
}

function Get-GrimHistoryCount {
    param([string] $Text)
    # The history's entries are lines like "- Simulation (12/12/2026 03:04:05) 0.0001"; anything else (the help menu, an empty
    # answer) is not an entry.
    return @([regex]::Matches($Text, '(?m)^.*?[-\u2502] ([A-Za-z]+) \(')).Count
}

# --- the server -------------------------------------------------------------------------------------------------------------
if (-not $ReuseServer) {
    if (-not $NoReset) { & (Join-Path $Root 'reset-server.ps1') -RconPort $RconPort -Password $Password | Out-Null }
    & (Join-Path $Root 'start-server.ps1') -Port $Port -RconPort $RconPort -Password $Password | Out-Null
} else {
    try { Invoke-Rcon -Command 'list' -Port $RconPort -Password $Password -TimeoutMs 2000 | Out-Null }
    catch { & (Join-Path $Root 'start-server.ps1') -Port $Port -RconPort $RconPort -Password $Password | Out-Null }
}
if ($VerboseChecks) { $null = Invoke-Rcon -Command 'grim verbose' -Port $RconPort -Password $Password }

$results = New-Object System.Collections.Generic.List[object]
$historyBefore = 0
try {
    try { $historyBefore = Get-GrimHistoryCount (Invoke-Rcon -Command ('grim history ' + $Username) -Port $RconPort -Password $Password) } catch { }
    foreach ($row in $rows) {
        Write-Host ''
        Write-Host "== $($row.Name): $($row.Title)"
        $rowDir = Join-Path $OutDir $row.Name
        New-Item -ItemType Directory -Force $rowDir | Out-Null
        $startLine = (Get-ServerLogLines).Count
        # Every row starts from the same player: the saved one is thrown away before the client starts, so it spawns at the world
        # spawn with full health. Without this each row began where the last one ended (a walked distance then meant nothing) and a
        # row that killed the player left a dead body that ignores every later /tp.
        # 26.3 keeps the players in world\players\data (older versions used world\playerdata, and the world is made by whichever the
        # jar is): both are emptied, or a dead body from a row before was carried into every row after it - a server sends exactly
        # one empty chunk to a dead player, so every row began on "Loading terrain" with one chunk and no world.
        foreach ($playerData in @((Join-Path $ServerDir 'world\players\data'), (Join-Path $ServerDir 'world\playerdata'))) {
            if (-not (Test-Path $playerData)) { continue }
            foreach ($saved in Get-ChildItem -LiteralPath $playerData -Filter '*.dat*' -ErrorAction SilentlyContinue) {
                Remove-Item -LiteralPath $saved.FullName -Force -ErrorAction SilentlyContinue
            }
        }

        # Everything a row needs in the world done once (the player exists by then: the timeline waits for them).
        $stdout = Join-Path $rowDir 'client.out.txt'
        $stderr = Join-Path $rowDir 'client.err.txt'
        $png = Join-Path $rowDir 'frame.png'
        $seconds = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0}', $row.Seconds)
        $clientArgs = @('--connect', "127.0.0.1:$Port", '--username', $Username, '--mute', '--background',
                        '--game-dir', $GameDir, '--size', '640x360', '--capture', $png, '--capture-after', $seconds)
        if ($Assets) { $clientArgs += @('--assets', $Assets) }
        if ($Data) { $clientArgs += @('--data', $Data) }
        $clientArgs += $row.Args
        $argString = ($clientArgs | ForEach-Object { Quote-Arg $_ }) -join ' '
        $watch = [Diagnostics.Stopwatch]::StartNew()
        # Start-Process with redirected output gives a process object whose ExitCode is always empty on PowerShell 5.1, so the
        # client is started through .NET directly: same hidden window, but the exit code is there afterwards.
        $startInfo = New-Object Diagnostics.ProcessStartInfo
        $startInfo.FileName = $Exe
        $startInfo.Arguments = $argString
        $startInfo.WorkingDirectory = (Split-Path -Parent $Exe)
        $startInfo.UseShellExecute = $false
        $startInfo.CreateNoWindow = $true
        $startInfo.RedirectStandardOutput = $true
        $startInfo.RedirectStandardError = $true
        $startInfo.StandardOutputEncoding = [Text.Encoding]::UTF8
        $startInfo.StandardErrorEncoding = [Text.Encoding]::UTF8
        $process = New-Object Diagnostics.Process
        $process.StartInfo = $startInfo
        [void]$process.Start()
        try { $process.PriorityClass = 'BelowNormal' } catch { }
        # Read both pipes while it runs: a full pipe buffer would freeze a client that prints a lot.
        $outText = $process.StandardOutput.ReadToEndAsync()
        $errText = $process.StandardError.ReadToEndAsync()

        # The timeline: server commands at their second into the run, retried while the player or the block is not there yet.
        $pending = @()
        foreach ($entry in $row.Timeline) { $pending += [pscustomobject]@{ At = [double]$entry.At; Rcon = $entry.Rcon; Retry = [bool]$entry.Retry; Next = [double]$entry.At; Done = $false } }
        $timedOut = $false
        $limit = $row.Seconds + 90.0
        # The server's answers about the player (health, position, a block) have to be read while the player is still online:
        # three seconds before the client captures, every After command is run once into the row's text.
        $probeText = ''
        $probed = $false
        $timelineLog = New-Object System.Collections.Generic.List[string]
        while ($true) {
            $elapsed = $watch.Elapsed.TotalSeconds
            if (-not $probed -and $elapsed -ge ($row.Seconds - 3.0)) {
                $probed = $true
                $probeParts = New-Object System.Collections.Generic.List[string]
                foreach ($command in @($row.After)) {
                    if (-not $command) { continue }
                    try { $probeParts.Add("> $command`n" + (Invoke-Rcon -Command $command -Port $RconPort -Password $Password)) } catch { $probeParts.Add("> $command`n(error: $($_.Exception.Message))") }
                }
                $probeText = $probeParts -join "`n"
            }
            foreach ($entry in $pending) {
                if ($entry.Done -or $elapsed -lt $entry.Next) { continue }
                if ($elapsed -gt $entry.At + 30.0) { $entry.Done = $true; $timelineLog.Add("$([math]::Round($entry.Next, 1))s > $($entry.Rcon)`n(gave up)"); continue }
                try {
                    $answer = Invoke-Rcon -Command $entry.Rcon -Port $RconPort -Password $Password -TimeoutMs 4000
                    # Every command and what it answered goes in the row's file: a timeline step that did nothing is otherwise invisible.
                    $timelineLog.Add("$([math]::Round($elapsed, 1))s > $($entry.Rcon)`n$($answer.Trim())")
                    if ($entry.Retry -and $answer -match 'No (entity|player) was found|That position is not loaded') { $entry.Next = $elapsed + 1.0 }
                    else { $entry.Done = $true }
                } catch {
                    if ($elapsed -gt $entry.At + 15.0) { $entry.Done = $true; $timelineLog.Add("$([math]::Round($elapsed, 1))s > $($entry.Rcon)`n(error: $($_.Exception.Message))") } else { $entry.Next = $elapsed + 1.0 }
                }
            }
            if ($process.HasExited) { break }
            if ($elapsed -gt $limit) { $timedOut = $true; break }
            Start-Sleep -Milliseconds 150
        }
        $exitCode = $null
        if (-not $process.HasExited) { try { $process.Kill() } catch { } }
        try { $process.WaitForExit(); $exitCode = $process.ExitCode } catch { }
        $watch.Stop()
        Set-Content -Encoding utf8 -Path $stdout -Value ($outText.Result)
        Set-Content -Encoding utf8 -Path $stderr -Value ($errText.Result)

        # What the row left behind: the client's own log, the server's lines since it started, Grim's history for the player.
        $serverLines = @(Get-ServerLogLines | Select-Object -Skip $startLine)
        $alerts = Get-GrimAlerts -Lines $serverLines -Who $Username
        $afterParts = New-Object System.Collections.Generic.List[string]
        foreach ($command in @($row.After)) {
            if (-not $command) { continue }
            try { $afterParts.Add("> $command`n" + (Invoke-Rcon -Command $command -Port $RconPort -Password $Password)) } catch { $afterParts.Add("> $command`n(error: $($_.Exception.Message))") }
        }
        $afterText = ''
        $afterBody = $afterParts -join "`n"
        if ($probeText) { $afterText = $probeText + "`n--- after the client had gone ---`n" + $afterBody } else { $afterText = $afterBody }
        $historyText = ''
        try { $historyText = Invoke-Rcon -Command ('grim history ' + $Username) -Port $RconPort -Password $Password } catch { }
        $historyCount = Get-GrimHistoryCount $historyText
        $clientText = ''
        foreach ($file in @($stdout, $stderr)) { if (Test-Path $file) { $clientText += (Get-Content $file -Raw -ErrorAction SilentlyContinue) } }
        if (Test-Path $clientLog) { $clientText += (Get-Content $clientLog -Tail 400 -ErrorAction SilentlyContinue | Out-String) }
        Add-Content -Encoding utf8 -Path (Join-Path $rowDir 'row.txt') -Value @(
            "row: $($row.Name) - $($row.Title)",
            "client args: $argString",
            "exit: $(if ($null -eq $exitCode) { 'unknown' } else { $exitCode }) after $([math]::Round($watch.Elapsed.TotalSeconds, 1)) s$(if ($timedOut) { ' (TIMED OUT)' } else { '' })",
            '',
            '--- client output ---', $clientText,
            '--- server log since the row started ---', ($serverLines -join "`n"),
            '--- timeline (the server commands the row sent, and their answers) ---', ($timelineLog -join "`n"),
            '--- server answers (three seconds before the capture, then again after the client left) ---', $afterText,
            '--- grim history ---', $historyText,
            '--- note ---', $row.Note
        )

        # Pass or fail.
        $failures = New-Object System.Collections.Generic.List[string]
        if ($timedOut) { $failures.Add('the client did not finish (timeout)') }
        elseif ($null -eq $exitCode) { $failures.Add('the client gave no exit code') }
        elseif ($exitCode -ne 0) { $failures.Add("the client exited with $exitCode") }
        if ($alerts.Count -gt 0) { $failures.Add("$($alerts.Count) Grim alert(s)") }
        if ($serverLines -match 'moved wrongly!|moved too quickly!|invalid_player_movement|Flying is not enabled|chat validation failed') { $failures.Add('the server complained about the movement') }
        if ($clientText -match 'Disconnected:|kicked|Illegal characters') { $failures.Add('the client saw a disconnect') }
        $expectFails = @()
        foreach ($pattern in @($row.Expect)) {
            if (-not $pattern) { continue }
            $found = ($clientText -match $pattern) -or (($serverLines -join "`n") -match $pattern) -or ($afterText -match $pattern)
            if (-not $found) { $expectFails += $pattern }
        }
        if ($expectFails.Count -gt 0) { $failures.Add("missing: $($expectFails -join ', ')") }
        if ($historyCount -gt $historyBefore) { $failures.Add("Grim history grew from $historyBefore to $historyCount") }
        $why = ''
        if ($row.ContainsKey('Check')) {
            $check = & $row.Check @{ AfterText = $afterText; ClientText = $clientText; ServerText = ($serverLines -join "`n") }
            if (-not $check.Ok) { $failures.Add($check.Why) }
            $why = $check.Why
        }
        $historyBefore = $historyCount
        if (-not $KeepPngs -and (Test-Path $png)) { Remove-Item $png -Force -ErrorAction SilentlyContinue }
        $pass = ($failures.Count -eq 0)
        $detail = if ($pass) { ($(if ($why) { "ok: $why" } else { '' })) } else { $failures -join '; ' }
        $results.Add([pscustomobject]@{ Row = $row.Name; Pass = $pass; Alerts = $alerts.Count; History = $historyCount; Detail = $detail.Trim() })
        Write-Host ("   " + $(if ($pass) { 'PASS' } else { 'FAIL' }) + $(if ($results[$results.Count - 1].Detail) { "  $($results[$results.Count - 1].Detail)" } else { '' }))
    }
} finally {
    if ($VerboseChecks) { try { $null = Invoke-Rcon -Command 'grim verbose' -Port $RconPort -Password $Password } catch { } }
    if (-not $ReuseServer) { & (Join-Path $Root 'stop-server.ps1') -RconPort $RconPort -Password $Password -ForceKill -Quiet | Out-Null }
}

# --- one summary -------------------------------------------------------------------------------------------------------------
$passed = @($results | Where-Object Pass).Count
$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("# Anticheat matrix, $(Get-Date -Format 'yyyy-MM-dd HH:mm')")
$lines.Add('')
$lines.Add("client: ``$Exe``   server: 127.0.0.1:$Port, Grim 2.3.75   passed $passed of $($results.Count)")
$lines.Add('')
$lines.Add('| row | result | Grim alerts | Grim history | what was wrong |')
$lines.Add('|---|---|---|---|---|')
foreach ($r in $results) {
    $lines.Add("| $($r.Row) | $(if ($r.Pass) { 'PASS' } else { 'FAIL' }) | $($r.Alerts) | $($r.History) | $($r.Detail) |")
}
$lines.Add('')
$lines.Add('Each row''s client output, the server lines it produced, Grim''s history and the row''s note are in the folder named after it.')
$summary = $lines -join "`n"
Set-Content -Encoding utf8 -Path (Join-Path $OutDir 'summary.md') -Value $summary
$results | Export-Csv -NoTypeInformation -Encoding utf8 -Path (Join-Path $OutDir 'results.csv')
Write-Host ''
Write-Host $summary
Write-Host ''
Write-Host "wrote $OutDir"
if ($passed -ne $results.Count) { exit 1 }
