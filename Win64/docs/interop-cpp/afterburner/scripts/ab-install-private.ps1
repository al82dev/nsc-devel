# AB0 T006: installs the current build-clang tree into the private prefix
# A:\nsc-devel\Win64\build-clang\afterburner-prefix, never into C:\native-sharp.
#
# Steps: take Z:\temp\nsc-lock, point TEMP and TMP at Z:\temp\afterburner, run
# cmake --install build-clang --prefix <private prefix>, write the output to logs\install-<date>.log, print
# the build id of the installed nsc.exe (nsc --version, still under the lock), release the lock, and exit with
# the install's exit code.

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$abRoot    = Split-Path -Parent $scriptDir
$logDir    = Join-Path $abRoot 'logs'
$cmake     = 'A:\apps\cmake\bin\cmake.exe'
$buildDir  = 'A:\nsc-devel\Win64\build-clang'
$prefix    = 'A:/nsc-devel/Win64/build-clang/afterburner-prefix'
$tempDir   = 'Z:\temp\afterburner'

if (-not (Test-Path -LiteralPath $logDir))
{
    New-Item -ItemType Directory -Path $logDir | Out-Null
}
if (-not (Test-Path -LiteralPath $tempDir))
{
    New-Item -ItemType Directory -Path $tempDir | Out-Null
}

$stamp   = (Get-Date).ToString('yyyyMMdd-HHmmss')
$logPath = Join-Path $logDir "install-$stamp.log"

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'ab-lock.ps1')
if ($LASTEXITCODE -ne 0)
{
    Write-Host "ab-install-private: could not take the lock; nothing was installed."
    exit 2
}

$installExit = 1
$buildIdText = '(not read)'
try
{
    $env:TEMP = $tempDir
    $env:TMP  = $tempDir

    & cmd.exe /d /c "`"$cmake`" --install `"$buildDir`" --prefix `"$prefix`" > `"$logPath`" 2>&1"
    $installExit = $LASTEXITCODE

    $installedNsc = Join-Path ($prefix -replace '/', '\') 'bin\nsc.exe'
    if ($installExit -eq 0 -and (Test-Path -LiteralPath $installedNsc))
    {
        $buildIdText = (& $installedNsc --version 2>&1 | Out-String).Trim()
        Add-Content -LiteralPath $logPath -Value "`n--- nsc --version ---`n$buildIdText"
    }
}
finally
{
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'ab-unlock.ps1')
}

Write-Host "ab-install-private: exit=$installExit log=$logPath"
Write-Host "ab-install-private: installed build:"
Write-Host $buildIdText
exit $installExit
