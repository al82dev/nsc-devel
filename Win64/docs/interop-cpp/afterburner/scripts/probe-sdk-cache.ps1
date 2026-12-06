# AB0 I3 (T157): the SDK cache is prepared once and then consumed from another place and with the sysroot elsewhere.
#
#   1. Prepare: nsc --build-cpp-cache sdk-cache-manifest.txt --out-cache=<work>\cache-a
#   2. Consume: build a copy of the project with --cpp-header-cache=<work>\cache-a
#   3. Cache moved: copy cache-a to <work>\moved\cache-b and build again with --cpp-header-cache=<cache-b>
#   4. Sysroot moved: copy A:\vc2026-runtime to <work>\sysroot-copy, rewrite the copy of the project to include
#      from there, and build again with --cpp-header-cache=<cache-b>
#   5. T229: verdict lines: step 3 must hit; step 4 must be a clean miss (exit 0, named misses, no index hit, no
#      "record alias cannot yet be resolved" from a session that mixed both SDK copies).
#
# Each build runs with --time; the report keeps its exit code, wall time and the cache counter and trace lines
# (cpp.*, cpp-index-*, cppdeps-*), so step 3 and 4 show whether the prepared cache was used (a hit) or ignored.
#
# Written during the tandas and NOT run there: it runs in the final phase (T181), with the nsc of the private
# prefix. Everything is copied under afterburner\probe-work\sdk-cache-<stamp>; the tutorial originals, the
# manifest's projects and A:\vc2026-runtime are only read. Nothing is moved or deleted: "moved" means copied to
# another path. Every nsc run goes through Invoke-AbNsc (shared lock, TEMP and TMP in Z:\temp\afterburner).
#
# `nsc build` does not accept --cpp-header-cache (ProjectCommands.cpp, "unknown build option"), so the builds use
# the project command line form --emit-project-oop-exe <project> -o <exe>, which reads the global options.
#
# Usage: probe-sdk-cache.ps1 [-Project <.nsproj>] [-ClangRoot <dir>]
#   -Project   the project to build; default: the first one of the manifest.
#   -ClangRoot passed as --cpp-clang-root when given; by default nsc uses its own installation (T140).

