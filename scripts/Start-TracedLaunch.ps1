<#
.SYNOPSIS
    Plays an "upstream orchestrator" that launches the UE game inside its own trace.

.DESCRIPTION
    Demonstrates W3C Trace Context propagation into Unreal Engine without any real backend:

      session.start            (this script, SERVER)       <- e.g. a client asked for a render session
      +- render_instance.run   (this script)               <- launching and running one UE process
         +- engine.init        (UE / OtelLite)             <- parent taken from the TRACEPARENT env var
         +- otel.remote_request (UE / OtelLite, SERVER)    <- parent passed at runtime (otel.TestRemoteSpan)
            +- otel.remote_request.work

    1. Creates a trace id and the two spans above (ids only; they are sent at the end).
    2. Starts the game with TRACEPARENT=00-<trace>-<render_instance.run>-01 in its environment
       (the OTel spec's "environment variables as context carriers"). OtelLite picks it up at startup.
    3. Also passes the same traceparent to the console command otel.TestRemoteSpan, which is how game
       code would continue a trace received over its own channel (WebSocket, HTTP, ...).
    4. Closes the game after -Seconds and sends this script's two spans.

    ASCII-only on purpose (Windows PowerShell 5.1 reads BOM-less UTF-8 as the ANSI code page).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\Start-TracedLaunch.ps1 -Seconds 30
#>
[CmdletBinding()]
param(
    [string]$Project = '',   # default: ..\OtelSandbox\OtelSandbox.uproject next to this script
    [string]$Editor = 'C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe',
    [string]$Endpoint = 'http://127.0.0.1:4318',
    [string]$ServiceName = 'session-orchestrator',
    [int]$Seconds = 30
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Rng = [System.Security.Cryptography.RandomNumberGenerator]::Create()
function New-HexId([int]$ByteCount) {
    $bytes = New-Object byte[] $ByteCount
    $Rng.GetBytes($bytes)
    return (($bytes | ForEach-Object { $_.ToString('x2') }) -join '')
}

$UnixEpochTicks = [long]621355968000000000
function ConvertTo-UnixNano([DateTime]$Time) {
    return ([long](($Time.ToUniversalTime().Ticks - $UnixEpochTicks) * 100)).ToString()
}

function New-Attr([string]$Key, $Value) {
    if ($Value -is [bool]) { $v = [ordered]@{ boolValue = $Value } }
    elseif ($Value -is [int] -or $Value -is [long]) { $v = [ordered]@{ intValue = [string]$Value } }
    else { $v = [ordered]@{ stringValue = [string]$Value } }
    return [ordered]@{ key = $Key; value = $v }
}

# (Windows PowerShell 5.1: $PSScriptRoot is empty inside param() defaults, so resolve it here.)
if (-not $Project) { $Project = Join-Path $PSScriptRoot '..\OtelSandbox\OtelSandbox.uproject' }
$Project = (Resolve-Path $Project).Path
if (-not (Test-Path $Editor)) { throw "UnrealEditor.exe not found: $Editor" }

# --- 1. ids -------------------------------------------------------------------
$traceId = New-HexId 16
$sessionSpanId = New-HexId 8
$runSpanId = New-HexId 8
$traceParent = "00-$traceId-$runSpanId-01"

$sessionStart = [DateTime]::UtcNow
Start-Sleep -Milliseconds 50   # pretend some request handling happens before the launch

# --- 2. launch UE with TRACEPARENT in its environment ---------------------------
$runStart = [DateTime]::UtcNow
$execCmds = "t.MaxFPS 60, otel.TestRemoteSpan $traceParent"
$env:TRACEPARENT = $traceParent
try {
    $proc = Start-Process -FilePath $Editor -PassThru -ArgumentList @(
        "`"$Project`"", '-game', '-windowed', '-ResX=1280', '-ResY=720', "-ExecCmds=`"$execCmds`"")
}
finally {
    Remove-Item Env:\TRACEPARENT -ErrorAction SilentlyContinue   # only the child process should see it
}
Write-Host "Launched UE (pid $($proc.Id)) with TRACEPARENT=$traceParent"
Write-Host "Running for $Seconds s..."

# --- 3. run, then close ------------------------------------------------------
Start-Sleep -Seconds $Seconds
[void]$proc.CloseMainWindow()
if (-not $proc.WaitForExit(30000)) { Write-Warning 'UE did not exit within 30 s' }
$runEnd = [DateTime]::UtcNow
$exitCode = if ($proc.HasExited) { $proc.ExitCode } else { -1 }
$sessionEnd = [DateTime]::UtcNow

# --- 4. send this script's spans ------------------------------------------------
$spans = @(
    [ordered]@{
        traceId = $traceId; spanId = $sessionSpanId; name = 'session.start'; kind = 2
        startTimeUnixNano = (ConvertTo-UnixNano $sessionStart); endTimeUnixNano = (ConvertTo-UnixNano $sessionEnd)
        attributes = @((New-Attr 'session.kind' 'demo'))
    },
    [ordered]@{
        traceId = $traceId; spanId = $runSpanId; parentSpanId = $sessionSpanId; name = 'render_instance.run'; kind = 1
        startTimeUnixNano = (ConvertTo-UnixNano $runStart); endTimeUnixNano = (ConvertTo-UnixNano $runEnd)
        attributes = @((New-Attr 'process.pid' ([long]$proc.Id)), (New-Attr 'process.exit.code' ([long]$exitCode)))
    }
)
$payload = [ordered]@{
    resourceSpans = @([ordered]@{
        resource = [ordered]@{ attributes = @((New-Attr 'service.name' $ServiceName), (New-Attr 'deployment.environment.name' 'local')) }
        scopeSpans = @([ordered]@{ scope = [ordered]@{ name = 'Start-TracedLaunch.ps1'; version = '0.1.0' }; spans = $spans })
    })
}
$json = ConvertTo-Json -InputObject $payload -Depth 32 -Compress
$res = Invoke-WebRequest -Uri ($Endpoint.TrimEnd('/') + '/v1/traces') -Method Post -ContentType 'application/json' `
    -Body ([System.Text.Encoding]::UTF8.GetBytes($json)) -UseBasicParsing -TimeoutSec 10
Write-Host ('Sent orchestrator spans -> {0}' -f [int]$res.StatusCode)

Write-Host ''
Write-Host "UE exit code: $exitCode"
Write-Host "traceId: $traceId"
Write-Host 'Grafana -> Explore -> Tempo -> paste the traceId above. Expected tree:'
Write-Host '  session.start > render_instance.run > { engine.init, otel.remote_request > otel.remote_request.work }'
