# AB0 T064: two nsc processes writing the same cache entries at once leave valid entries and no temporary files.
#
# Written in T064, run in the final phase (T166). This is the one probe that runs two nsc at the same time, on
# purpose: the shared lock is taken ONCE for the pair and released when both have finished, so no other nsc
# runs meanwhile. On a copy of the probe project (probe-common.ps1):
#   1. start two cold builds of the same project at once (--no-artifact-cache, separate -o outputs), so both
#      miss the header cache and both publish the same .nscppidx / .pch / .nscppinc;
#   2. PASS when: both exit with the same code, every .nscppidx and .nscppinc reads back with
#      `nsc --dump-cpp-index` (exit 0), no "*.tmp*" file is left in the cache directory, and a third, warm
#      build hits the index (cpp.session.index-hit > 0) with the same diagnostics as the first build.
#
# Usage: probe-cache-concurrent.ps1 [-SourceDir Z:\temp\b3port\probe\x3] [-ProjectName x3.nsproj]

param(
    [string]$SourceDir   = 'Z:\temp\b3port\probe\x3',
    [string]$ProjectName = 'x3.nsproj'
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$probe = 'concurrent'
$work  = New-AbProbeWorkDir -Probe $probe -SourceDir $SourceDir
$logA  = Join-Path $work 'build-1a-concurrent.log'
$logB  = Join-Path $work 'build-1b-concurrent.log'
$warm  = Join-Path $work 'build-2-warm.log'

function Start-AbConcurrentBuild
{
    param([string]$Output, [string]$LogPath)
    $arguments = @('--emit-project-oop-exe', (Join-Path $work $ProjectName), '-o', $Output,
                   "--cpp-clang-root=$script:AbClangRoot", '--time', '--no-artifact-cache')
    $quoted = ($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    return Start-Process -FilePath 'cmd.exe' -WorkingDirectory $work -NoNewWindow -PassThru `
        -ArgumentList "/d /c `"`"$script:AbNsc`" $quoted > `"$LogPath`" 2>&1`""
}

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $script:AbScriptDir 'ab-lock.ps1')
if ($LASTEXITCODE -ne 0)
{
    throw "probe: could not take the nsc lock"
}
try
{
    $env:TEMP = $script:AbTempDir
    $env:TMP  = $script:AbTempDir
    $processA = Start-AbConcurrentBuild -Output (Join-Path $work 'probe-out-a\probe.exe') -LogPath $logA
    $processB = Start-AbConcurrentBuild -Output (Join-Path $work 'probe-out-b\probe.exe') -LogPath $logB
    # T184 (final phase): without the handle cached while the process lives, ExitCode reads empty after it exits.
    $null = $processA.Handle
    $null = $processB.Handle
    $processA.WaitForExit()
    $processB.WaitForExit()
    $exitA = $processA.ExitCode
    $exitB = $processB.ExitCode
}
finally
{
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $script:AbScriptDir 'ab-unlock.ps1')
}

$cacheDir = Get-AbCppCacheDir -WorkDir $work
$entries  = @(Get-ChildItem -LiteralPath $cacheDir -File -ErrorAction SilentlyContinue |
    Where-Object { $_.Extension -eq '.nscppidx' -or $_.Extension -eq '.nscppinc' })
$orphans  = @(Get-ChildItem -LiteralPath $cacheDir -File -Filter '*.tmp*' -ErrorAction SilentlyContinue)
$details  = @("work=$work", "exit a=$exitA b=$exitB", "entries=$($entries.Count) tmp-orphans=$($orphans.Count)")
$allValid = $true
$index = 0
foreach ($entry in $entries)
{
    $dumpExit = Invoke-AbNsc -WorkDir $work -LogPath (Join-Path $work "dump-$index.log") `
        -Arguments @('--dump-cpp-index', $entry.FullName)
    $details += "$($entry.Name): dump exit=$dumpExit"
    if ($dumpExit -ne 0)
    {
        $allValid = $false
    }
    $index++
}
foreach ($orphan in $orphans)
{
    $details += "orphan: $($orphan.Name)"
}

$warmExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $warm -NoArtifactCache
$warmHits = Get-AbCounter -LogPath $warm -Name 'cpp.session.index-hit'
$sameDiag = Test-AbSameLines -Left (Get-AbDiagnostics -LogPath $logA) -Right (Get-AbDiagnostics -LogPath $warm)
$details += "warm exit=$warmExit index-hit=$warmHits diagnostics identical to build a=$sameDiag"

$pass = ($exitA -eq $exitB) -and ($entries.Count -gt 0) -and $allValid -and ($orphans.Count -eq 0) -and
        ($warmExit -eq $exitA) -and ($warmHits -gt 0) -and $sameDiag
Write-AbProbeResult -Probe $probe -Pass $pass -Details $details
