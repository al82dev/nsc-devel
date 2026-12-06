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

function Invoke-AbProbeBuild
{
    param([string]$Label, [string]$ProjectDir, [string]$ProjectFile, [string]$CacheDir)

    $log = Join-Path $work "$Label.log"
    $exe = Join-Path $work "$Label\out.exe"
    New-Item -ItemType Directory -Path (Split-Path -Parent $exe) -Force | Out-Null
    $arguments = $rootArguments + @("--cpp-header-cache=$CacheDir", '--time',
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
$projectCopy = New-AbProbeWorkDir -Probe 'sdk-cache-project' -SourceDir (Split-Path -Parent $Project)
$projectFile = Join-Path $projectCopy (Split-Path -Leaf $Project)
Invoke-AbProbeBuild -Label 'consume' -ProjectDir $projectCopy -ProjectFile $projectFile -CacheDir $cacheA

# 3. The cache at another path (a copy).
$cacheB = Join-Path $work 'moved\cache-b'
New-Item -ItemType Directory -Path (Split-Path -Parent $cacheB) | Out-Null
Copy-Item -LiteralPath $cacheA -Destination $cacheB -Recurse
$projectCopy2 = New-AbProbeWorkDir -Probe 'sdk-cache-project-moved-cache' -SourceDir (Split-Path -Parent $Project)
Invoke-AbProbeBuild -Label 'cache-moved' -ProjectDir $projectCopy2 `
    -ProjectFile (Join-Path $projectCopy2 (Split-Path -Leaf $Project)) -CacheDir $cacheB

# 4. The sysroot at another path (a copy), the project copy rewritten to include from it.
$sysrootCopy = Join-Path $work 'sysroot-copy'
Copy-Item -LiteralPath $sysroot -Destination $sysrootCopy -Recurse
$projectCopy3 = New-AbProbeWorkDir -Probe 'sdk-cache-project-moved-sysroot' -SourceDir (Split-Path -Parent $Project)
$projectFile3 = Join-Path $projectCopy3 (Split-Path -Leaf $Project)
$sysrootForward = $sysroot.Replace('\', '/')
$copyForward = $sysrootCopy.Replace('\', '/')
$text = Get-Content -LiteralPath $projectFile3 -Raw
$text = $text.Replace($sysrootForward, $copyForward).Replace($sysroot, $sysrootCopy)
Set-Content -LiteralPath $projectFile3 -Value $text -Encoding utf8 -NoNewline
"[sysroot-moved] $sysroot -> $sysrootCopy (project copy rewritten)" | Add-Content -LiteralPath $report -Encoding utf8
Invoke-AbProbeBuild -Label 'sysroot-moved' -ProjectDir $projectCopy3 -ProjectFile $projectFile3 -CacheDir $cacheB

Write-Host "probe-sdk-cache: report=$report"
