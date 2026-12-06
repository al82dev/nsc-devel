# AB0 T061: helpers shared by the cache probes (probe-cache-*.ps1, probe-invalidation.ps1). Dot-source it.
#
# Written during the tandas and NOT run there: the probes run in the final phase (T166-T167), with the nsc of the
# private prefix. Every probe works on a COPY of a probe project under afterburner\probe-work\<probe>-<stamp>, so
# no original project, cache or header is modified; nothing is deleted. Every nsc run takes the shared lock and
# points TEMP and TMP at Z:\temp\afterburner.

$ErrorActionPreference = 'Stop'

$script:AbScriptDir = $PSScriptRoot
$script:AbRoot      = Split-Path -Parent $script:AbScriptDir
$script:AbNsc       = 'A:\nsc-devel\Win64\build-clang\afterburner-prefix\bin\nsc.exe'
$script:AbClangRoot = 'A:/al82dev-clang'
$script:AbTempDir   = 'Z:\temp\afterburner'
# AB0 T232: TEMP and TMP point there for the whole probe, not only while nsc runs: the probes also run clang-cl,
# llvm-lib, the linkers and the programs they build (T176), which otherwise inherit C:\WINDOWS\TEMP.
$env:TEMP = $script:AbTempDir
$env:TMP  = $script:AbTempDir

# Byte offsets of the identity fields (include\nativesharp\Interop\CppHeaderIndexFormat.h, CppHeaderIndexHeader;
# src\Interop\Cpp\CppIncrementalTemplateCache.cpp, load()).
$script:AbIdxVersionOffset    = 8
$script:AbIdxConfigHashOffset = 80
$script:AbIncVersionOffset    = 8
$script:AbIncConfigHashOffset = 12

function New-AbProbeWorkDir
{
    param([string]$Probe, [string]$SourceDir)

    $stamp = (Get-Date).ToString('yyyyMMdd-HHmmss')
    $work  = Join-Path (Join-Path $script:AbRoot 'probe-work') "$Probe-$stamp"
    New-Item -ItemType Directory -Path $work | Out-Null
    # The copy starts cold: the source's own obj\ and bin\ (caches and outputs) are left out.
    Get-ChildItem -LiteralPath $SourceDir -Force |
        Where-Object { $_.Name -ne 'obj' -and $_.Name -ne 'bin' } |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $work -Recurse }
    return $work
}

function Invoke-AbNsc
{
    param([string]$WorkDir, [string[]]$Arguments, [string]$LogPath)

    # T184 (final phase): the lock scripts print a line; sent to the host, or it becomes part of what this
    # function returns and the caller's exit code is no longer 0.
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $script:AbScriptDir 'ab-lock.ps1') | Out-Host
    if ($LASTEXITCODE -ne 0)
    {
        throw "probe: could not take the nsc lock"
    }
    try
    {
        $env:TEMP = $script:AbTempDir
        $env:TMP  = $script:AbTempDir
        $quoted = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
        Push-Location -LiteralPath $WorkDir
        try
        {
            & cmd.exe /d /c "`"$script:AbNsc`" $quoted > `"$LogPath`" 2>&1"
            return $LASTEXITCODE
        }
        finally
        {
            Pop-Location
        }
    }
    finally
    {
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $script:AbScriptDir 'ab-unlock.ps1') |
            Out-Host
    }
}

# The standard build of a probe project: emit the executable with --time, so the report carries the counters.
# -NoArtifactCache adds --no-artifact-cache (CompilerOptionParser.cpp:413): a compilation-bundle hit opens no Clang
# session at all, so a probe of the header index turns the bundle cache off to make every build consult the index.
function Invoke-AbProbeBuild
{
    param([string]$WorkDir, [string]$ProjectName, [string]$LogPath, [switch]$NoArtifactCache)

    $out = Join-Path $WorkDir 'probe-out\probe.exe'
    $arguments = @('--emit-project-oop-exe', (Join-Path $WorkDir $ProjectName), '-o', $out,
                   "--cpp-clang-root=$script:AbClangRoot", '--time')
    if ($NoArtifactCache)
    {
        $arguments += '--no-artifact-cache'
    }
    return Invoke-AbNsc -WorkDir $WorkDir -LogPath $LogPath -Arguments $arguments
}

function Get-AbCppCacheDir
{
    param([string]$WorkDir)
    return Join-Path $WorkDir 'obj\nativesharp\cpp-cache'
}

function Get-AbBundleDir
{
    param([string]$WorkDir)
    return Join-Path $WorkDir 'obj\nativesharp\artifact-cache\compilation-bundles'
}

# Compiler diagnostics of a log ("error:" / "warning:" lines), sorted, without the --time report.
function Get-AbDiagnostics
{
    param([string]$LogPath)
    return @(Get-Content -LiteralPath $LogPath |
        Where-Object { $_ -match '(error|warning|advertencia):' -and $_ -notmatch '^(timing|trace|counter) ' } |
        Sort-Object)
}

# Whether two line lists are equal, in order. (Compare-Object refuses an empty list.)
function Test-AbSameLines
{
    param([string[]]$Left, [string[]]$Right)
    return ((@($Left) -join "`n") -ceq (@($Right) -join "`n"))
}

# Value of "counter <name> <value>" in a --time log, 0 when absent.
function Get-AbCounter
{
    param([string]$LogPath, [string]$Name)
    $line = Get-Content -LiteralPath $LogPath | Where-Object { $_ -like "counter $Name *" } | Select-Object -First 1
    if (-not $line)
    {
        return 0
    }
    return [uint64]($line.Split(' ')[2])
}

function Set-AbBytes
{
    param([string]$Path, [int]$Offset, [byte[]]$Bytes)
    $stream = [System.IO.File]::Open($Path, 'Open', 'ReadWrite', 'None')
    try
    {
        $stream.Seek($Offset, 'Begin') | Out-Null
        $stream.Write($Bytes, 0, $Bytes.Length)
    }
    finally
    {
        $stream.Dispose()
    }
}

# Flips every bit of a byte range (the corruption the probes apply to an identity field).
function Invert-AbBytes
{
    param([string]$Path, [int]$Offset, [int]$Count)
    $all = [System.IO.File]::ReadAllBytes($Path)
    $flipped = New-Object byte[] $Count
    for ($i = 0; $i -lt $Count; $i++)
    {
        $flipped[$i] = $all[$Offset + $i] -bxor 0xFF
    }
    Set-AbBytes -Path $Path -Offset $Offset -Bytes $flipped
}

function Write-AbProbeResult
{
    param([string]$Probe, [bool]$Pass, [string[]]$Details)
    $verdict = if ($Pass) { 'PASS' } else { 'FAIL' }
    $stamp   = (Get-Date).ToString('yyyyMMdd-HHmmss')
    $report  = Join-Path (Join-Path $script:AbRoot 'logs') "probe-$Probe-$stamp.txt"
    $lines   = @("probe $Probe $verdict") + $Details
    Set-Content -LiteralPath $report -Value $lines -Encoding utf8
    $lines | ForEach-Object { Write-Host $_ }
    Write-Host "report: $report"
}
