# AB0 T222 (NSL1061): reproduces `NSL1061 procedure refers to an invalid function ID` with the /Z7 object of the
# MSVC CRT kept in afterburner\probe-work\nsl1061\utility.obj (msvcrt.lib(utility.obj): one .debug$T that mixes
# types and ids, 141 LF_FUNC_ID, and 22 COMDAT-associative .debug$S).
#
# Written in tanda 22 and NOT run there. It links a minimal console program compiled with /Z7, the copied
# utility.obj and the CRT import libraries, with NSLink and /debug, so the CodeView of utility.obj goes through
# CodeViewDatabase::build. Before the T220/T221 change NSLink failed with NSL1061; after it the link is expected to
# finish and write the PDB. The same line with lld-link is the control. Everything is written to a new directory
# under afterburner\probe-work\nsl1061-<stamp>; the source utility.obj is only read, nothing is deleted.
#
# Usage: probe-nsl1061.ps1 -NsLink <path to nslink.exe>

param(
    [Parameter(Mandatory = $true)][string]$NsLink
)

. (Join-Path $PSScriptRoot 'probe-common.ps1')

$env:TEMP = $script:AbTempDir
$env:TMP  = $script:AbTempDir

$clangBin = Join-Path $script:AbClangRoot 'bin'
$clangCl  = Join-Path $clangBin 'clang-cl.exe'
$lldLink  = Join-Path $clangBin 'lld-link.exe'
$runtime  = 'A:\vc2026-runtime'
$systemIncludes = @(
    "$runtime\toolsets\14.52.36815\include",
    "$runtime\windows-sdk\10.0.28000.0\include\ucrt",
    "$runtime\windows-sdk\10.0.28000.0\include\um",
    "$runtime\windows-sdk\10.0.28000.0\include\shared")
$libraryPaths = @(
    "$runtime\toolsets\14.52.36815\lib\x64",
    "$runtime\windows-sdk\10.0.28000.0\lib\ucrt\x64",
    "$runtime\windows-sdk\10.0.28000.0\lib\um\x64")

$source = Join-Path $script:AbRoot 'probe-work\nsl1061\utility.obj'
if (-not (Test-Path -LiteralPath $source)) { throw "probe-nsl1061: $source is missing" }
$stamp = (Get-Date).ToString('yyyyMMdd-HHmmss')
$work  = Join-Path (Join-Path $script:AbRoot 'probe-work') "nsl1061-$stamp"
New-Item -ItemType Directory -Path $work | Out-Null
Copy-Item -LiteralPath $source -Destination $work
$details = @("work=$work")

# 1. A minimal program with /Z7 CodeView of its own.
$main = Join-Path $work 'main.c'
"int main(void) { return 0; }" | Set-Content -LiteralPath $main -Encoding ascii
$compileArguments = @('/nologo', '/c', '/MD', '/Z7', '/O2')
foreach ($include in $systemIncludes) { $compileArguments += "/imsvc$include" }
$compileArguments += @(('/Fo' + (Join-Path $work 'main.obj')), $main)
& $clangCl @compileArguments *> (Join-Path $work 'clang-cl.log')
$details += "clang-cl exit=$LASTEXITCODE"
if ($LASTEXITCODE -ne 0) { Write-AbProbeResult -Probe 'nsl1061' -Pass $false -Details $details; exit 1 }

# 2. The same link with NSLink and with lld-link (control), utility.obj named explicitly so it is linked even if
#    nothing in main.obj pulls it from msvcrt.lib.
function Invoke-Nsl1061Link
{
    param([string]$Label, [string]$Linker)

    $arguments = @('/nologo', '/debug', '/entry:mainCRTStartup', '/subsystem:console',
        ('/out:' + (Join-Path $work "$Label.exe")), ('/pdb:' + (Join-Path $work "$Label.pdb")))
    foreach ($path in $libraryPaths) { $arguments += "/libpath:$path" }
    $arguments += @((Join-Path $work 'main.obj'), (Join-Path $work 'utility.obj'),
        'msvcrt.lib', 'vcruntime.lib', 'ucrt.lib', 'kernel32.lib')
    $log = Join-Path $work "$Label.log"
    & $Linker @arguments *> $log
    $exit = $LASTEXITCODE
    $nsl1061 = (Select-String -LiteralPath $log -Pattern 'NSL1061' -SimpleMatch -Quiet)
    $pdb = Test-Path -LiteralPath (Join-Path $work "$Label.pdb")
    return [pscustomobject]@{ Exit = $exit; Nsl1061 = [bool]$nsl1061; Pdb = $pdb }
}

$lld = Invoke-Nsl1061Link -Label 'lld' -Linker $lldLink
$details += "lld exit=$($lld.Exit) pdb=$($lld.Pdb)"
$ns = Invoke-Nsl1061Link -Label 'nslink' -Linker $NsLink
$details += "nslink exit=$($ns.Exit) NSL1061=$($ns.Nsl1061) pdb=$($ns.Pdb)"

# PASS: the control links and NSLink links too, without NSL1061 and with a PDB.
$pass = $lld.Exit -eq 0 -and $ns.Exit -eq 0 -and -not $ns.Nsl1061 -and $ns.Pdb
Write-AbProbeResult -Probe 'nsl1061' -Pass $pass -Details $details
if (-not $pass) { exit 1 }
