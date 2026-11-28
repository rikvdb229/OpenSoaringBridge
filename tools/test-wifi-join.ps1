<#
.SYNOPSIS
    Stress-test ESP32 SoftAP DHCP allocation by repeatedly joining and recording the result.

.DESCRIPTION
    For each iteration: disconnect the WiFi adapter, reconnect to the bridge profile,
    poll for an IPv4 address, and classify the outcome as PASS (got 192.168.4.x),
    APIPA (got 169.254.x.x), or TIMEOUT. Pair the output with `idf.py monitor` on the
    bridge — the bridge logs `client joined` (L2) and `client got ip` (DHCP DORA done)
    with monotonic timestamps so you can correlate which suspect is firing.

.PARAMETER Iterations
    How many join attempts. Default 10.

.PARAMETER Profile
    Stored WLAN profile name (must already exist via `netsh wlan add profile` or by
    having connected once manually). Default "ClassicFlarmBridge".

.PARAMETER Adapter
    NetAdapter alias. Default "Wi-Fi".

.PARAMETER Gateway
    Expected gateway / IP prefix to consider a "real" lease. Default "192.168.4.".

.PARAMETER TimeoutSec
    Seconds to wait for a usable IP after issuing connect. Default 30.

.PARAMETER CooldownSec
    Seconds to idle between iterations (gives the AP time to clear association state).
    Default 5.

.PARAMETER ForceCold
    If set, run `ipconfig /release` before each iteration so Windows always does a
    full DHCP DISCOVER instead of REQUEST-from-cache. Use this to stress the
    cold-join path (where the residual APIPA flake actually lives).

.EXAMPLE
    pwsh ./tools/test-wifi-join.ps1 -Iterations 20

    Runs 20 disconnect/reconnect cycles and prints a per-iteration log + summary.
#>
[CmdletBinding()]
param(
    [int]    $Iterations  = 10,
    [string] $Profile     = 'ClassicFlarmBridge',
    [string] $Adapter     = 'Wi-Fi',
    [string] $Gateway     = '192.168.4.',
    [int]    $TimeoutSec  = 30,
    [int]    $CooldownSec = 5,
    [switch] $ForceCold
)

function Get-CurrentIPv4 {
    param([string] $Alias)
    $ip = Get-NetIPAddress -InterfaceAlias $Alias -AddressFamily IPv4 -ErrorAction SilentlyContinue |
          Where-Object { $_.PrefixOrigin -ne 'WellKnown' } |
          Select-Object -First 1 -ExpandProperty IPAddress
    return $ip
}

function Wait-Disconnected {
    param([string] $Alias, [int] $TimeoutMs = 5000)
    $deadline = (Get-Date).AddMilliseconds($TimeoutMs)
    while ((Get-Date) -lt $deadline) {
        $st = (Get-NetAdapter -Name $Alias -ErrorAction SilentlyContinue).Status
        if ($st -ne 'Up') { return $true }
        Start-Sleep -Milliseconds 200
    }
    return $false
}

# Sanity checks
if (-not (Get-NetAdapter -Name $Adapter -ErrorAction SilentlyContinue)) {
    Write-Error "Adapter '$Adapter' not found. Available: $((Get-NetAdapter | ForEach-Object Name) -join ', ')"
    exit 1
}
$profileLine = netsh wlan show profiles | Select-String -Pattern "\s$([regex]::Escape($Profile))\s*$"
if (-not $profileLine) {
    Write-Error "WLAN profile '$Profile' not found. Run 'netsh wlan show profiles' to list."
    exit 1
}

$results = @()
$startWall = Get-Date

Write-Host ""
Write-Host "Bridge join stress test"
Write-Host "  profile  : $Profile"
Write-Host "  adapter  : $Adapter"
Write-Host "  expect   : $Gateway*"
Write-Host "  iters    : $Iterations  (timeout ${TimeoutSec}s, cooldown ${CooldownSec}s)"
Write-Host ""

