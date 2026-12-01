<#
.SYNOPSIS
    Sends a test trace, log record and metric to an OTLP/HTTP (JSON) endpoint.

.DESCRIPTION
    Use this to check the local backend (observability/compose.yaml) before involving
    Unreal Engine. The payloads are hand-written OTLP/JSON, so the script also works as
    a reference for what the OtelLite plugin sends.

    Kept ASCII-only on purpose: Windows PowerShell 5.1 reads BOM-less UTF-8 scripts
    as the ANSI code page, which garbles non-ASCII text.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\Send-OtlpSmokeTest.ps1

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\Send-OtlpSmokeTest.ps1 -Endpoint http://127.0.0.1:4318 -ServiceName my-test
#>
[CmdletBinding()]
param(
    [string]$Endpoint = 'http://127.0.0.1:4318',
    [string]$ServiceName = 'otel-smoke-test'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# OTLP/JSON rules worth remembering (they differ from the generic protobuf JSON mapping):
#  - traceId / spanId are lowercase HEX strings, not base64.
#  - 64-bit integers (timestamps, intValue) are sent as strings so they survive JSON doubles.
#  - enums (span kind, status code, severity number) are plain integers.

$Rng = [System.Security.Cryptography.RandomNumberGenerator]::Create()
function New-HexId([int]$ByteCount) {
    $bytes = New-Object byte[] $ByteCount
    $Rng.GetBytes($bytes)
    return (($bytes | ForEach-Object { $_.ToString('x2') }) -join '')
}

$UnixEpochTicks = [long]621355968000000000
function ConvertTo-UnixNano([DateTime]$Time) {
    # DateTime ticks are 100 ns units since 0001-01-01.
    return ([long](($Time.ToUniversalTime().Ticks - $UnixEpochTicks) * 100)).ToString()
}

function New-Attr([string]$Key, $Value) {
    if ($Value -is [bool]) { $v = [ordered]@{ boolValue = $Value } }
    elseif ($Value -is [int] -or $Value -is [long]) { $v = [ordered]@{ intValue = [string]$Value } }
    elseif ($Value -is [double]) { $v = [ordered]@{ doubleValue = $Value } }
    else { $v = [ordered]@{ stringValue = [string]$Value } }
    return [ordered]@{ key = $Key; value = $v }
}

function Send-Otlp([string]$Path, $Payload) {
    $uri = $Endpoint.TrimEnd('/') + $Path
    $json = ConvertTo-Json -InputObject $Payload -Depth 32 -Compress
    $body = [System.Text.Encoding]::UTF8.GetBytes($json)
    try {
        $res = Invoke-WebRequest -Uri $uri -Method Post -ContentType 'application/json' -Body $body -UseBasicParsing -TimeoutSec 10
        Write-Host ('OK    POST {0} -> {1} {2}' -f $Path, [int]$res.StatusCode, $res.Content)
        return $true
    }
    catch {
        Write-Host ('FAIL  POST {0} -> {1}' -f $Path, $_.Exception.Message) -ForegroundColor Red
        return $false
    }
}

# --- shared pieces ---------------------------------------------------------

$now = [DateTime]::UtcNow
$t0 = $now.AddMilliseconds(-150)
function At([int]$Milliseconds) { return (ConvertTo-UnixNano ($t0.AddMilliseconds($Milliseconds))) }

$resource = [ordered]@{
    attributes = @(
        (New-Attr 'service.name' $ServiceName),
        (New-Attr 'service.version' '0.0.1'),
        (New-Attr 'deployment.environment.name' 'local')
    )
}
$scope = [ordered]@{ name = 'Send-OtlpSmokeTest.ps1'; version = '0.1.0' }

$traceId = New-HexId 16
$rootSpanId = New-HexId 8
$loadSpanId = New-HexId 8
$frameSpanId = New-HexId 8

# --- traces: one root with two children, the second one marked as an error ---

$spans = @(
    [ordered]@{
        traceId = $traceId; spanId = $rootSpanId; name = 'smoke.session'; kind = 1
        startTimeUnixNano = (At 0); endTimeUnixNano = (At 140)
        attributes = @((New-Attr 'game.map.name' 'SmokeTestMap'), (New-Attr 'game.player.count' 1))
    },
    [ordered]@{
        traceId = $traceId; spanId = $loadSpanId; parentSpanId = $rootSpanId; name = 'smoke.level_load'; kind = 1
        startTimeUnixNano = (At 10); endTimeUnixNano = (At 80)
        attributes = @((New-Attr 'ue.map.requested' '/Game/Maps/SmokeTestMap'))
    },
    [ordered]@{
        traceId = $traceId; spanId = $frameSpanId; parentSpanId = $rootSpanId; name = 'smoke.first_frame'; kind = 1
        startTimeUnixNano = (At 85); endTimeUnixNano = (At 130)
        attributes = @((New-Attr 'smoke.frame_ms' 45.0))
        status = [ordered]@{ code = 2; message = 'Intentional error: first frame hitch' }
    }
)

$tracePayload = [ordered]@{
    resourceSpans = @(
        [ordered]@{
            resource   = $resource
            scopeSpans = @([ordered]@{ scope = $scope; spans = $spans })
        }
    )
}

# --- logs: one WARN record correlated with the error span ---------------------

$logPayload = [ordered]@{
    resourceLogs = @(
        [ordered]@{
            resource  = $resource
            scopeLogs = @([ordered]@{
                    scope      = $scope
                    logRecords = @([ordered]@{
                            timeUnixNano         = (At 90)
                            observedTimeUnixNano = (ConvertTo-UnixNano $now)
                            severityNumber       = 13
                            severityText         = 'WARN'
                            body                 = [ordered]@{ stringValue = 'Smoke test: first frame took 45 ms' }
                            attributes           = @((New-Attr 'ue.log.category' 'LogSmokeTest'))
                            traceId              = $traceId
                            spanId               = $frameSpanId
                        })
                })
        }
    )
}

# --- metrics: one gauge data point --------------------------------------------

$metricPayload = [ordered]@{
    resourceMetrics = @(
        [ordered]@{
            resource     = $resource
            scopeMetrics = @([ordered]@{
                    scope   = $scope
                    metrics = @([ordered]@{
                            name        = 'smoke.frame_time'
                            unit        = 'ms'
                            description = 'Smoke test gauge'
                            gauge       = [ordered]@{
                                dataPoints = @([ordered]@{
                                        timeUnixNano = (ConvertTo-UnixNano $now)
                                        asDouble     = 16.7
                                        attributes   = @((New-Attr 'game.map.name' 'SmokeTestMap'))
                                    })
                            }
                        })
                })
        }
    )
}

# --- send ------------------------------------------------------------------------

Write-Host ('Sending to {0} (service.name={1})' -f $Endpoint, $ServiceName)
$results = @(
    (Send-Otlp '/v1/traces' $tracePayload),
    (Send-Otlp '/v1/logs' $logPayload),
    (Send-Otlp '/v1/metrics' $metricPayload)
)

Write-Host ''
Write-Host ('traceId: {0}' -f $traceId)
Write-Host 'Grafana (http://localhost:3000) > Explore:'
Write-Host ('  Tempo      : {0}   or   {{ resource.service.name = "{1}" }}' -f $traceId, $ServiceName)
Write-Host ('  Loki       : {{service_name="{0}"}}' -f $ServiceName)
Write-Host '  Prometheus : {__name__=~"smoke_frame_time.*"}'

if ($results -contains $false) { exit 1 }
