<#
.SYNOPSIS
    A/B-measures OtelLite's overhead: the same game run with OtelLite ON and OFF (-NoOtel).

.DESCRIPTION
    Each run starts the project with -game, uncapped frame rate, and lets Unreal's own CSV profiler
    (independent of OtelLite) capture -Frames frames, then exit by itself. Runs alternate ON / OFF to
    spread out thermal and background noise. The first -SkipFrames frames (loading, shader/PSO warm-up)
    are dropped before computing the stats.

    OtelLite also measures itself (otellite.self.time); for ON runs this script picks the
    "us/frame" summary line from the log.

    Backend should be running (docker compose up) so the ON runs really export.
    ASCII-only on purpose (Windows PowerShell 5.1 reads BOM-less UTF-8 as the ANSI code page).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\Measure-Overhead.ps1 -Runs 2
#>
[CmdletBinding()]
param(
    [string]$Project = '',   # default: ..\OtelSandbox\OtelSandbox.uproject next to this script
    [string]$Editor = 'C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe',
    [int]$Runs = 2,          # pairs of ON/OFF runs
    [int]$Frames = 6000,
    [int]$SkipFrames = 1500,
    [int]$TimeoutSeconds = 300,
    [string]$Map = '',       # e.g. /Game/OtelBench/Lvl_MetaHumanBench (default: the project's default map)
    [string]$Tag = 'overhead', # prefix of the CSV / log names, so different maps do not overwrite each other
    [switch]$AnalyzeOnly     # re-analyze the CSVs/logs of a previous measurement without running the game
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# (Windows PowerShell 5.1: $PSScriptRoot is empty inside param() defaults.)
if (-not $Project) { $Project = Join-Path $PSScriptRoot '..\OtelSandbox\OtelSandbox.uproject' }
$Project = (Resolve-Path $Project).Path
$ProjectDir = Split-Path $Project -Parent
$CsvDir = Join-Path $ProjectDir 'Saved\Profiling\CSV'
$LogDir = Join-Path $ProjectDir 'Saved\Logs'

function Get-Percentile([double[]]$Sorted, [double]$P) {
    if ($Sorted.Count -eq 0) { return [double]::NaN }
    $index = [Math]::Min($Sorted.Count - 1, [Math]::Max(0, [int][Math]::Ceiling($P * $Sorted.Count) - 1))
    return $Sorted[$index]
}

function Read-CsvProfile([string]$Path, [int]$Skip) {
    # Layout: header row, one row per frame, the FINAL header row, then a metadata row ([HasHeaderRowAtEnd]).
    # Stats that first appear mid-capture are appended as new columns, so early rows are shorter and only the
    # header at the end lists every column (existing column indices never move).
    # Column 0 is EVENTS (usually empty), so a frame row is "FrameTime parses as a number".
    $lines = Get-Content $Path
    $headerLine = $lines[0]
    for ($i = $lines.Count - 1; $i -gt 0; $i--) { if ($lines[$i].StartsWith('EVENTS,')) { $headerLine = $lines[$i]; break } }
    $header = $headerLine.Split(',')
    $columns = @{}
    for ($i = 0; $i -lt $header.Count; $i++) { $columns[$header[$i].Trim()] = $i }
    $frameCol = $columns['FrameTime']
    $rows = New-Object System.Collections.Generic.List[string[]]
    $number = 0.0
    for ($i = 1; $i -lt $lines.Count; $i++) {
        $fields = $lines[$i].Split(',')
        if ($fields.Count -gt $frameCol -and
            [double]::TryParse($fields[$frameCol], [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$number)) {
            $rows.Add($fields)
        }
    }
    $result = @{}
    foreach ($name in 'FrameTime', 'GameThreadTime', 'RenderThreadTime', 'RHIThreadTime', 'GPUTime') {
        if (-not $columns.ContainsKey($name)) { continue }
        $col = $columns[$name]
        $values = New-Object System.Collections.Generic.List[double]
        for ($r = $Skip; $r -lt $rows.Count; $r++) {
            if ($rows[$r].Count -gt $col -and $rows[$r][$col] -ne '') {   # short row = stat did not exist yet
                $values.Add([double]::Parse($rows[$r][$col], [Globalization.CultureInfo]::InvariantCulture))
            }
        }
        $sorted = $values.ToArray(); [Array]::Sort($sorted)
        $mean = if ($sorted.Count) { ($sorted | Measure-Object -Average).Average } else { [double]::NaN }
        $result[$name] = [pscustomobject]@{ Mean = $mean; P99 = (Get-Percentile $sorted 0.99); Count = $sorted.Count }
    }
    return $result
}

$results = New-Object System.Collections.Generic.List[object]
for ($run = 1; $run -le $Runs; $run++) {
    # Alternate which mode goes first so warm-up / boost effects do not always favor the same mode.
    $order = if ($run % 2 -eq 1) { @('on', 'off') } else { @('off', 'on') }
    foreach ($mode in $order) {
        $name = "$Tag-$mode-$run"
        $csvName = "$name.csv"
        $execCmds = "t.MaxFPS 0, CsvProfile EXITONCOMPLETION, CsvProfile STARTFILE=$csvName, CsvProfile FRAMES=$Frames"
        $args = @("`"$Project`"")
        if ($Map) { $args += $Map }   # map right after the project = the map to open
        $args += @('-game', '-windowed', '-ResX=1280', '-ResY=720', "-log=$name.log", "-ExecCmds=`"$execCmds`"")
        if ($mode -eq 'off') { $args += '-NoOtel' }

        if (-not $AnalyzeOnly) {
            Remove-Item (Join-Path $CsvDir $csvName) -ErrorAction SilentlyContinue
            Write-Host ("[{0}] run {1}/{2} OtelLite {3}: capturing {4} frames..." -f (Get-Date -Format HH:mm:ss), $run, $Runs, $mode.ToUpper(), $Frames)
            $proc = Start-Process -FilePath $Editor -ArgumentList $args -PassThru
            if (-not $proc.WaitForExit($TimeoutSeconds * 1000)) {
                [void]$proc.CloseMainWindow(); [void]$proc.WaitForExit(30000)
                Write-Warning "$name timed out"
            }
        }

        $csvPath = Join-Path $CsvDir $csvName
        if (-not (Test-Path $csvPath)) { Write-Warning "$name produced no CSV ($csvPath)"; continue }
        $stats = Read-CsvProfile $csvPath $SkipFrames

        $selfUs = [double]::NaN
        if ($mode -eq 'on') {
            $m = Select-String -Path (Join-Path $LogDir "$name.log") -Pattern 'self time on the game thread: .* = ([0-9.]+) us/frame' | Select-Object -Last 1
            if ($m) { $selfUs = [double]$m.Matches[0].Groups[1].Value }
        }
        $results.Add([pscustomobject]@{
            Run = $run; OtelLite = $mode
            Frames = $stats['FrameTime'].Count
            FrameMs = $stats['FrameTime'].Mean; FrameP99 = $stats['FrameTime'].P99
            GameMs = $stats['GameThreadTime'].Mean; GameP99 = $stats['GameThreadTime'].P99
            RenderMs = $stats['RenderThreadTime'].Mean
            GpuMs = $(if ($stats.ContainsKey('GPUTime')) { $stats['GPUTime'].Mean } else { [double]::NaN })
            SelfUsPerFrame = $selfUs
        })
    }
}

Write-Host ''
Write-Host 'Per run (ms; first' $SkipFrames 'frames dropped):'
$results | Format-Table Run, OtelLite, Frames,
    @{ n = 'Frame'; e = { '{0:N3}' -f $_.FrameMs } }, @{ n = 'Frame p99'; e = { '{0:N3}' -f $_.FrameP99 } },
    @{ n = 'Game'; e = { '{0:N3}' -f $_.GameMs } }, @{ n = 'Game p99'; e = { '{0:N3}' -f $_.GameP99 } },
    @{ n = 'Render'; e = { '{0:N3}' -f $_.RenderMs } }, @{ n = 'GPU'; e = { '{0:N3}' -f $_.GpuMs } },
    @{ n = 'OtelLite us/frame'; e = { if ([double]::IsNaN($_.SelfUsPerFrame)) { '' } else { '{0:N2}' -f $_.SelfUsPerFrame } } } -AutoSize | Out-String | Write-Host

Write-Host 'Average over runs (ms) - compare the ON-OFF difference with the spread between runs of the same mode:'
foreach ($mode in 'on', 'off') {
    $r = @($results | Where-Object OtelLite -eq $mode)
    if ($r.Count -eq 0) { continue }
    '{0,-4} frame {1:N3} (p99 {2:N3})  game {3:N3} (p99 {4:N3})' -f $mode.ToUpper(),
        ($r | Measure-Object FrameMs -Average).Average, ($r | Measure-Object FrameP99 -Average).Average,
        ($r | Measure-Object GameMs -Average).Average, ($r | Measure-Object GameP99 -Average).Average | Write-Host
}
