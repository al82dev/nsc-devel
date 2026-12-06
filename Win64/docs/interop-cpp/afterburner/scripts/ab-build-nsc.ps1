# AB0 T005: builds nsc (build-clang, Ninja, Release) under the shared lock.
#
# Steps: take Z:\temp\nsc-lock with ab-lock.ps1, point TEMP and TMP at Z:\temp\afterburner, run
# cmake --build build-clang, write the whole output to logs\build-<date>[-<tag>].log, release the lock with
# ab-unlock.ps1, and exit with the build's exit code. The build configuration itself is not touched.
#
# Usage: ab-build-nsc.ps1 [-Tag T0NN]

param(
    [string]$Tag = ''
)

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$abRoot    = Split-Path -Parent $scriptDir
$logDir    = Join-Path $abRoot 'logs'
$cmake     = 'A:\apps\cmake\bin\cmake.exe'
$buildDir  = 'A:\nsc-devel\Win64\build-clang'
$tempDir   = 'Z:\temp\afterburner'

if (-not (Test-Path -LiteralPath $logDir))
{
    New-Item -ItemType Directory -Path $logDir | Out-Null
}
if (-not (Test-Path -LiteralPath $tempDir))
{
    New-Item -ItemType Directory -Path $tempDir | Out-Null
}

$stamp = (Get-Date).ToString('yyyyMMdd-HHmmss')
$name  = "build-$stamp"
if ($Tag -ne '')
{
    $name = "$name-$Tag"
}
$logPath = Join-Path $logDir "$name.log"

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'ab-lock.ps1')
if ($LASTEXITCODE -ne 0)
{
    Write-Host "ab-build-nsc: could not take the lock; nothing was built."
    exit 2
}

$buildExit = 1
try
{
    $env:TEMP = $tempDir
    $env:TMP  = $tempDir

    # Run through cmd so that stdout and stderr of the native build land in the log unchanged.
    & cmd.exe /d /c "`"$cmake`" --build `"$buildDir`" > `"$logPath`" 2>&1"
    $buildExit = $LASTEXITCODE
}
finally
{
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'ab-unlock.ps1')
}

$warnings = (Select-String -LiteralPath $logPath -Pattern 'warning:' -SimpleMatch).Count
$errors   = (Select-String -LiteralPath $logPath -Pattern 'error:' -SimpleMatch).Count
Write-Host "ab-build-nsc: exit=$buildExit warnings=$warnings errors=$errors log=$logPath"
exit $buildExit
