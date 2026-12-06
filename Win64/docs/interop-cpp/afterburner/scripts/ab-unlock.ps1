# AB0 T004: releases the shared nsc lock (Z:\temp\nsc-lock).
#
# The lock is removed only when owner.txt says it belongs to "afterburner"; a lock taken by any other tool is
# left alone and the script exits with code 1. A missing lock is not an error (exit 0).

$ErrorActionPreference = 'Stop'

$lockDir   = 'Z:\temp\nsc-lock'
$ownerPath = Join-Path $lockDir 'owner.txt'

if (-not (Test-Path -LiteralPath $lockDir))
{
    Write-Host "ab-unlock: $lockDir is not held."
    exit 0
}

$owner = ''
if (Test-Path -LiteralPath $ownerPath)
{
    $owner = (Get-Content -LiteralPath $ownerPath -Raw).Trim()
}

if (-not $owner.StartsWith('afterburner'))
{
    Write-Host "ab-unlock: $lockDir is not owned by afterburner (owner: '$owner'). Left in place."
    exit 1
}

Remove-Item -LiteralPath $lockDir -Recurse -Force
Write-Host "ab-unlock: released $lockDir (was: $owner)"
exit 0
