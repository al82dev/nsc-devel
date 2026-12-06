# AB0 T063: a .nscppinc truncated to half its size is rejected without harm and rewritten whole.
#
# Written in T063, run in the final phase (T166). On a copy of the probe project (probe-common.ps1), with
# --no-artifact-cache on every build so every build opens its C/C++ sessions:
#   1. cold build, then a warm one (the warm one writes the .nscppinc files when the project deduces templates or
#      macro calls);
#   2. truncate every .nscppinc to half its size; `nsc --dump-cpp-index` on it must now fail;
#   3. build again. PASS when: same exit code and same compiler diagnostics as the cold build, and every
#      .nscppinc reads back whole afterwards (`--dump-cpp-index` exit 0), or is absent, never left truncated.
#
# Usage: probe-cache-truncated.ps1 [-SourceDir Z:\temp\b3port\probe\x3] [-ProjectName x3.nsproj]

param(
    [string]$SourceDir   = 'Z:\temp\b3port\probe\x3',
    [string]$ProjectName = 'x3.nsproj'
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$probe = 'truncated'
$work  = New-AbProbeWorkDir -Probe $probe -SourceDir $SourceDir
$cold  = Join-Path $work 'build-1-cold.log'
$after = Join-Path $work 'build-2-truncated.log'

$coldExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $cold -NoArtifactCache
# T184 (final phase): only a session served from the header index (IndexedCppSession) saves a .nscppinc, so a cold
# build leaves none; a second build, warm and without the artifact cache, writes them before they are truncated.
$seed = Join-Path $work 'build-1b-warm-seed.log'
$null = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $seed -NoArtifactCache

$cacheDir = Get-AbCppCacheDir -WorkDir $work
$incs     = @(Get-ChildItem -LiteralPath $cacheDir -Filter '*.nscppinc' -File -ErrorAction SilentlyContinue)
$details  = @("work=$work", "nscppinc files=$($incs.Count)")
$truncatedUnreadable = $true
$index = 0
foreach ($file in $incs)
{
    $stream = [System.IO.File]::Open($file.FullName, 'Open', 'ReadWrite', 'None')
    try
    {
        $stream.SetLength([int64]($stream.Length / 2))
    }
    finally
    {
        $stream.Dispose()
    }
    $dumpLog  = Join-Path $work "dump-truncated-$index.log"
    $dumpExit = Invoke-AbNsc -WorkDir $work -LogPath $dumpLog -Arguments @('--dump-cpp-index', $file.FullName)
    $details += "truncated $($file.Name): dump exit=$dumpExit"
    if ($dumpExit -eq 0)
    {
        $truncatedUnreadable = $false
    }
    $index++
}

$afterExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $after -NoArtifactCache

$wholeAfter = $true
$index = 0
foreach ($file in $incs)
{
    if (-not (Test-Path -LiteralPath $file.FullName))
    {
        $details += "after $($file.Name): absent"
        continue
    }
    $dumpLog  = Join-Path $work "dump-after-$index.log"
    $dumpExit = Invoke-AbNsc -WorkDir $work -LogPath $dumpLog -Arguments @('--dump-cpp-index', $file.FullName)
    $details += "after $($file.Name): size=$((Get-Item -LiteralPath $file.FullName).Length) dump exit=$dumpExit"
    if ($dumpExit -ne 0)
    {
        $wholeAfter = $false
    }
    $index++
}

$diagCold  = Get-AbDiagnostics -LogPath $cold
$diagAfter = Get-AbDiagnostics -LogPath $after
$sameDiag  = Test-AbSameLines -Left $diagCold -Right $diagAfter
$details  += "exit cold=$coldExit truncated=$afterExit; diagnostics identical=$sameDiag"

$pass = ($incs.Count -gt 0) -and $truncatedUnreadable -and ($afterExit -eq $coldExit) -and $sameDiag -and $wholeAfter
Write-AbProbeResult -Probe $probe -Pass $pass -Details $details
