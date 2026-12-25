# Launches Mednafen on Shining Force III, plays input movie slot 9 (the graveyard turn into the 3D
# close-up and back), then saves a state about every 1.6 s. Saves rotate through slots 1-4.
#
# Each save is copied out only once it is complete. The slot file must be newer than before the
# save, its size must hold steady and its gzip stream must decompress to the end. Otherwise the
# copy could be a stale earlier save in that slot, or a half-written file. The original 2026-12-25
# run lacked this check, and 19 of its 150 copies were truncated.
#
# Writes into a NEW folder, OutDir:
#   s000.mc ... sNNN.mc  the states
#   times.txt            index, seconds since movie playback started
#   hashes.txt           index, MD5 of each state file
#   provenance.txt       Mednafen version line and executable MD5, disc file MD5s, movie file MD5
#
# Usage: .\trace.ps1 -Disc <game .cue> -MednafenDir <folder holding mednafen.exe> -OutDir <new folder>
# Note: Mednafen's movie and state slots are per game. This overwrites state slots 1-4 for this disc.
param([Parameter(Mandatory)][string]$Disc, [Parameter(Mandatory)][string]$MednafenDir,
      [Parameter(Mandatory)][string]$OutDir, [int]$Count = 150)
$ErrorActionPreference = "Stop"
if ((Test-Path $OutDir) -and (Get-ChildItem $OutDir)) { throw "OutDir must be new or empty: $OutDir" }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$m = $MednafenDir
$n = "Shining Force III (USA).e311d215758a7ffeacce54b7adef8424"   # Mednafen's file-name stem for this disc
$movie = "$m\mcm\$n.9.mcm"
if (-not (Test-Path $movie)) { throw "input movie not found: $movie" }

# Provenance: which emulator, which disc, which input.
$ver = (& "$m\mednafen.exe" 2>&1 | Select-Object -First 3) -join " "
$ver += " exe-md5=$((Get-FileHash "$m\mednafen.exe" -Algorithm MD5).Hash)"
$discDir = Split-Path $Disc
$discFiles = @($Disc) + (Select-String -Path $Disc -Pattern 'FILE "(.+?)"' | ForEach-Object { Join-Path $discDir $_.Matches[0].Groups[1].Value })
@("mednafen: $ver") +
    ($discFiles | ForEach-Object { "disc file: $(Split-Path $_ -Leaf) md5=$((Get-FileHash $_ -Algorithm MD5).Hash)" }) +
    @("movie: $(Split-Path $movie -Leaf) md5=$((Get-FileHash $movie -Algorithm MD5).Hash)") |
    Set-Content "$OutDir\provenance.txt"

Add-Type -Name KT -Namespace S -MemberDefinition @'
[DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, int flags, int extra);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
'@
function Key([byte]$scan) { [S.KT]::keybd_event(0, $scan, 8, 0); Start-Sleep -Milliseconds 90; [S.KT]::keybd_event(0, $scan, 10, 0); Start-Sleep -Milliseconds 60 }
function Front($h) { [S.KT]::keybd_event(0x12, 0, 0, 0); [S.KT]::SetForegroundWindow($h) | Out-Null; [S.KT]::keybd_event(0x12, 0, 2, 0); Start-Sleep -Milliseconds 300 }
function GzipComplete($path) {
    # A whole gzip member decompresses to exactly the length in its 8-byte trailer (ISIZE, mod 2^32).
    # A truncated file throws, or ends early and disagrees with the last 4 bytes it does have.
    # Checked against the 2026-12-25 run: this flags exactly its 19 truncated copies and passes the other 131.
    $bytes = [IO.File]::ReadAllBytes($path)
    if ($bytes.Length -lt 18 -or $bytes[0] -ne 0x1f -or $bytes[1] -ne 0x8b) { return $false }
    $isize = [BitConverter]::ToUInt32($bytes, $bytes.Length - 4)
    $ms = New-Object IO.MemoryStream(,$bytes)
    $gz = New-Object IO.Compression.GZipStream($ms, [IO.Compression.CompressionMode]::Decompress)
    $buf = New-Object byte[] 1048576; [uint64]$total = 0
    try { while (($r = $gz.Read($buf, 0, $buf.Length)) -gt 0) { $total += $r } } catch { return $false } finally { $gz.Dispose() }
    return (($total % 4294967296) -eq $isize)
}

$p = Start-Process -FilePath "$m\mednafen.exe" -ArgumentList "`"$Disc`"" -WorkingDirectory $m -PassThru
Start-Sleep 8
$p.Refresh(); $h = $p.MainWindowHandle; Front $h
# Shift+9 selects movie slot 9, Shift+F7 plays it.
foreach ($b in 0x0A, 0x41) { [S.KT]::keybd_event(0, 0x2A, 8, 0); Start-Sleep -Milliseconds 60; Key $b; [S.KT]::keybd_event(0, 0x2A, 10, 0); Start-Sleep -Milliseconds 400 }
$t0 = Get-Date
$slotScan = @{1 = 0x02; 2 = 0x03; 3 = 0x04; 4 = 0x05}
for ($i = 0; $i -lt $Count; $i++) {
    if ([S.KT]::GetForegroundWindow() -ne $h) { Front $h }
    $k = 1 + ($i % 4); $src = "$m\mcs\$n.mc$k"
    $before = if (Test-Path $src) { (Get-Item $src).LastWriteTimeUtc } else { [datetime]::MinValue }
    Key $slotScan[$k]; Key 0x3F   # select slot k, then F5 (save)
    $ts = ((Get-Date) - $t0).TotalSeconds
    # Wait until the save is new, its size is stable and its gzip stream is whole.
    $ok = $false
    for ($w = 0; $w -lt 40 -and -not $ok; $w++) {
        Start-Sleep -Milliseconds 100
        if (-not (Test-Path $src)) { continue }
        $f1 = Get-Item $src
        if ($f1.LastWriteTimeUtc -le $before) { continue }
        Start-Sleep -Milliseconds 100
        if ((Get-Item $src).Length -ne $f1.Length) { continue }
        $ok = GzipComplete $src
    }
    if (-not $ok) { "{0:D3} {1:N2} SAVE NOT CONFIRMED" -f $i, $ts | Add-Content "$OutDir\times.txt"; continue }
    $dst = "$OutDir\s{0:D3}.mc" -f $i
    Copy-Item $src $dst
    # Check the copy itself too: the slot could be rewritten between the check and the copy.
    if (-not (GzipComplete $dst)) { Remove-Item $dst; "{0:D3} {1:N2} COPY INCOMPLETE" -f $i, $ts | Add-Content "$OutDir\times.txt"; continue }
    "{0:D3} {1:N2}" -f $i, $ts | Add-Content "$OutDir\times.txt"
    "{0:D3} {1}" -f $i, (Get-FileHash $dst -Algorithm MD5).Hash | Add-Content "$OutDir\hashes.txt"
}
$p.CloseMainWindow() | Out-Null
$got = @(Get-ChildItem $OutDir -Filter "s*.mc").Count
"done: $OutDir, $got of $Count states captured"
# Indices are wall-clock slots, so a given index is not the same scene phase from one run to the next.
if ($got -lt $Count) { Write-Error "$($Count - $got) saves were not captured; see times.txt"; exit 1 }
