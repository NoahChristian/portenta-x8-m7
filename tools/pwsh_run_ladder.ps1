<#
.SYNOPSIS
    Run the core-clock ladder from a console: build, flash, gate and sweep
    each rung, newest measurement appended to the sweep log.

.DESCRIPTION
    A console front end for tools/rungs.py, which is where the work actually
    happens. This exists so the ladder can be started from a PowerShell prompt
    without remembering which environment variables rungs.py reads, and so the
    two destructive things about a ladder run - spending erase cycles, and
    clearing the sweep log - are deliberate rather than incidental.

    WHAT A RUNG COSTS, so a run is started with its length in mind. The timed
    window per point scales inversely with the core clock, two seconds at
    480 MHz and proportionally longer below it, so each point collects about
    the same number of exchanges wherever it sits on the ladder. Driven
    traffic per rung, at 54 points:

        480 MHz  ~2 min      32 MHz  ~27 min
        240 MHz  ~4 min      24 MHz  ~22 min  (33 points)
        120 MHz  ~7 min      16 MHz   ~6 min  (6 points)
         64 MHz ~14 min       8 MHz  ~12 min  (6 points)
                              4 MHz       -   (establishes nothing)

    The whole ladder is therefore a couple of hours of traffic plus nine build
    and flash cycles. -DryRun prints the plan and its estimate and touches
    neither the board nor the log.

.PARAMETER BoardHost
    The board's hostname or address. Falls back to $env:X8_HOST.

.PARAMETER Rungs
    Core clocks in MHz to run, in the order given. The default is all nine
    descending, which is what rungs.py does when given none.

.PARAMETER DryRun
    Print what would be built, flashed and swept, with a wall-time estimate,
    and exit. Nothing is flashed, no erase cycle is spent and the sweep log is
    not touched. The host-side selftests still run, because they are free and
    a ladder started against a broken tool wastes an afternoon.

.PARAMETER ResetCsv
    Delete every row from the sweep log and start it again from nothing.

    THIS THROWS AWAY EVERY MEASUREMENT IN IT, including rungs this run is not
    going to retake, so the log afterwards describes only what follows. It
    asks before doing it unless -Force is given. The markdown tables are left
    alone: each describes one run and is rewritten by its own rung.

.PARAMETER Force
    Answer yes to the -ResetCsv confirmation. For unattended runs.

.PARAMETER NoSweep
    Build, flash and gate each rung without sweeping it. Passed through to
    rungs.py.

.PARAMETER SweepOnly
    Sweep whatever is already flashed, building and flashing nothing. Passed
    through to rungs.py.

.EXAMPLE
    .\tools\pwsh_run_ladder.ps1 -BoardHost board.local -DryRun
    What the full ladder would do, and roughly how long it would take.

.EXAMPLE
    .\tools\pwsh_run_ladder.ps1 -BoardHost board.local -Rungs 32
    One rung, appended to the existing log.

.EXAMPLE
    .\tools\pwsh_run_ladder.ps1 -BoardHost board.local -ResetCsv
    The full ladder into an empty log, after confirming the old rows go.
