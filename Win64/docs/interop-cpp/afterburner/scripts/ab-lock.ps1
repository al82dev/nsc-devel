# AB0 T003: takes the shared nsc lock (Z:\temp\nsc-lock).
#
# The lock is a directory: creating a directory is atomic on NTFS, so two processes can never both succeed.
# On success owner.txt records "afterburner", the PID and the time. If the lock already exists the script
# exits with code 1 and prints the current owner.

$ErrorActionPreference = 'Stop'

$lockDir   = 'Z:\temp\nsc-lock'
$ownerPath = Join-Path $lockDir 'owner.txt'

try
{
    # [System.IO.Directory]::CreateDirectory succeeds silently on an existing directory, so use New-Item
    # without -Force: it throws when the directory already exists.
    New-Item -ItemType Directory -Path $lockDir | Out-Null
}
catch
{
    $owner = '(owner.txt not readable)'
    if (Test-Path -LiteralPath $ownerPath)
    {
        $owner = (Get-Content -LiteralPath $ownerPath -Raw).Trim()
    }
    Write-Host "ab-lock: lock $lockDir is already held. Owner: $owner"
    exit 1
}

$stamp = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss')
Set-Content -LiteralPath $ownerPath -Value "afterburner pid=$PID time=$stamp" -Encoding ascii
Write-Host "ab-lock: acquired $lockDir (pid=$PID, $stamp)"
exit 0
