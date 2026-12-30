# SPDX-License-Identifier: FSL-1.1-ALv2
<#
Bench tool for a real pager, until the HumanNeeded app can do it: pairs the pager over USB and sends the
Bluetooth broadcasts of docs/pager-protocol.md from this Windows PC. Windows PowerShell 5.1, no installs.

  .\pager-bench.ps1 pair COM7        make a key, store it here, give it to the pager
  .\pager-bench.ps1 done             "done" for 30 s
  .\pager-bench.ps1 needs            "needs you" until Enter, then "cleared" for 30 s
  .\pager-bench.ps1 needs -Seconds 5 same, but clears by itself after 5 s
  .\pager-bench.ps1 hardware COM7    self-test, then says whether motor and buzzer draw current
  .\pager-bench.ps1 usb COM7 STATUS  send one USB command and print the reply
  .\pager-bench.ps1 vector           print the test payload used by pager/test (sends nothing)

The key and counters are kept in %LOCALAPPDATA%\HumanNeeded-pager-bench.json. Use it on a test PC only.
#>
param([Parameter(Mandatory, Position = 0)][ValidateSet('pair', 'done', 'needs', 'usb', 'hardware', 'vector')][string]$Do,
      [Parameter(Position = 1)][string]$Port,
      [Parameter(Position = 2, ValueFromRemainingArguments)][string[]]$Command, [int]$Seconds = 0)
$ErrorActionPreference = 'Stop'
$file = Join-Path $env:LOCALAPPDATA 'HumanNeeded-pager-bench.json'

function ConvertTo-Hex([byte[]]$b) { -join ($b | ForEach-Object { $_.ToString('x2') }) }
function ConvertFrom-Hex([string]$s) { [byte[]](0..($s.Length / 2 - 1) | ForEach-Object { [Convert]::ToByte($s.Substring($_ * 2, 2), 16) }) }

function New-Payload([byte[]]$Key, [bool]$Needs, [bool]$Done, [uint32]$Counter, [byte]$NeedsSeq, [byte]$DoneSeq) {
    $p = New-Object byte[] 16
    $p[0] = 1
    $p[1] = [int]$Needs + 2 * [int]$Done
    [BitConverter]::GetBytes($Counter).CopyTo($p, 2)   # little-endian
    $p[6] = $NeedsSeq
    $p[7] = $DoneSeq
    $aes = [Security.Cryptography.Aes]::Create()
    $aes.Mode = 'ECB'; $aes.Padding = 'None'; $aes.Key = $Key
    , $aes.CreateEncryptor().TransformFinalBlock($p, 0, 16)
}

function Send-Usb([string]$Line) {
    if (-not $Port) { throw 'Which COM port? See Device Manager, e.g. COM7' }
    $s = New-Object IO.Ports.SerialPort $Port, 115200
    $s.DtrEnable = $true; $s.ReadTimeout = 2000; $s.NewLine = "`n"
    $s.Open()
    try {
        Start-Sleep -Milliseconds 100; $s.DiscardInBuffer()   # left over from an earlier program
        $s.WriteLine($Line)
        do { $reply = $s.ReadLine() } while ($reply.StartsWith('!'))   # events may come in between
        $reply
    } finally { $s.Close() }
}