#>
[CmdletBinding()]
param(
    [string]$BoardHost = $env:X8_HOST,
    [int[]]$Rungs,
    [switch]$DryRun,
    [switch]$ResetCsv,
    [switch]$Force,
    [switch]$NoSweep,
    [switch]$SweepOnly
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Tools = $PSScriptRoot
$Repo = Split-Path -Parent $Tools
$Csv = Join-Path $Repo 'docs\measured\sweep_log.csv'
$RungsPy = Join-Path $Tools 'rungs.py'

# The ladder, and the driven traffic each rung costs at the scaled window.
# Points are what the rung has actually returned rather than the 54 a full
# grid would be: a rung that establishes fewer lengths sweeps fewer points and
# finishes sooner, and an estimate that ignored that would be wrong by hours
# at the bottom of the ladder.
#
# TWO VARIABLES AND NOT AN ORDERED DICTIONARY, deliberately. An
# `[ordered]@{480 = 54; ...}` indexes INTEGERS BY POSITION rather than by key,
# so `$Ladder[480]` asks for the four hundred and eightieth entry of a
# nine-entry collection. A plain hashtable indexes by key, and the order the
# ladder is walked in is its own list.
$LadderOrder = @(480, 240, 120, 64, 32, 24, 16, 8, 4)
$LadderPoints = @{
    480 = 54; 240 = 54; 120 = 54; 64 = 54; 32 = 50
    24 = 33; 16 = 6; 8 = 6; 4 = 0
}
$RefMhz = 480.0
$RefSeconds = 2.0

function Get-DwellSeconds {
    param([int]$Mhz)
    if ($Mhz -le 0) { return $RefSeconds }
    return ($RefSeconds / $Mhz) * $RefMhz
}

function Get-RungMinutes {
    param([int]$Mhz)
    if (-not $LadderPoints.ContainsKey($Mhz)) { return $null }
    $points = $LadderPoints[$Mhz]
    return [math]::Round(($points * (Get-DwellSeconds $Mhz)) / 60.0, 1)
}

function Test-HostSide {
    # The gates that cost nothing and catch a broken tool before the board is
    # touched. A ladder started against a tool whose selftest fails spends
    # erase cycles proving it.
    $checks = @(
        @{ Name = 'rungs.py';     Args = @($RungsPy, '--selftest') },
        @{ Name = 'linktable.py'; Args = @((Join-Path $Tools 'linktable.py'), '--selftest') },
        @{ Name = 'linklen.py';   Args = @((Join-Path $Tools 'linklen.py'), '--selftest') }
    )
    $bad = 0
    foreach ($c in $checks) {
        $out = & python @($c.Args) 2>&1
        $line = ($out | Select-String -Pattern 'selftest:' | Select-Object -Last 1)
        if ($LASTEXITCODE -eq 0) {
            Write-Host ("  ok       {0,-14} {1}" -f $c.Name, $line)
        } else {
            Write-Host ("  FAILED   {0,-14} {1}" -f $c.Name, $line)
            $bad++
        }
    }
    return $bad
}

function Clear-SweepLog {
    param([switch]$Confirmed)

    if (-not (Test-Path $Csv)) {
        Write-Host "  the sweep log does not exist yet, so there is nothing to clear"
        return $true
    }

    $rows = @(Get-Content -LiteralPath $Csv | Select-Object -Skip 1).Count
    $versions = @(Import-Csv -LiteralPath $Csv |
        Select-Object -ExpandProperty fw -Unique | Sort-Object) -join ', '
    $clocks = @(Import-Csv -LiteralPath $Csv |
        Select-Object -ExpandProperty core_mhz -Unique |
        Sort-Object { [int]$_ } -Descending) -join ', '

    Write-Host ""
    Write-Host "  THE SWEEP LOG IS ABOUT TO BE EMPTIED." -ForegroundColor Yellow
    Write-Host ("  {0}" -f $Csv)
    Write-Host ("  {0} row(s), firmware {1}, core clocks {2} MHz" -f $rows, $versions, $clocks)
    Write-Host "  Every one of those rows goes, including rungs this run will not retake."

    if (-not $Confirmed) {
        # THE ROW COUNT RATHER THAN y/n, so the answer cannot be given without
        # having read what is about to go.
        #
        # AND A SHELL THAT CANNOT PROMPT IS A REFUSAL, not a silent clearing.
        # Read-Host throws outright under -NonInteractive, which is how this
        # runs from an agent or a scheduled task, and the one safe reading of
        # "nobody can be asked" is to keep the measurements.
        try {
            $answer = Read-Host "  Type the number of rows to confirm, or anything else to keep them"
        } catch {
            Write-Host "  this shell cannot prompt, so the rows are KEPT." -ForegroundColor Yellow
            Write-Host "  Pass -Force to clear the log without being asked."
            return $false
        }
        if ($answer -ne "$rows") {
            Write-Host "  kept. Nothing was cleared and nothing has been swept."
            return $false
        }
    }

    # Keep a copy outside the repository, because a measurement is expensive
    # to retake and this is the one action that cannot be undone from here.
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $backup = Join-Path ([System.IO.Path]::GetTempPath()) ("sweep_log-$stamp.csv")
    Copy-Item -LiteralPath $Csv -Destination $backup
    Remove-Item -LiteralPath $Csv
    Write-Host ("  cleared. The rows that were there are in {0}" -f $backup)
    return $true
}

# ---------------------------------------------------------------- the run

# REFUSALS PRINT AND EXIT RATHER THAN Write-Error, because
# $ErrorActionPreference is Stop here: a Write-Error terminates the script on
# the spot and the exit code below it never runs, so every documented code
# would have been 1 whatever the reason.
function Deny {
    param([string]$Why, [int]$Code = 2)
    Write-Host "pwsh_run_ladder: $Why" -ForegroundColor Red
    exit $Code
}

if ($SweepOnly -and $NoSweep) {
    Deny "-SweepOnly and -NoSweep ask for opposite things."
}

$want = if ($Rungs) { $Rungs } else { $LadderOrder }

Write-Host ""
Write-Host "=== the host-side gates, before the board is touched"
$bad = Test-HostSide
if ($bad -gt 0) {
    Deny "$bad host-side selftest(s) failed. The ladder is not started." 3
}

Write-Host ""
Write-Host "=== the plan"
$total = 0.0
foreach ($mhz in $want) {
    $mins = Get-RungMinutes $mhz
    if ($null -eq $mins) {
        Write-Host ("  {0,4} MHz   not a rung in the ladder; rungs.py will refuse it" -f $mhz)
        continue
    }
    $total += $mins
    $points = $LadderPoints[$mhz]
    if ($points -eq 0) {
        Write-Host ("  {0,4} MHz   {1,6:N1} s a point, establishes nothing, so no points expected" -f $mhz, (Get-DwellSeconds $mhz))
    } else {
        Write-Host ("  {0,4} MHz   {1,6:N1} s a point x {2,2} points = {3,5:N1} min of traffic" -f $mhz, (Get-DwellSeconds $mhz), $points, $mins)
    }
}
Write-Host ("  ---- {0:N1} min of driven traffic, plus a build and flash for each rung" -f $total)
if ($ResetCsv) { Write-Host "  and the sweep log is to be emptied first" }

if ($DryRun) {
    Write-Host ""
    Write-Host "=== dry run, so nothing below was done"
    $argv = @($RungsPy)
    if ($BoardHost) { $argv += @('--host', $BoardHost) }
    if ($NoSweep) { $argv += '--no-sweep' }
    if ($SweepOnly) { $argv += '--sweep-only' }
    $argv += ($want | ForEach-Object { "$_" })
    Write-Host ("  python {0}" -f ($argv -join ' '))
    Write-Host "  no erase cycle was spent and the sweep log was not touched"
    exit 0
}

if (-not $BoardHost) {
    Deny "No board host. Pass -BoardHost or set X8_HOST."
}
if (-not $env:X8_PASSWORD) {
    Deny "No X8_PASSWORD in the environment, which rungs.py needs to reach the board."
}
# Only a flash needs the signing key, so a sweep of what is already running
# is not held up for the want of one.
if (-not $env:X8_KEYS -and -not $SweepOnly) {
    Deny "No X8_KEYS in the environment, so there is no signing key to flash with."
}

if ($ResetCsv) {
    Write-Host ""
    Write-Host "=== the sweep log"
    if (-not (Clear-SweepLog -Confirmed:$Force)) { exit 1 }
}

Write-Host ""
Write-Host "=== handing over to rungs.py, which does the work"
$argv = @($RungsPy, '--host', $BoardHost)
if ($NoSweep) { $argv += '--no-sweep' }
if ($SweepOnly) { $argv += '--sweep-only' }
$argv += ($want | ForEach-Object { "$_" })

$started = Get-Date
& python @argv
$rc = $LASTEXITCODE
$elapsed = (Get-Date) - $started

Write-Host ""
Write-Host ("=== {0:N1} min elapsed, rungs.py exited {1}" -f $elapsed.TotalMinutes, $rc)
if (Test-Path $Csv) {
    $rows = @(Get-Content -LiteralPath $Csv | Select-Object -Skip 1).Count
    Write-Host ("    the sweep log now holds {0} row(s)" -f $rows)
}
exit $rc
