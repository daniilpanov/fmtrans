# CLI-level integration test: real daemon processes driven by the Russian CLI.
# PowerShell port of tests/cli_test.sh (Windows PowerShell 5.1 compatible).
param([string]$Cli = "./build/fmtrans.exe")

# The CLI prints UTF-8 Cyrillic; decode native output as UTF-8 (not ANSI).
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$ErrorActionPreference = 'Continue'

function Get-FreePort {
  $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
  $listener.Start()
  $port = ([System.Net.IPEndPoint]$listener.LocalEndpoint).Port
  $listener.Stop()
  $port
}

# Runs the CLI and returns its stdout lines. Fails the test on any nonzero
# exit code (set -e parity). stderr stays untouched, like in the bash script.
# No param() on purpose: every token (e.g. --port) lands in $args verbatim.
function Invoke-Cli {
  $argv = @($args)
  $output = & $Cli @argv
  if ($LASTEXITCODE -ne 0) {
    [Console]::Error.WriteLine("FAIL invoke: '" + ($argv -join ' ') + "' exited with code $LASTEXITCODE")
    exit 1
  }
  return $output
}

# Same as Invoke-Cli but discards stdout (bash: ... >/dev/null).
function Invoke-CliQuiet {
  $argv = @($args)
  $null = & $Cli @argv
  if ($LASTEXITCODE -ne 0) {
    [Console]::Error.WriteLine("FAIL invoke: '" + ($argv -join ' ') + "' exited with code $LASTEXITCODE")
    exit 1
  }
}

function Assert-Contains {
  param([string]$Text, [string]$Needle, [string]$Label)
  if (-not $Text.Contains($Needle)) {
    [Console]::Error.WriteLine("FAIL ${Label}: expected '$Needle' in: $Text")
    exit 1
  }
}

function Assert-NotContains {
  param([string]$Text, [string]$Needle, [string]$Label)
  if ($Text.Contains($Needle)) {
    [Console]::Error.WriteLine("FAIL ${Label}: did not expect '$Needle' in: $Text")
    exit 1
  }
}

function Assert-Equal {
  param([string]$Actual, [string]$Expected, [string]$Label)
  if ($Actual -cne $Expected) {
    [Console]::Error.WriteLine("FAIL $Label")
    exit 1
  }
}

$Root = Join-Path ([System.IO.Path]::GetTempPath()) ("fmtrans-cli-" + [guid]::NewGuid().ToString("N").Substring(0, 10))
[System.IO.Directory]::CreateDirectory($Root) | Out-Null
$HadFmtransHome = [System.Environment]::GetEnvironmentVariable("FMTRANS_HOME") -ne $null
$OldFmtransHome = $env:FMTRANS_HOME

