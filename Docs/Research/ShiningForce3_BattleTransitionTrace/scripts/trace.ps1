# Launches Mednafen on SF3, plays movie slot 9 (graveyard turn into the 3D battle), then saves a
# state roughly every second (slots 1-4 in rotation, each copied out at once) with a small grab.
param([string]$Disc, [string]$MednafenDir, [string]$OutDir, [int]$Count = 150)
$m = $MednafenDir
$o = $OutDir; New-Item -ItemType Directory -Force "$o\st" | Out-Null
$n = "Shining Force III (USA).e311d215758a7ffeacce54b7adef8424"
Add-Type -Name KT -Namespace S -MemberDefinition @'
[DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, int flags, int extra);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
'@
function Key([byte]$scan) { [S.KT]::keybd_event(0, $scan, 8, 0); Start-Sleep -Milliseconds 90; [S.KT]::keybd_event(0, $scan, 10, 0); Start-Sleep -Milliseconds 60 }
$p = Start-Process -FilePath "$m\mednafen.exe" -ArgumentList "`"$Disc`"" -WorkingDirectory $m -PassThru
"pid $($p.Id)"
Start-Sleep 8
$p.Refresh(); $h = $p.MainWindowHandle
[S.KT]::keybd_event(0x12, 0, 0, 0); [S.KT]::SetForegroundWindow($h) | Out-Null; [S.KT]::keybd_event(0x12, 0, 2, 0); Start-Sleep -Milliseconds 400
# Shift+9 (movie slot 9), Shift+F7 (play)
foreach ($b in 0x0A, 0x41) { [S.KT]::keybd_event(0, 0x2A, 8, 0); Start-Sleep -Milliseconds 60; Key $b; [S.KT]::keybd_event(0, 0x2A, 10, 0); Start-Sleep -Milliseconds 400 }
$t0 = Get-Date
$slotScan = @{1=0x02; 2=0x03; 3=0x04; 4=0x05}
for ($i = 0; $i -lt $Count; $i++) {
    if ([S.KT]::GetForegroundWindow() -ne $h) { [S.KT]::keybd_event(0x12, 0, 0, 0); [S.KT]::SetForegroundWindow($h) | Out-Null; [S.KT]::keybd_event(0x12, 0, 2, 0); Start-Sleep -Milliseconds 200 }
    $k = 1 + ($i % 4)
    Key $slotScan[$k]; Key 0x3F   # digit, F5
    $ts = ((Get-Date) - $t0).TotalSeconds
    Start-Sleep -Milliseconds 350
    $src = "$m\mcs\$n.mc$k"
    Copy-Item $src ("$o\st\s{0:D3}.mc" -f $i) -Force
    & ffmpeg -v error -y -f gdigrab -i "hwnd=$h" -frames:v 1 -vf scale=320:-1 ("$o\st\g{0:D3}.png" -f $i) 2>$null
    "{0:D3} {1:N2}" -f $i, $ts | Add-Content "$o\times.txt"
}
"done"
