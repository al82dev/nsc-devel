# AB0 T065: an nsc killed while it writes the cache leaves every entry valid or absent, never partial.
#
# Written in T065, run in the final phase (T166). On a copy of the probe project (probe-common.ps1), under the
# shared lock:
#   1. start a cold build (--no-artifact-cache) and watch the cache directory; as soon as a temporary file
#      ("*.tmp*") or a first entry appears, kill the nsc process (no grace period);
#   2. every .nscppidx and .nscppinc present must read back with `nsc --dump-cpp-index` (exit 0); temporary
#      files left by the kill are listed (they are not entries: the loaders only open "<key>.nscppidx/.nscppinc");
#   3. a new build must finish with the exit code of an uninterrupted build of the same copy, and the build after
#      it must hit the index. PASS when 2 and 3 hold.
#
# Usage: probe-cache-interrupted.ps1 [-SourceDir ...] [-ProjectName ...] [-TimeoutSeconds 900]

param(
    [string]$SourceDir      = 'Z:\temp\b3port\probe\x3',
    [string]$ProjectName    = 'x3.nsproj',
    [int]$TimeoutSeconds    = 900
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$probe    = 'interrupted'
$work     = New-AbProbeWorkDir -Probe $probe -SourceDir $SourceDir
$killed   = Join-Path $work 'build-1-killed.log'
$rebuild  = Join-Path $work 'build-2-rebuild.log'
$warm     = Join-Path $work 'build-3-warm.log'
$cacheDir = Get-AbCppCacheDir -WorkDir $work
$details  = @("work=$work")

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $script:AbScriptDir 'ab-lock.ps1')
if ($LASTEXITCODE -ne 0)
{
    throw "probe: could not take the nsc lock"
}
try
{
    $env:TEMP = $script:AbTempDir
    $env:TMP  = $script:AbTempDir
    $arguments = @('--emit-project-oop-exe', (Join-Path $work $ProjectName), '-o',
                   (Join-Path $work 'probe-out\probe.exe'), "--cpp-clang-root=$script:AbClangRoot", '--time',
                   '--no-artifact-cache')
    $quoted = ($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $shell  = Start-Process -FilePath 'cmd.exe' -WorkingDirectory $work -NoNewWindow -PassThru `
        -ArgumentList "/d /c `"`"$script:AbNsc`" $quoted > `"$killed`" 2>&1`""
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $trigger  = $null
    while (-not $shell.HasExited -and (Get-Date) -lt $deadline -and -not $trigger)
    {
        $trigger = Get-ChildItem -LiteralPath $cacheDir -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -like '*.tmp*' -or $_.Extension -eq '.nscppidx' } | Select-Object -First 1
        if (-not $trigger)
        {
            Start-Sleep -Milliseconds 20
        }
    }
    $nsc = Get-CimInstance Win32_Process -Filter "ParentProcessId = $($shell.Id)" |
        Where-Object { $_.Name -eq 'nsc.exe' }
    foreach ($process in @($nsc))
    {
        Stop-Process -Id $process.ProcessId -Force -ErrorAction SilentlyContinue
    }
    $shell.WaitForExit()
    $details += "trigger=$(if ($trigger) { $trigger.Name } else { '(none)' }) killed=$(@($nsc).Count)"
}
finally
{
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $script:AbScriptDir 'ab-unlock.ps1')
}

$entries = @(Get-ChildItem -LiteralPath $cacheDir -File -ErrorAction SilentlyContinue |
    Where-Object { $_.Extension -eq '.nscppidx' -or $_.Extension -eq '.nscppinc' })
$temps   = @(Get-ChildItem -LiteralPath $cacheDir -File -Filter '*.tmp*' -ErrorAction SilentlyContinue)
$allValid = $true
$index = 0
foreach ($entry in $entries)
{
    $dumpExit = Invoke-AbNsc -WorkDir $work -LogPath (Join-Path $work "dump-$index.log") `
        -Arguments @('--dump-cpp-index', $entry.FullName)
    $details += "$($entry.Name): size=$($entry.Length) dump exit=$dumpExit"
    if ($dumpExit -ne 0)
    {
        $allValid = $false
    }
    $index++
}
foreach ($temp in $temps)
{
    $details += "temporary left by the kill: $($temp.Name) size=$($temp.Length)"
}

$rebuildExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $rebuild -NoArtifactCache
$warmExit    = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $warm -NoArtifactCache
$warmHits    = Get-AbCounter -LogPath $warm -Name 'cpp.session.index-hit'
$details    += "rebuild exit=$rebuildExit warm exit=$warmExit warm index-hit=$warmHits"

$pass = $allValid -and ($warmExit -eq $rebuildExit) -and ($warmHits -gt 0)
Write-AbProbeResult -Probe $probe -Pass $pass -Details $details