for ($i = 1; $i -le $Iterations; $i++) {
    # 1) Force disconnect (and optionally release the cached lease so Windows
    #    is forced to do DHCP DISCOVER instead of REQUEST-from-cache).
    [void] (netsh wlan disconnect interface="$Adapter")
    [void] (Wait-Disconnected -Alias $Adapter -TimeoutMs 5000)
    if ($ForceCold) {
        [void] (ipconfig /release "$Adapter" 2>&1)
    }
    Start-Sleep -Milliseconds 500

    # 2) Issue connect, time everything from this instant
    $t0 = Get-Date
    $connectOut = netsh wlan connect name="$Profile" interface="$Adapter" 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ("[{0,2}] CONNECT-CMD-FAILED: {1}" -f $i, ($connectOut -join ' '))
        $results += [pscustomobject]@{ Iter = $i; Outcome = 'CMD_FAIL'; Ms = 0; IP = '' }
        Start-Sleep -Seconds $CooldownSec
        continue
    }

    # 3) Poll for IP. Three terminal states: real lease, APIPA, timeout.
    $deadline = $t0.AddSeconds($TimeoutSec)
    $outcome  = 'TIMEOUT'
    $ip       = ''
    $elapsed  = 0
    while ((Get-Date) -lt $deadline) {
        $cur = Get-CurrentIPv4 -Alias $Adapter
        if ($cur) {
            if ($cur.StartsWith($Gateway)) {
                $outcome = 'PASS'
                $ip      = $cur
                break
            } elseif ($cur.StartsWith('169.254.')) {
                # Hold for 2 more seconds in case Windows is still negotiating;
                # APIPA can briefly appear before a successful DHCP exchange.
                Start-Sleep -Milliseconds 2000
                $cur2 = Get-CurrentIPv4 -Alias $Adapter
                if ($cur2 -and $cur2.StartsWith($Gateway)) {
                    $outcome = 'PASS'
                    $ip      = $cur2
                } else {
                    $outcome = 'APIPA'
                    if ($cur2) { $ip = $cur2 } else { $ip = $cur }
                }
                break
            }
            # any other IP (shouldn't happen on this profile) — keep polling
        }
        Start-Sleep -Milliseconds 250
    }
    $elapsed = [int]((Get-Date) - $t0).TotalMilliseconds

    $color = switch ($outcome) {
        'PASS'    { 'Green' }
        'APIPA'   { 'Red' }
        'TIMEOUT' { 'Yellow' }
        default   { 'Gray' }
    }
    Write-Host ("[{0,2}] {1,-7} {2,5}ms  {3}" -f $i, $outcome, $elapsed, $ip) -ForegroundColor $color
    $results += [pscustomobject]@{ Iter = $i; Outcome = $outcome; Ms = $elapsed; IP = $ip }

    if ($i -lt $Iterations) { Start-Sleep -Seconds $CooldownSec }
}

$wallSec = [int]((Get-Date) - $startWall).TotalSeconds
$pass    = ($results | Where-Object Outcome -eq 'PASS').Count
$apipa   = ($results | Where-Object Outcome -eq 'APIPA').Count
$tmo     = ($results | Where-Object Outcome -eq 'TIMEOUT').Count
$fail    = ($results | Where-Object Outcome -eq 'CMD_FAIL').Count
$msList  = ($results | Where-Object Outcome -eq 'PASS').Ms
$avgMs   = if ($msList.Count -gt 0) { [int](($msList | Measure-Object -Average).Average) } else { 0 }
$maxMs   = if ($msList.Count -gt 0) { ($msList | Measure-Object -Maximum).Maximum } else { 0 }

Write-Host ""
Write-Host "Summary  (wall ${wallSec}s)"
Write-Host ("  PASS   : {0}/{1}   avg {2}ms   max {3}ms" -f $pass, $Iterations, $avgMs, $maxMs)
Write-Host ("  APIPA  : {0}/{1}" -f $apipa, $Iterations)
Write-Host ("  TIMEOUT: {0}/{1}" -f $tmo, $Iterations)
if ($fail -gt 0) { Write-Host ("  CMD-ERR: {0}/{1}" -f $fail, $Iterations) }
