# Stop hook: keeps the CLI working until every tanda is closed.
#
# Contract with Claude Code: this script reads the hook payload from stdin and writes one JSON object to
# stdout. Printing {"decision":"block","reason":"..."} prevents the session from stopping and feeds the
# reason back as the next instruction. Printing nothing (exit 0) lets it stop.
#
# The loop guard lives here on purpose: the hook payload is not relied upon to report whether a stop was
# already blocked, so this script counts its own consecutive blocks in a file and gives up after the limit.

$ErrorActionPreference = 'Stop'

$total      = 232
$blockLimit = 400

$stateDir = 'A:\nsc-devel\Win64\docs\interop-cpp\afterburner\state'
$donePath = Join-Path $stateDir 'done.txt'
$countPath = Join-Path $stateDir 'stop-blocks.txt'
$logPath  = Join-Path $stateDir 'stop-gate.log'

# Drain stdin so Claude Code never blocks writing the payload, even though the payload is not needed.
try { [void][Console]::In.ReadToEnd() } catch { }

if (-not (Test-Path -LiteralPath $stateDir))
{
    New-Item -ItemType Directory -Path $stateDir -Force | Out-Null
}

# Count the distinct tanda identifiers recorded so far.
$done = 0
if (Test-Path -LiteralPath $donePath)
{
    $done = (Get-Content -LiteralPath $donePath |
             ForEach-Object { $_.Trim() } |
             Where-Object { $_ -match '^T\d{3}$' } |
             Sort-Object -Unique).Count
}

$stamp = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss')

if ($done -ge $total)
{
    Remove-Item -LiteralPath $countPath -ErrorAction SilentlyContinue
    Add-Content -LiteralPath $logPath -Value "$stamp allow stop: $done/$total"
    exit 0
}

# Loop guard: stop blocking once the limit is reached, so a stuck run surfaces instead of spinning.
$blocks = 0
if (Test-Path -LiteralPath $countPath)
{
    $raw = (Get-Content -LiteralPath $countPath -First 1)
    [void][int]::TryParse($raw, [ref]$blocks)
}
$blocks = $blocks + 1
Set-Content -LiteralPath $countPath -Value $blocks

if ($blocks -gt $blockLimit)
{
    Add-Content -LiteralPath $logPath -Value "$stamp allow stop: block limit $blockLimit reached at $done/$total"
    $out = @{
        systemMessage = "stop-gate: se alcanzo el limite de $blockLimit bloqueos con $done/$total tandas. Revisa."
    }
    $out | ConvertTo-Json -Compress
    exit 0
}

# Name the next tanda so the reason is actionable.
$next = 'T{0:D3}' -f ($done + 1)
if (Test-Path -LiteralPath $donePath)
{
    $recorded = @{}
    Get-Content -LiteralPath $donePath |
        ForEach-Object { $_.Trim() } |
        Where-Object { $_ -match '^T\d{3}$' } |
        ForEach-Object { $recorded[$_] = $true }
    for ($i = 1; $i -le $total; $i++)
    {
        $candidate = 'T{0:D3}' -f $i
        if (-not $recorded.ContainsKey($candidate)) { $next = $candidate; break }
    }
}

Add-Content -LiteralPath $logPath -Value "$stamp block #$blocks at $done/$total, next $next"

# Tanda ranges: item -> tanda number and its last item, so the reason names the tanda being closed.
$tandas = @(
    @(1, 1, 8), @(2, 9, 25), @(3, 26, 34), @(4, 35, 40), @(5, 41, 43), @(6, 44, 52),
    @(7, 53, 68), @(8, 69, 73), @(9, 74, 79), @(10, 80, 90), @(11, 91, 102), @(12, 103, 112),
    @(13, 113, 113), @(14, 114, 136), @(15, 137, 157), @(16, 158, 188), @(17, 189, 196),
    @(18, 197, 203), @(19, 204, 208), @(20, 209, 214), @(21, 215, 219), @(22, 220, 224),
    @(23, 225, 229), @(24, 230, 232)
)
$nextNumber = [int]$next.Substring(1)
$tanda = $tandas | Where-Object { $nextNumber -ge $_[1] -and $nextNumber -le $_[2] } | Select-Object -First 1
$tandaText = "tanda $($tanda[0]) (items T{0:D3}-T{1:D3})" -f $tanda[1], $tanda[2]
$lastOfTanda = 'T{0:D3}' -f $tanda[2]

$reason = "Faltan $($total - $done) items de $total. Sigue con el $next, de la $tandaText, en " +
          "docs\interop-cpp\AB0-TANDAS-indivisibles.md. Implementa cada item y registralo, sin ejecutar " +
          "nada. Al cerrar el ultimo item de la tanda ($lastOfTanda) compila nsc en Release O3 con " +
          "afterburner\scripts\ab-build-nsc.ps1, y si hay errores regresa a los items de esa tanda, " +
          "corrigelos todos y vuelve a compilar hasta que compile limpio. Una compilacion por tanda, nunca " +
          "por item. Nada de pruebas, suites, sondas, bancos ni mediciones: solo codigo y compilar. " +
          "Si un item necesita una decision de diseno, escribe las opciones, toma la acotada y " +
          "sigue: no te detengas."

$payload = @{ decision = 'block'; reason = $reason }
$payload | ConvertTo-Json -Compress
exit 0
