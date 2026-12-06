# AB0 I2 (T136): links the CrtInit probe twice, with lld-link (NSC_LINKER unset) and with NSLink (NSC_LINKER set),
# runs both executables, and records their exit codes and the link line of each.
#
# Written during the tandas and NOT run there: it runs in the final phase (T176 and following), with the nsc of
# the private prefix and an NSLink built from A:\nslink-devel with the tanda 14 changes. It works on a copy of
# bench\CrtInit under afterburner\probe-work\crtinit-<stamp>; nothing is deleted. Every nsc run goes through
# Invoke-AbNsc (shared lock, TEMP and TMP in Z:\temp\afterburner). The link line is the response file nsc hands to
# the linker, kept by NSC_KEEP_LINK_RESPONSE (T132).
#
# Usage: probe-crtinit.ps1 -NsLink <path to nslink.exe>

param(
    [Parameter(Mandatory = $true)][string]$NsLink
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$clangBin = Join-Path $script:AbClangRoot 'bin'
$clangCl  = Join-Path $clangBin 'clang-cl.exe'
$llvmLib  = Join-Path $clangBin 'llvm-lib.exe'
$systemIncludes = @(
    'A:\vc2026-runtime\toolsets\14.52.36815\include',
    'A:\vc2026-runtime\windows-sdk\10.0.28000.0\include\ucrt',
    'A:\vc2026-runtime\windows-sdk\10.0.28000.0\include\um',
    'A:\vc2026-runtime\windows-sdk\10.0.28000.0\include\shared')

$work = New-AbProbeWorkDir -Probe 'crtinit' -SourceDir (Join-Path $script:AbRoot 'bench\CrtInit')
$report = Join-Path $work 'probe-crtinit.txt'
"probe-crtinit $(Get-Date -Format s)" | Set-Content -LiteralPath $report -Encoding utf8

# 1. crtinit.lib: clang-cl /c /MD /O2, then llvm-lib.
$compileArguments = @('/nologo', '/c', '/MD', '/O2', '/EHsc', '/std:c++20')
foreach ($include in $systemIncludes) { $compileArguments += "/imsvc$include" }
$compileArguments += @(('/Fo' + (Join-Path $work 'crtinit.obj')), (Join-Path $work 'crtinit.cpp'))
& $clangCl @compileArguments *> (Join-Path $work 'clang-cl.log')
"clang-cl exit=$LASTEXITCODE" | Add-Content -LiteralPath $report -Encoding utf8
if ($LASTEXITCODE -ne 0) { throw 'probe-crtinit: clang-cl failed; see clang-cl.log' }
$libraryArguments = @('/nologo', ('/out:' + (Join-Path $work 'crtinit.lib')), (Join-Path $work 'crtinit.obj'))
& $llvmLib @libraryArguments *> (Join-Path $work 'llvm-lib.log')
"llvm-lib exit=$LASTEXITCODE" | Add-Content -LiteralPath $report -Encoding utf8
if ($LASTEXITCODE -ne 0) { throw 'probe-crtinit: llvm-lib failed; see llvm-lib.log' }

# 2. The two links, each in its own copy of the project (so the second build cannot reuse the first one's
#    outputs), with crtinit.lib copied in and its own response-file directory. `nsc build` has no output option:
#    the executable is looked up under that copy's bin\.
function Invoke-CrtInitLink
{
    param([string]$Label, [string]$Linker, [string[]]$ExtraArguments = @())

    $linkWork = New-AbProbeWorkDir -Probe "crtinit-$Label" -SourceDir (Join-Path $script:AbRoot 'bench\CrtInit')
    Copy-Item -LiteralPath (Join-Path $work 'crtinit.lib') -Destination $linkWork
    $responseDir = Join-Path $linkWork 'response'
    New-Item -ItemType Directory -Path $responseDir -Force | Out-Null
    $savedLinker   = $env:NSC_LINKER
    $savedResponse = $env:NSC_KEEP_LINK_RESPONSE
    try
    {
        if ($Linker) { $env:NSC_LINKER = $Linker }
        else { Remove-Item Env:NSC_LINKER -ErrorAction SilentlyContinue }
        $env:NSC_KEEP_LINK_RESPONSE = $responseDir
        $buildArguments = @('build', 'CrtInit.nsproj', '-c', 'Release', '-O2') + $ExtraArguments
        $buildExit = Invoke-AbNsc -WorkDir $linkWork -Arguments $buildArguments `
            -LogPath (Join-Path $linkWork "nsc-$Label.log")
        "[$Label] work=$linkWork nsc build exit=$buildExit" | Add-Content -LiteralPath $report -Encoding utf8
        Get-ChildItem -LiteralPath $responseDir -File | ForEach-Object {
            "[$Label] link line ($($_.Name)):" | Add-Content -LiteralPath $report -Encoding utf8
            Get-Content -LiteralPath $_.FullName | Add-Content -LiteralPath $report -Encoding utf8
        }
        $exe = Get-ChildItem -LiteralPath (Join-Path $linkWork 'bin') -Filter 'CrtInit.exe' -Recurse -File `
            -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($buildExit -eq 0 -and $null -ne $exe)
        {
            & $exe.FullName
            "[$Label] $($exe.FullName) exit=$LASTEXITCODE (0 = constructor ran)" |
                Add-Content -LiteralPath $report -Encoding utf8
        }
        else
        {
            "[$Label] no executable to run" | Add-Content -LiteralPath $report -Encoding utf8
        }
    }
    finally
    {
        if ($null -ne $savedLinker) { $env:NSC_LINKER = $savedLinker }
        else { Remove-Item Env:NSC_LINKER -ErrorAction SilentlyContinue }
        if ($null -ne $savedResponse) { $env:NSC_KEEP_LINK_RESPONSE = $savedResponse }
        else { Remove-Item Env:NSC_KEEP_LINK_RESPONSE -ErrorAction SilentlyContinue }
    }
}

# T184 (final phase): `nsc build` selects NSLink by default (ProjectCommands.cpp), so the lld-link link asks for it.
Invoke-CrtInitLink -Label 'lld' -Linker '' -ExtraArguments @('--linker', 'LLD')
Invoke-CrtInitLink -Label 'nslink' -Linker $NsLink

Write-Host "probe-crtinit: report=$report"
