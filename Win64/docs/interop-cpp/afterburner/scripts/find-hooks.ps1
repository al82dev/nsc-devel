# Lists every Claude Code settings file that could register a Stop hook.
$paths = @(
    (Join-Path $env:USERPROFILE ".claude\settings.json"),
    (Join-Path $env:USERPROFILE ".claude\settings.local.json"),
    "A:\.claude\settings.json",
    "A:\.claude\settings.local.json",
    "A:\nsc-devel\.claude\settings.json",
    "A:\nsc-devel\Win64\.claude\settings.json"
)
foreach ($f in $paths)
{
    if (Test-Path -LiteralPath $f)
    {
        Write-Output ("=== " + $f)
        Get-Content -LiteralPath $f -Raw
    }
    else
    {
        Write-Output ("--- ausente: " + $f)
    }
}
