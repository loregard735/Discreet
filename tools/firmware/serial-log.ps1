# Raw serial logger: proves whether anything arrives from the board at all.
# Opens the port with DTR/RTS left low, so boards with a half-wired auto-reset
# circuit are not held in reset while we listen (see README, "Verified on hardware").
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/firmware/serial-log.ps1 -Port COM3 -Seconds 90
#   -Seconds 0 listens until Ctrl-C.
param(
    [string]$Port = 'COM3',
    [int]$Baud = 115200,
    [int]$Seconds = 90
)

try {
    $sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, 'None', 8, 'One'
    $sp.DtrEnable = $false
    $sp.RtsEnable = $false
    $sp.Open()
}
catch {
    Write-Output "cannot open $Port : $($_.Exception.Message)"
    exit 1
}

$window = if ($Seconds -le 0) { 'until Ctrl-C' } else { "for ${Seconds}s" }
Write-Output "listening on $Port @ $Baud $window"
$deadline = if ($Seconds -le 0) { [datetime]::MaxValue } else { (Get-Date).AddSeconds($Seconds) }
$total = 0
$sb = New-Object System.Text.StringBuilder

function Write-Line {
    Write-Output ("{0}  {1}" -f (Get-Date -Format HH:mm:ss.fff), $sb.ToString())
    [void]$sb.Clear()
}

try {
    while ((Get-Date) -lt $deadline) {
        $chunk = $sp.ReadExisting()
        if ($chunk.Length -eq 0) {
            Start-Sleep -Milliseconds 20   # ReadExisting never blocks: don't spin a core
            continue
        }
        $total += $chunk.Length
        foreach ($c in $chunk.ToCharArray()) {
            if ($c -eq "`n") { Write-Line }
            elseif ($c -eq "`r") { }
            elseif ([int]$c -lt 32 -or [int]$c -gt 126) { [void]$sb.Append('?') }   # garbage = wrong baud
            else { [void]$sb.Append($c) }
            if ($sb.Length -ge 400) { Write-Line }   # no newline at all, still show it
        }
    }
}
finally {
    # Runs on Ctrl-C too, so the port is released for the next upload.
    if ($sb.Length -gt 0) { Write-Output ("partial: " + $sb.ToString()) }
    Write-Output "done: $total bytes received"
    $sp.Close()
}
