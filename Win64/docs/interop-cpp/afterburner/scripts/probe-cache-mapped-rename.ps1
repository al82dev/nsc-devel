# AB0 T066: nsc republishes an index entry while another process has that .nscppidx mapped; record what happens.
#
# Written in T066, run in the final phase (T166). On a copy of the probe project (probe-common.ps1), with
# --no-artifact-cache on every build:
#   1. cold build: publishes the .nscppidx entries;
#   2. flip the configHash of every .nscppidx (offset 80), so the next build rejects them and republishes the same
#      file names (same key) with a rename over the existing file (CppHeaderIndexWriter.cpp, T068);
#   3. map every .nscppidx read-only from this PowerShell process (MemoryMappedFile, as a second nsc reading the
#      shared cache would), and build while the mappings are open;
#   4. close the mappings and record: the build's exit code and diagnostics against the cold build, whether each
#      file still holds the corrupted hash (the rename failed) or a valid one, and any "*.tmp*" left behind.
# PASS when nsc neither aborts nor changes its result: same exit code and same diagnostics as the cold build.
# The rest is recorded as found (T068 decides what nsc should do).
#
# Usage: probe-cache-mapped-rename.ps1 [-SourceDir Z:\temp\b3port\probe\x3] [-ProjectName x3.nsproj]

param(
    [string]$SourceDir   = 'Z:\temp\b3port\probe\x3',
    [string]$ProjectName = 'x3.nsproj'
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$probe  = 'mapped-rename'
$work   = New-AbProbeWorkDir -Probe $probe -SourceDir $SourceDir
$cold   = Join-Path $work 'build-1-cold.log'
$mapped = Join-Path $work 'build-2-mapped.log'

$coldExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $cold -NoArtifactCache

$cacheDir = Get-AbCppCacheDir -WorkDir $work
$indexes  = @(Get-ChildItem -LiteralPath $cacheDir -Filter '*.nscppidx' -File -ErrorAction SilentlyContinue)
$corrupt  = @{}
foreach ($file in $indexes)
{
    Invert-AbBytes -Path $file.FullName -Offset $script:AbIdxConfigHashOffset -Count 32
    $bytes = [System.IO.File]::ReadAllBytes($file.FullName)
    $corrupt[$file.FullName] = [System.BitConverter]::ToString($bytes, $script:AbIdxConfigHashOffset, 32)
}

$maps = @()
try
{
    foreach ($file in $indexes)
    {
        $stream = [System.IO.FileStream]::new($file.FullName, 'Open', 'Read', 'ReadWrite, Delete')
        $map = [System.IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile(
            $stream, [NullString]::Value, 0, 'Read', 'None', $false)
        $view = $map.CreateViewAccessor(0, 0, 'Read')
        $maps += , @($view, $map)
    }
    $mappedExit = Invoke-AbProbeBuild -WorkDir $work -ProjectName $ProjectName -LogPath $mapped -NoArtifactCache
}
finally
{
    foreach ($pair in $maps)
    {
        $pair[0].Dispose()
        $pair[1].Dispose()
    }
}

$details = @("work=$work", "exit cold=$coldExit mapped=$mappedExit", "mapped nscppidx=$($indexes.Count)")
foreach ($file in $indexes)
{
    $bytes = [System.IO.File]::ReadAllBytes($file.FullName)
    $now   = [System.BitConverter]::ToString($bytes, $script:AbIdxConfigHashOffset, 32)
    $state = if ($now -eq $corrupt[$file.FullName]) { 'still corrupted (not replaced)' } else { 'replaced' }
    $details += "$($file.Name): $state"
}
foreach ($temp in @(Get-ChildItem -LiteralPath $cacheDir -File -Filter '*.tmp*' -ErrorAction SilentlyContinue))
{
    $details += "temporary left: $($temp.Name)"
}
$sameDiag = Test-AbSameLines -Left (Get-AbDiagnostics -LogPath $cold) -Right (Get-AbDiagnostics -LogPath $mapped)
$details += "diagnostics identical=$sameDiag"

$pass = ($indexes.Count -gt 0) -and ($mappedExit -eq $coldExit) -and $sameDiag
Write-AbProbeResult -Probe $probe -Pass $pass -Details $details
