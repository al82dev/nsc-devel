# AB0 T061: a cache entry whose configHash does not match is rejected, and Clang's diagnostics stay the same.
#
# Written in T061, run in the final phase (T166). Steps, on a copy of the probe project (probe-common.ps1):
#   (all builds use --no-artifact-cache, so every build opens its C/C++ sessions)
#   1. cold build: fills obj\nativesharp\cpp-cache with .nscppidx (and .nscppinc when templates are deduced);
#   2. warm build: reference for the hit path (counter cpp.session.index-hit > 0);
#   3. flip every bit of the configHash of each .nscppidx (offset 80) and .nscppinc (offset 12);
#   4. build again. PASS when: the exit code equals the cold build's, no index entry is a hit
#      (cpp.session.index-hit = 0, cpp.session.full-parse > 0), and the compiler diagnostics equal the cold build's.
#
# Usage: probe-cache-badhash.ps1 [-SourceDir Z:\temp\b3port\probe\x3] [-ProjectName x3.nsproj]

param(
    [string]$SourceDir   = 'Z:\temp\b3port\probe\x3',
    [string]$ProjectName = 'x3.nsproj'
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$probe = 'badhash'
$work  = New-AbProbeWorkDir -Probe $probe -SourceDir $SourceDir
$cold  = Join-Path $work 'build-1-cold.log'
$warm  = Join-Path $work 'build-2-warm.log'
$bad   = Join-Path $work 'build-3-badhash.log'

$coldExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $cold -NoArtifactCache
$warmExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $warm -NoArtifactCache

$cacheDir = Get-AbCppCacheDir -WorkDir $work
$indexes  = @(Get-ChildItem -LiteralPath $cacheDir -Filter '*.nscppidx' -File -ErrorAction SilentlyContinue)
$incs     = @(Get-ChildItem -LiteralPath $cacheDir -Filter '*.nscppinc' -File -ErrorAction SilentlyContinue)
foreach ($file in $indexes)
{
    Invert-AbBytes -Path $file.FullName -Offset $script:AbIdxConfigHashOffset -Count 32
}
foreach ($file in $incs)
{
    Invert-AbBytes -Path $file.FullName -Offset $script:AbIncConfigHashOffset -Count 32
}

$badExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $bad -NoArtifactCache

$warmHits  = Get-AbCounter -LogPath $warm -Name 'cpp.session.index-hit'
$badHits   = Get-AbCounter -LogPath $bad -Name 'cpp.session.index-hit'
$badParses = Get-AbCounter -LogPath $bad -Name 'cpp.session.full-parse'
$diagCold  = Get-AbDiagnostics -LogPath $cold
$diagBad   = Get-AbDiagnostics -LogPath $bad
$sameDiag  = Test-AbSameLines -Left $diagCold -Right $diagBad

$pass = ($indexes.Count -gt 0) -and ($warmHits -gt 0) -and ($badExit -eq $coldExit) -and ($badHits -eq 0) -and
        ($badParses -gt 0) -and $sameDiag
Write-AbProbeResult -Probe $probe -Pass $pass -Details @(
    "work=$work",
    "exit cold=$coldExit warm=$warmExit badhash=$badExit",
    "corrupted nscppidx=$($indexes.Count) nscppinc=$($incs.Count)",
    "index-hit warm=$warmHits badhash=$badHits; full-parse badhash=$badParses",
    "diagnostics cold=$($diagCold.Count) badhash=$($diagBad.Count) identical=$sameDiag")