function Send-Air([bool]$Needs, [bool]$Done, [int]$ForSeconds) {
    $now = [uint32][DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    $st.counter = [Math]::Max([uint32]$st.counter + 1, $now)
    $st | ConvertTo-Json | Set-Content $file -Encoding ascii
    $payload = New-Payload (ConvertFrom-Hex $st.key) $Needs $Done $st.counter $st.needsSeq $st.doneSeq
    $m = [Windows.Devices.Bluetooth.Advertisement.BluetoothLEManufacturerData]::new()
    $m.CompanyId = 0xFFFF; $m.Data = [Runtime.InteropServices.WindowsRuntime.WindowsRuntimeBufferExtensions]::AsBuffer($payload)
    $pub = New-Object Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementPublisher
    # PowerShell 5.1 can't call Add() on a Windows Runtime list by itself: go through its .NET interface.
    $list = [Collections.Generic.ICollection[Windows.Devices.Bluetooth.Advertisement.BluetoothLEManufacturerData]]
    [void]$list.GetMethod('Add').Invoke($pub.Advertisement.ManufacturerData, [object[]]@($m.PSObject.BaseObject))
    $pub.Start()
    try {
        if ($ForSeconds) { Start-Sleep $ForSeconds } else { Read-Host 'Broadcasting. Enter = clear' | Out-Null }
        "  $($pub.Status): needs=$Needs done=$Done counter=$($st.counter)"
    } finally { $pub.Stop() }
}

if ($Do -eq 'vector') {
    ConvertTo-Hex (New-Payload (ConvertFrom-Hex '000102030405060708090a0b0c0d0e0f') $true $false 0x01020304 7 9)
    return
}
if ($Do -eq 'usb') { Send-Usb ($Command -join ' '); return }
if ($Do -eq 'hardware') {
    [void](Send-Usb 'SELFTEST')
    'Watch the pager, one part at a time: red, green, blue, motor 2 s, buzzer 2 s.'
    Start-Sleep 11
    try { $status = Send-Usb 'STATUS' } catch { throw 'The pager no longer answers: it probably restarted, because the supply gave way.' }
    $s = $status | ConvertFrom-Json
    if (-not $s.motor) { throw "This needs firmware 0.0.3 or newer. The pager said: $status" }
    if (-not ($s.motor.want + $s.buzzer.want)) { throw 'No result: the pager restarted, or it is in the jig.' }
    foreach ($part in 'motor', 'buzzer') {
        $p = $s.$part
        $full = if ($p.want) { [Math]::Round(100 * $p.got / $p.want) } else { 0 }
        if (-not $p.us) { "$($part): not measured. The supply was only $($s.supply.mv) mV, or there is no USB power." }
        elseif ($p.us -lt 1000 -or $p.dipped) { "$($part): draws current, so it is connected. It ran at $full % of full$(if ($p.dipped) { '; the supply sagged and allowed no more' })." }
        elseif ($s.supply.tight) { "$($part): DRAWS NO CURRENT. Bad solder joint, or a broken part or transistor." }
        else { "$($part): the supply did not sag. Normal with a battery. Without one, the part draws no current." }
    }
    if ($s.supply.limit -lt 1000) { "The pager has restarted during an alert: alerts are at $($s.supply.limit / 10) %." }
    $status
    return
}
if ($Do -eq 'pair') {
    $rng = [Security.Cryptography.RandomNumberGenerator]::Create()
    $key = New-Object byte[] 16; $rng.GetBytes($key)
    $id = New-Object byte[] 4; $rng.GetBytes($id)
    if (Test-Path $file) { $id = ConvertFrom-Hex (Get-Content $file -Raw | ConvertFrom-Json).id }
    $reply = Send-Usb "PAIR $(ConvertTo-Hex $id) $(ConvertTo-Hex $key)"
    if ($reply.Trim() -ne 'OK') { throw "The pager said: $reply" }
    [pscustomobject]@{ id = ConvertTo-Hex $id; key = ConvertTo-Hex $key; counter = 0; needsSeq = 0; doneSeq = 0 } |
        ConvertTo-Json | Set-Content $file -Encoding ascii
    "Paired as $(ConvertTo-Hex $id)."
    return
}

if (-not (Test-Path $file)) { throw 'Pair first: .\pager-bench.ps1 pair COM7' }
$st = Get-Content $file -Raw | ConvertFrom-Json
Add-Type -AssemblyName System.Runtime.WindowsRuntime
[void][Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementPublisher, Windows.Devices.Bluetooth, ContentType = WindowsRuntime]
[void][Windows.Devices.Bluetooth.Advertisement.BluetoothLEManufacturerData, Windows.Devices.Bluetooth, ContentType = WindowsRuntime]
if ($Do -eq 'done') {
    $st.doneSeq = ($st.doneSeq + 1) % 256
    Send-Air $false $true 30
} else {
    $st.needsSeq = ($st.needsSeq + 1) % 256
    Send-Air $true $false $Seconds
    Send-Air $false $false 30
}