param(
    [string]$Project,
    [string]$ClangRoot
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$manifest = Join-Path $script:AbRoot 'sdk-cache-manifest.txt'
if (-not $Project)
{
    $Project = Get-Content -LiteralPath $manifest |
        Where-Object { $_.Trim() -ne '' -and -not $_.TrimStart().StartsWith('#') } |
        Select-Object -First 1
}
$sysroot = 'A:\vc2026-runtime'

$stamp = (Get-Date).ToString('yyyyMMdd-HHmmss')
$work = Join-Path (Join-Path $script:AbRoot 'probe-work') "sdk-cache-$stamp"
New-Item -ItemType Directory -Path $work | Out-Null
$report = Join-Path $work 'probe-sdk-cache.txt'
"probe-sdk-cache $(Get-Date -Format s) project=$Project" | Set-Content -LiteralPath $report -Encoding utf8

$rootArguments = @()
if ($ClangRoot) { $rootArguments = @("--cpp-clang-root=$ClangRoot") }

function Write-AbStep
{
    param([string]$Label, [int]$Exit, [double]$Seconds, [string]$Log)

    "[$Label] exit=$Exit seconds=$([math]::Round($Seconds, 2)) log=$Log" |
        Add-Content -LiteralPath $report -Encoding utf8
    if (Test-Path -LiteralPath $Log)
    {
        Get-Content -LiteralPath $Log |
            Where-Object { $_ -match 'cpp\.|cpp-index|cppdeps|cpp-cache' } |
            ForEach-Object { "[$Label]   $_" } |
            Add-Content -LiteralPath $report -Encoding utf8
    }
}

# T184 (final phase): a tutorial project names `../<sibling>` folders, and nsc accepts only project-relative
# items. The copy is a folder holding the project folder and a copy of every sibling it names (obj\ and bin# left out); the original tree is only read.
function New-AbProjectCopy
{
    param([string]$Probe)

    $sourceDir = Split-Path -Parent $Project
    $parentDir = Split-Path -Parent $sourceDir
    $stamp = (Get-Date).ToString('yyyyMMdd-HHmmss')
    $root = Join-Path (Join-Path $script:AbRoot 'probe-work') "$Probe-$stamp"
    New-Item -ItemType Directory -Path $root | Out-Null
    $text = Get-Content -LiteralPath $Project -Raw
    $folders = @(Split-Path -Leaf $sourceDir) +
        @([regex]::Matches($text, '"\.\./([^/"]+)/') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    foreach ($folder in $folders)
    {
        $target = Join-Path $root $folder
        New-Item -ItemType Directory -Path $target | Out-Null
        Get-ChildItem -LiteralPath (Join-Path $parentDir $folder) -Force |
            Where-Object { $_.Name -ne 'obj' -and $_.Name -ne 'bin' } |
            ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $target -Recurse }
    }
    return (Join-Path $root (Split-Path -Leaf $sourceDir))
}

function Invoke-AbProbeBuild
{
    param([string]$Label, [string]$ProjectDir, [string]$ProjectFile, [string]$CacheDir)

    $log = Join-Path $work "$Label.log"
    $exe = Join-Path $work "$Label\out.exe"
    New-Item -ItemType Directory -Path (Split-Path -Parent $exe) -Force | Out-Null
    # --no-artifact-cache: a compilation-bundle hit opens no C/C++ session, and the probe is about the sessions.
    $arguments = $rootArguments + @("--cpp-header-cache=$CacheDir", '--time', '--no-artifact-cache',
        '--emit-project-oop-exe', $ProjectFile, '-o', $exe)
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $exit = Invoke-AbNsc -WorkDir $ProjectDir -Arguments $arguments -LogPath $log
    $watch.Stop()
    Write-AbStep -Label $Label -Exit $exit -Seconds $watch.Elapsed.TotalSeconds -Log $log
}

# 1. Prepare the cache from the manifest.
$cacheA = Join-Path $work 'cache-a'
New-Item -ItemType Directory -Path $cacheA | Out-Null
$prepareLog = Join-Path $work 'prepare.log'
$watch = [System.Diagnostics.Stopwatch]::StartNew()
$prepareExit = Invoke-AbNsc -WorkDir $work -LogPath $prepareLog `
    -Arguments ($rootArguments + @('--time', '--build-cpp-cache', $manifest, "--out-cache=$cacheA"))
$watch.Stop()
Write-AbStep -Label 'prepare' -Exit $prepareExit -Seconds $watch.Elapsed.TotalSeconds -Log $prepareLog
$cacheBytes = (Get-ChildItem -LiteralPath $cacheA -Recurse -File | Measure-Object -Property Length -Sum).Sum
"[prepare] cache files=$((Get-ChildItem -LiteralPath $cacheA -Recurse -File).Count) bytes=$cacheBytes" |
    Add-Content -LiteralPath $report -Encoding utf8

# 2. Consume it from a copy of the project.
$projectCopy = New-AbProjectCopy -Probe 'sdk-cache-project'
$projectFile = Join-Path $projectCopy (Split-Path -Leaf $Project)
Invoke-AbProbeBuild -Label 'consume' -ProjectDir $projectCopy -ProjectFile $projectFile -CacheDir $cacheA

# 3. The cache at another path (a copy).
$cacheB = Join-Path $work 'moved\cache-b'
New-Item -ItemType Directory -Path (Split-Path -Parent $cacheB) | Out-Null
Copy-Item -LiteralPath $cacheA -Destination $cacheB -Recurse
$projectCopy2 = New-AbProjectCopy -Probe 'sdk-cache-project-moved-cache'
Invoke-AbProbeBuild -Label 'cache-moved' -ProjectDir $projectCopy2 `
    -ProjectFile (Join-Path $projectCopy2 (Split-Path -Leaf $Project)) -CacheDir $cacheB

# 4. The sysroot at another path (a copy), the project copy rewritten to include from it.
$sysrootCopy = Join-Path $work 'sysroot-copy'
Copy-Item -LiteralPath $sysroot -Destination $sysrootCopy -Recurse
$projectCopy3 = New-AbProjectCopy -Probe 'sdk-cache-project-moved-sysroot'
$projectFile3 = Join-Path $projectCopy3 (Split-Path -Leaf $Project)
$sysrootForward = $sysroot.Replace('\', '/')
$copyForward = $sysrootCopy.Replace('\', '/')
$text = Get-Content -LiteralPath $projectFile3 -Raw
$text = $text.Replace($sysrootForward, $copyForward).Replace($sysroot, $sysrootCopy)
Set-Content -LiteralPath $projectFile3 -Value $text -Encoding utf8 -NoNewline
"[sysroot-moved] $sysroot -> $sysrootCopy (project copy rewritten)" | Add-Content -LiteralPath $report -Encoding utf8
Invoke-AbProbeBuild -Label 'sysroot-moved' -ProjectDir $projectCopy3 -ProjectFile $projectFile3 -CacheDir $cacheB

# T229: the verdict of the sysroot case. A moved cache must still hit (step 3); a moved sysroot must be a clean
#   miss (step 4): exit 0, every session a miss with a named reason (cpp-session-index-miss), no index hit, and
#   none of the errors of a session that mixed the two SDK copies (T181: "record alias cannot yet be resolved").
#   With format 3 (T226-T228) the declarations' source paths are symbolic, so the PASS line also states which
#   SDK copy the step-4 log names: only the copy's paths are expected there.
function Get-AbLogText
{
    param([string]$Label)
    $log = Join-Path $work "$Label.log"
    if (Test-Path -LiteralPath $log) { return (Get-Content -LiteralPath $log -Raw) }
    return ''
}

$movedCacheText = Get-AbLogText -Label 'cache-moved'
$movedSysrootText = Get-AbLogText -Label 'sysroot-moved'
$movedCacheHit = $movedCacheText -match 'index-hit'
$sysrootMisses = ([regex]::Matches($movedSysrootText, 'cpp-session-index-miss (\S+)') |
    ForEach-Object { $_.Groups[1].Value }) -join ','
$sysrootHit = $movedSysrootText -match 'cpp\.index-hit|index-hit [1-9]'
$sysrootMixed = $movedSysrootText -match 'record alias cannot yet be resolved'
$sysrootExit = [string](Get-Content -LiteralPath $report |
    Where-Object { $_.StartsWith('[sysroot-moved] exit=') } | Select-Object -First 1)
$originalNamed = $movedSysrootText.Contains($sysroot) -or $movedSysrootText.Contains($sysroot.Replace([char]92, [char]47))
$cleanMiss = ($sysrootExit -like '*exit=0*') -and $sysrootMisses -ne '' -and -not $sysrootHit -and -not $sysrootMixed
@(
    "[T229] cache-moved hit=$movedCacheHit",
    "[T229] sysroot-moved $sysrootExit misses=$sysrootMisses hit=$sysrootHit mixed=$sysrootMixed",
    "[T229] sysroot-moved log names the original SDK path: $originalNamed",
    "[T229] verdict: $(if ($movedCacheHit -and $cleanMiss) { 'PASS' } else { 'FAIL' })"
) | Add-Content -LiteralPath $report -Encoding utf8

Write-Host "probe-sdk-cache: report=$report"
