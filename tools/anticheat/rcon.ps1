# RCON for the lab server: one command in, the text the server printed out. Dot-source it (`. tools\anticheat\rcon.ps1`) to get
# Invoke-Rcon, or run it on its own:
#
#   tools\anticheat\rcon.ps1 -Command "list"                       # who is on the server
#   tools\anticheat\rcon.ps1 -Command "grim history Tester" -Port 25575
#
# The server has RCON on (server.properties: enable-rcon, rcon.port, rcon.password), so a run never has to type into a console
# window: this is how start/stop, the world setup and the test harness all talk to it.
# The parameter names are prefixed because a script that dot-sources this file gives the defaults to variables of the *same*
# name in its own scope: a plain -Port would quietly turn a start-server.ps1 -Port 25566 into 25575. (This did happen.)
param(
    [string] $RconCommand,
    [string] $RconHostName = '127.0.0.1',
    [int] $RconPortNumber = 25575,
    [string] $RconPassword = 'falconlab',
    [int] $RconTimeoutMs = 8000
)
$ErrorActionPreference = 'Stop'

function Invoke-Rcon {
    param(
        [Parameter(Mandatory)] [string] $Command,
        [string] $HostName = '127.0.0.1',
        [int] $Port = 25575,
        [string] $Password = 'falconlab',
        [int] $TimeoutMs = 8000
    )
    $client = New-Object System.Net.Sockets.TcpClient
    try {
        $client.Connect($HostName, $Port)
        $stream = $client.GetStream()
        $stream.ReadTimeout = $TimeoutMs
        $stream.WriteTimeout = $TimeoutMs
    } catch {
        $client.Dispose()
        throw "RCON is not answering on ${HostName}:$Port ($($_.Exception.Message))"
    }
    # A packet is: length, request id, type (3 login, 2 command, 0 the rest of a long answer), the body, two empty bytes.
    $send = {
        param([int] $Id, [int] $Type, [string] $Body)
        $bytes = [Text.Encoding]::UTF8.GetBytes($Body)
        $buffer = New-Object IO.MemoryStream
        $writer = New-Object IO.BinaryWriter($buffer)
        $writer.Write([int]($bytes.Length + 10))
        $writer.Write([int] $Id)
        $writer.Write([int] $Type)
        $writer.Write($bytes)
        $writer.Write([byte] 0)
        $writer.Write([byte] 0)
        $writer.Flush()
        $raw = $buffer.ToArray()
        $stream.Write($raw, 0, $raw.Length)
        $stream.Flush()
    }
    $receive = {
        $header = New-Object byte[] 4
        $read = 0
        while ($read -lt 4) {
            $n = $stream.Read($header, $read, 4 - $read)
            if ($n -le 0) { return $null }
            $read += $n
        }
        $length = [BitConverter]::ToInt32($header, 0)
        if ($length -lt 10 -or $length -gt 1048576) { return $null }
        $body = New-Object byte[] $length
        $read = 0
        while ($read -lt $length) {
            $n = $stream.Read($body, $read, $length - $read)
            if ($n -le 0) { return $null }
            $read += $n
        }
        [pscustomobject]@{
            Id = [BitConverter]::ToInt32($body, 0)
            Type = [BitConverter]::ToInt32($body, 4)
            Body = [Text.Encoding]::UTF8.GetString($body, 8, $length - 10)
        }
    }
    try {
        & $send 1 3 $Password | Out-Null
        $auth = & $receive
        if ($null -eq $auth -or $auth.Id -eq -1) { throw 'RCON refused the password' }
        & $send 2 2 $Command | Out-Null
        $text = ''
        while ($true) {
            $packet = & $receive
            if ($null -eq $packet) { break }
            if ($packet.Id -eq 2) {
                if ($packet.Body) { $text += $packet.Body }
                break
            }
            if ($packet.Type -eq 0) { $text += $packet.Body }
        }
        return $text
    } finally {
        $client.Dispose()
    }
}

if ($RconCommand) {
    Invoke-Rcon -Command $RconCommand -HostName $RconHostName -Port $RconPortNumber -Password $RconPassword -TimeoutMs $RconTimeoutMs
}
