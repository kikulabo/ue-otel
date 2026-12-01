<#
.SYNOPSIS
    Rigs, textures and assembles a MetaHuman Character asset (in-engine MetaHuman Creator) into a blueprint.

.DESCRIPTION
    Starts the editor with scripts/ue/build_metahuman.py, which quits the editor when done. Needs:
      - "MetaHuman Creator" enabled in OtelSandbox.uproject (Edit > Plugins),
      - "MetaHuman Creator Core Data" installed for the engine (Epic Games Launcher > Library > 5.8 > Options),
      - an Epic account: auto-rigging and texture download are Epic cloud services. If no sign-in is
        remembered yet, an Epic sign-in page opens once; sign in there yourself.
    The editor is NOT started with -unattended so that sign-in page can appear.
    Then build the benchmark level with:

        powershell -ExecutionPolicy Bypass -File scripts\New-MetaHumanBench.ps1 -MetaHuman /Game/MetaHumans/MH_Bench

    ASCII-only on purpose (Windows PowerShell 5.1 reads BOM-less UTF-8 as the ANSI code page).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\Build-MetaHuman.ps1 -Character /Game/MH_Bench
#>
[CmdletBinding()]
param(
    [string]$Character = '/Game/MH_Bench',      # MetaHuman Character asset; created if missing
    [string]$Output = '/Game/MetaHumans',
    [ValidateSet('LOW', 'MEDIUM', 'HIGH')][string]$Quality = 'MEDIUM',
    [ValidateSet('FULL', 'JOINTS')][string]$Rig = 'FULL',
    [string]$Project = '',
    [string]$Editor = 'C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe',
    [int]$TimeoutSeconds = 3600
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $Project) { $Project = Join-Path $PSScriptRoot '..\OtelSandbox\OtelSandbox.uproject' }
$Project = (Resolve-Path $Project).Path
$script = (Resolve-Path (Join-Path $PSScriptRoot 'ue\build_metahuman.py')).Path
$logName = 'OtelMH-build.log'

if (Get-Process UnrealEditor -ErrorAction SilentlyContinue) { throw 'Close the running Unreal Editor first (the character asset must not be open elsewhere).' }

$env:OTEL_MH_CHARACTER = $Character
$env:OTEL_MH_OUTPUT = $Output
$env:OTEL_MH_QUALITY = $Quality
$env:OTEL_MH_RIG = $Rig
try {
    $proc = Start-Process -FilePath $Editor -PassThru -ArgumentList @(
        "`"$Project`"", "-ExecutePythonScript=`"$script`"", '-nosplash', '-NoOtel', "-log=$logName")
}
finally {
    Remove-Item Env:\OTEL_MH_CHARACTER, Env:\OTEL_MH_OUTPUT, Env:\OTEL_MH_QUALITY, Env:\OTEL_MH_RIG -ErrorAction SilentlyContinue
}
Write-Host "Editor started (pid $($proc.Id)); rigging, downloading textures and assembling..."
if (-not $proc.WaitForExit($TimeoutSeconds * 1000)) { throw "Editor did not finish within $TimeoutSeconds s" }

$log = Join-Path (Split-Path $Project -Parent) "Saved\Logs\$logName"
$lines = Select-String -Path $log -Pattern '\[OtelMH\]' | ForEach-Object { $_.Line }
$lines | Write-Host
if (-not ($lines -match 'DONE')) { throw 'MetaHuman was not assembled; see the lines above / the editor log.' }
