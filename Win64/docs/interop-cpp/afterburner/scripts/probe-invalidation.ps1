# AB0 T067: changing the contents of a header while keeping its size invalidates .nscppidx and .cppdeps.
#
# Written in T067, run in the final phase (T167). Works on a copy of the tr1 probe (its own header, tr1.hpp): the
# copied project file is rewritten to name the copied header and include directory, so the original is never
# read by nsc nor modified. Artifact cache ON (it holds the .cppdeps sidecar).
#   1. cold build, then a warm build (reference: no "trace cppdeps-miss" expected, the bundle is reused);
#   2. change the last byte of the copied tr1.hpp (newline <-> space): same size, other contents. With
#      -KeepMtime its last-write time is put back too, which is the case the size+mtime fast path of
#      verifyDependenciesFresh (CppHeaderIndexReader.cpp) cannot see; the result is recorded either way;
#   3. build again. PASS when: a "trace cppdeps-miss" line appears (the sidecar no longer matches) and the
#      header index of tr1 is not served (cpp.session.full-parse > 0), with the cold build's exit code.
#
# Usage: probe-invalidation.ps1 [-KeepMtime] [-SourceDir Z:\temp\b3port\probe\tr1] [-ProjectName tr1.nsproj]

param(
    [switch]$KeepMtime,
    [string]$SourceDir   = 'Z:\temp\b3port\probe\tr1',
    [string]$ProjectName = 'tr1.nsproj',
    [string]$HeaderName  = 'tr1.hpp'
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$probe = if ($KeepMtime) { 'invalidation-keepmtime' } else { 'invalidation' }
$work  = New-AbProbeWorkDir -Probe $probe -SourceDir $SourceDir

# Point the copied project at the copied header and include directory (forward slashes, as the project uses).
$projectPath  = Join-Path $work $ProjectName
$sourceSlash  = $SourceDir.Replace('\', '/').TrimEnd('/')
$workSlash    = $work.Replace('\', '/')
$projectText  = [System.IO.File]::ReadAllText($projectPath)
$redirected   = $projectText.Replace($sourceSlash, $workSlash)
[System.IO.File]::WriteAllText($projectPath, $redirected, (New-Object System.Text.UTF8Encoding($false)))

$cold    = Join-Path $work 'build-1-cold.log'
$warm    = Join-Path $work 'build-2-warm.log'
$changed = Join-Path $work 'build-3-changed.log'

$coldExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $cold
$warmExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $warm

$header   = Join-Path $work $HeaderName
$before   = Get-Item -LiteralPath $header
$mtime    = $before.LastWriteTimeUtc
$bytes    = [System.IO.File]::ReadAllBytes($header)
$last     = $bytes.Length - 1
$bytes[$last] = if ($bytes[$last] -eq 10) { [byte]32 } else { [byte]10 }
[System.IO.File]::WriteAllBytes($header, $bytes)
if ($KeepMtime)
{
    (Get-Item -LiteralPath $header).LastWriteTimeUtc = $mtime
}
$after = Get-Item -LiteralPath $header

$changedExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $changed

$warmMisses    = @(Get-Content -LiteralPath $warm | Where-Object { $_ -like 'trace cppdeps-miss *' })
$changedMisses = @(Get-Content -LiteralPath $changed | Where-Object { $_ -like 'trace cppdeps-miss *' })
$changedParses = Get-AbCounter -LogPath $changed -Name 'cpp.session.full-parse'
$details = @(
    "work=$work keep-mtime=$KeepMtime redirected-project=$($projectText -ne $redirected)",
    "header size before=$($before.Length) after=$($after.Length) mtime kept=$($after.LastWriteTimeUtc -eq $mtime)",
    "exit cold=$coldExit warm=$warmExit changed=$changedExit",
    "cppdeps-miss traces warm=$($warmMisses.Count) changed=$($changedMisses.Count)",
    "full-parse changed=$changedParses")
$details += $changedMisses

$pass = ($projectText -ne $redirected) -and ($before.Length -eq $after.Length) -and ($changedMisses.Count -gt 0) -and
        ($changedParses -gt 0) -and ($changedExit -eq $coldExit)
Write-AbProbeResult -Probe $probe -Pass $pass -Details $details
