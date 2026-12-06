# AB0 T062: a cache entry whose magic or format version does not match is rejected.
#
# Written in T062, run in the final phase (T166). On a copy of the probe project (probe-common.ps1), with
# --no-artifact-cache on every build so every build opens its C/C++ sessions:
#   1. cold build, then a warm build as the hit reference (cpp.session.index-hit > 0);
#   2. -Field Magic: overwrite the first 8 bytes of every .nscppidx and .nscppinc with "BADMAGIC";
#      -Field Version: add 1 to the 32-bit version at offset 8 of every .nscppidx and .nscppinc;
#   3. build again. PASS when: same exit code as the cold build, cpp.session.index-hit = 0,
#      cpp.session.full-parse > 0, and the same compiler diagnostics as the cold build.
#
# Usage: probe-cache-badmagic.ps1 [-Field Magic|Version] [-SourceDir ...] [-ProjectName ...]

param(
    [ValidateSet('Magic', 'Version')]
    [string]$Field       = 'Magic',
    [string]$SourceDir   = 'Z:\temp\b3port\probe\x3',
    [string]$ProjectName = 'x3.nsproj'
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

function Set-AbBadIdentity
{
    param([string]$Path, [int]$VersionOffset)
    if ($Field -eq 'Magic')
    {
        Set-AbBytes -Path $Path -Offset 0 -Bytes ([System.Text.Encoding]::ASCII.GetBytes('BADMAGIC'))
        return
    }
    $all     = [System.IO.File]::ReadAllBytes($Path)
    $version = [System.BitConverter]::ToUInt32($all, $VersionOffset)
    Set-AbBytes -Path $Path -Offset $VersionOffset -Bytes ([System.BitConverter]::GetBytes([uint32]($version + 1)))
}

$probe = "bad$($Field.ToLowerInvariant())"
$work  = New-AbProbeWorkDir -Probe $probe -SourceDir $SourceDir
$cold  = Join-Path $work 'build-1-cold.log'
$warm  = Join-Path $work 'build-2-warm.log'
$bad   = Join-Path $work "build-3-$probe.log"

$coldExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $cold -NoArtifactCache
$warmExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $warm -NoArtifactCache

$cacheDir = Get-AbCppCacheDir -WorkDir $work
$indexes  = @(Get-ChildItem -LiteralPath $cacheDir -Filter '*.nscppidx' -File -ErrorAction SilentlyContinue)
$incs     = @(Get-ChildItem -LiteralPath $cacheDir -Filter '*.nscppinc' -File -ErrorAction SilentlyContinue)
foreach ($file in $indexes)
{
    Set-AbBadIdentity -Path $file.FullName -VersionOffset $script:AbIdxVersionOffset
}
foreach ($file in $incs)
{
    Set-AbBadIdentity -Path $file.FullName -VersionOffset $script:AbIncVersionOffset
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
    "work=$work field=$Field",
    "exit cold=$coldExit warm=$warmExit $probe=$badExit",
    "altered nscppidx=$($indexes.Count) nscppinc=$($incs.Count)",
    "index-hit warm=$warmHits $probe=$badHits; full-parse $probe=$badParses",
    "diagnostics cold=$($diagCold.Count) $probe=$($diagBad.Count) identical=$sameDiag")
