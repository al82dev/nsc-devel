# AB0 final phase (T159 and following): runs one nsc under the shared lock with TEMP and TMP in Z:\temp\afterburner,
# writes its standard output and error to -LogPath, and appends a summary line with the exit code, the wall time and
# the peak working set (sampled every 100 ms while it runs) to -LogPath.summary.
#
# Usage: ab-run-nsc.ps1 -WorkDir <dir> -LogPath <file> [-Nsc <nsc.exe>] -ArgumentLine '<nsc command line>'
# (one string: PowerShell would take a bare -o of nsc as its own -OutVariable).

param(
    [Parameter(Mandatory = $true)][string]$WorkDir,
    [Parameter(Mandatory = $true)][string]$LogPath,
    [string]$Nsc = 'A:\nsc-devel\Win64\build-clang\afterburner-prefix\bin\nsc.exe',
    [Parameter(Mandatory = $true)][string]$ArgumentLine
)

$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$tempDir = 'Z:\temp\afterburner'

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'ab-lock.ps1')
if ($LASTEXITCODE -ne 0)
{
    Write-Host 'ab-run-nsc: could not take the lock; nothing ran.'
    exit 2
}
$exitCode = 1
try
{
    $env:TEMP = $tempDir
    $env:TMP  = $tempDir
    $quoted = $ArgumentLine
    $errorPath = "$LogPath.stderr"
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $process = Start-Process -FilePath $Nsc -ArgumentList $quoted -WorkingDirectory $WorkDir -NoNewWindow `
        -RedirectStandardOutput $LogPath -RedirectStandardError $errorPath -PassThru
    $handle = $process.Handle
    $peak = 0
    while (-not $process.HasExited)
    {
        try
        {
            $process.Refresh()
            if ($process.PeakWorkingSet64 -gt $peak) { $peak = $process.PeakWorkingSet64 }
        }
        catch { }
        Start-Sleep -Milliseconds 100
    }
    $process.WaitForExit()
    $watch.Stop()
    $exitCode = $process.ExitCode
    if (Test-Path -LiteralPath $errorPath)
    {
        Get-Content -LiteralPath $errorPath | Add-Content -LiteralPath $LogPath
    }
    $summary = "exit=$exitCode seconds=$([math]::Round($watch.Elapsed.TotalSeconds, 2)) " +
        "peak_working_set_mb=$([math]::Round($peak / 1MB, 1)) args=$quoted"
    Set-Content -LiteralPath "$LogPath.summary" -Value $summary -Encoding utf8
    Write-Host "ab-run-nsc: $summary"
}
finally
{
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'ab-unlock.ps1') | Out-Null
}
exit $exitCode