try {
  $PA = Get-FreePort; $PB = Get-FreePort; $PC = Get-FreePort; $PD = Get-FreePort
  foreach ($d in @("a", "b", "c", "d")) {
    [System.IO.Directory]::CreateDirectory((Join-Path $Root $d)) | Out-Null
  }

  $env:FMTRANS_HOME = Join-Path $Root "a"
  Invoke-Cli daemon start --port $PA --name alpha
  $env:FMTRANS_HOME = Join-Path $Root "b"
  Invoke-Cli daemon start --port $PB --name beta
  $env:FMTRANS_HOME = Join-Path $Root "c"
  Invoke-Cli daemon start --port $PC --name gamma
  $env:FMTRANS_HOME = Join-Path $Root "d"
  Invoke-Cli daemon start --port $PD --name delta

  $env:FMTRANS_HOME = Join-Path $Root "a"
  $status = (Invoke-Cli status) -join "`n"
  Assert-Contains $status "alpha" "status name"
  Assert-Contains $status "публичное" "status access"

  $env:FMTRANS_HOME = Join-Path $Root "b"
  Invoke-CliQuiet connect "127.0.0.1:$PC"
  $env:FMTRANS_HOME = Join-Path $Root "a"
  Invoke-CliQuiet connect "127.0.0.1:$PB"

  $env:FMTRANS_HOME = Join-Path $Root "a"
  $devices = (Invoke-Cli devices) -join "`n"
  Assert-Contains $devices "beta" "devices direct"
  # REVERTME: auto-sharing disabled, gamma must NOT appear via sharing.
  Assert-NotContains $devices "gamma" "devices no shared"

  [System.IO.File]::WriteAllText((Join-Path $Root "source.txt"), "privet cli")
  Invoke-CliQuiet put "127.0.0.1:$PB" (Join-Path $Root "source.txt") "cli/file.txt"
  $browse = (Invoke-Cli browse "127.0.0.1:$PB" cli) -join "`n"
  Assert-Contains $browse "file.txt" "browse"
  Invoke-CliQuiet get "127.0.0.1:$PB" "cli/file.txt" (Join-Path $Root "result.txt")
  Assert-Equal ([System.IO.File]::ReadAllText((Join-Path $Root "result.txt"))) "privet cli" "get content"

  Invoke-Cli msg "127.0.0.1:$PB" "privet soobshchenie"
  $msgs = (Invoke-Cli msgs "127.0.0.1:$PB") -join "`n"
  Assert-Contains $msgs "privet soobshchenie" "messages"

  $env:FMTRANS_HOME = Join-Path $Root "b"
  Invoke-CliQuiet disconnect "127.0.0.1:$PC"
  $devicesB = (Invoke-Cli devices) -join "`n"
  if ($devicesB.Contains("gamma")) {
    [Console]::Error.WriteLine("FAIL disconnect")
    exit 1
  }

  # Folder transfer in both directions.
  [System.IO.Directory]::CreateDirectory((Join-Path $Root "folder/inner")) | Out-Null
  [System.IO.File]::WriteAllText((Join-Path $Root "folder/one.txt"), "odin")
  [System.IO.File]::WriteAllText((Join-Path $Root "folder/inner/two.txt"), "dva")
  $env:FMTRANS_HOME = Join-Path $Root "a"
  Invoke-CliQuiet put "127.0.0.1:$PB" (Join-Path $Root "folder") "book"
  Assert-Equal ([System.IO.File]::ReadAllText((Join-Path $Root "b/data/book/one.txt"))) "odin" "folder put"
  Assert-Equal ([System.IO.File]::ReadAllText((Join-Path $Root "b/data/book/inner/two.txt"))) "dva" "nested put"
  Invoke-CliQuiet get "127.0.0.1:$PB" "book" (Join-Path $Root "downloaded")
  Assert-Equal ([System.IO.File]::ReadAllText((Join-Path $Root "downloaded/one.txt"))) "odin" "folder get"

  # Live WebSocket event stream (bash: timeout 5 ... events ... > file 2>&1 &).
  $eventsFile = Join-Path $Root "events.txt"
  $eventsErrFile = Join-Path $Root "events.err.txt"
  $env:FMTRANS_HOME = Join-Path $Root "a"
  $eventsProc = Start-Process -FilePath $Cli -ArgumentList @("events", "127.0.0.1:$PB") `
      -RedirectStandardOutput $eventsFile -RedirectStandardError $eventsErrFile `
      -PassThru -NoNewWindow
  Start-Sleep -Seconds 1
  $env:FMTRANS_HOME = Join-Path $Root "a"
  Invoke-CliQuiet msg "127.0.0.1:$PB" "zhivoe sobytie"
  Start-Sleep -Seconds 1
  if (-not $eventsProc.WaitForExit(4000)) {
    try { $eventsProc.Kill() } catch { }
    $eventsProc.WaitForExit(5000) | Out-Null
  }
  $eventsText = [System.IO.File]::ReadAllText($eventsFile, [System.Text.Encoding]::UTF8)
  Assert-Contains $eventsText "zhivoe sobytie" "events"

  $env:FMTRANS_HOME = Join-Path $Root "a"
  $daemonStatus = (Invoke-Cli daemon status) -join "`n"
  Assert-Contains $daemonStatus "запущен" "daemon status"

  Write-Output "cli: all tests passed"
}
finally {
  # Backstop for the bash `timeout 5` guarantee: never leak the events child.
  if ($null -ne $eventsProc -and -not $eventsProc.HasExited) {
    try { $eventsProc.Kill() } catch { }
  }
  foreach ($d in @("a", "b", "c", "d")) {
    $env:FMTRANS_HOME = Join-Path $Root $d
    # Cleanup mirrors bash: ... >/dev/null 2>&1 || true — never abort here.
    $null = & $Cli daemon stop 2>$null
  }
  if ($HadFmtransHome) {
    $env:FMTRANS_HOME = $OldFmtransHome
  }
  else {
    Remove-Item Env:FMTRANS_HOME -ErrorAction SilentlyContinue
  }
  Remove-Item -Recurse -Force $Root -ErrorAction SilentlyContinue
}
