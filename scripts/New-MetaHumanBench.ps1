<#
.SYNOPSIS
    Builds the MetaHuman benchmark level (/Game/OtelBench/Lvl_MetaHumanBench) for an assembled MetaHuman.

.DESCRIPTION
    Starts the editor, runs scripts/ue/create_metahuman_bench.py (Python Editor Script Plugin must be enabled
    in OtelSandbox.uproject), and the script quits the editor when done. Then measure with:

        powershell -ExecutionPolicy Bypass -File scripts\Measure-Overhead.ps1 -Map /Game/OtelBench/Lvl_MetaHumanBench

    ASCII-only on purpose (Windows PowerShell 5.1 reads BOM-less UTF-8 as the ANSI code page).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\New-MetaHumanBench.ps1 -MetaHuman /Game/MetaHumans/Ada -Count 1
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$MetaHuman,   # content folder, e.g. /Game/MetaHumans/Ada
    [int]$Count = 1,
    [int]$Distance = 150,    # cm from the camera to the MetaHuman(s)
    [int]$EyeHeight = 150,   # cm, camera height
    [string]$Project = '',
    [string]$Editor = 'C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe',
    [int]$TimeoutSeconds = 1800    # first load of a MetaHuman compiles a lot of shaders
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $Project) { $Project = Join-Path $PSScriptRoot '..\OtelSandbox\OtelSandbox.uproject' }
$Project = (Resolve-Path $Project).Path
$script = (Resolve-Path (Join-Path $PSScriptRoot 'ue\create_metahuman_bench.py')).Path
$logName = 'OtelBench-create.log'

# Rebuilding: remove the old level file first. Deleting it from inside the editor leaves the asset registry
# entry behind, and new_level_from_template then refuses ("An asset already exists at this location").
$oldLevel = Join-Path (Split-Path $Project -Parent) 'Content\OtelBench\Lvl_MetaHumanBench.umap'
if (Test-Path $oldLevel) { Remove-Item $oldLevel }

$env:OTEL_BENCH_METAHUMAN = $MetaHuman
$env:OTEL_BENCH_COUNT = [string]$Count
$env:OTEL_BENCH_DISTANCE = [string]$Distance
$env:OTEL_BENCH_EYE_HEIGHT = [string]$EyeHeight
try {
    $proc = Start-Process -FilePath $Editor -PassThru -ArgumentList @(
        "`"$Project`"", "-ExecutePythonScript=`"$script`"", '-unattended', '-nosplash', '-NoOtel', "-log=$logName")
}
finally {
    Remove-Item Env:\OTEL_BENCH_METAHUMAN, Env:\OTEL_BENCH_COUNT, Env:\OTEL_BENCH_DISTANCE, Env:\OTEL_BENCH_EYE_HEIGHT -ErrorAction SilentlyContinue
}
Write-Host "Editor started (pid $($proc.Id)); waiting for the script to finish (first run compiles shaders)..."
if (-not $proc.WaitForExit($TimeoutSeconds * 1000)) { throw "Editor did not finish within $TimeoutSeconds s" }

$log = Join-Path (Split-Path $Project -Parent) "Saved\Logs\$logName"
$lines = Select-String -Path $log -Pattern '\[OtelBench\]' | ForEach-Object { $_.Line }
$lines | Write-Host
if (-not ($lines -match 'DONE')) { throw 'Level was not created; see the lines above / the editor log.' }
