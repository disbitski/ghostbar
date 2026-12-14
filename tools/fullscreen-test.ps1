# Simulates an app going fullscreen and back (like Chrome playing a video),
# then films the taskbar strip to catch any frosted "flash" before it clears.
param([string]$OutDir = "$PSScriptRoot\..\obj\fstest")
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public class FsDpi { [DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); }
"@
[FsDpi]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
Get-ChildItem $OutDir -Filter *.png | Remove-Item

$screen = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$stripH = 60   # bottom pixels: the taskbar band, avoiding the icons' vertical centre
$grab = {
    $bmp = New-Object System.Drawing.Bitmap $screen.Width, $stripH
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($screen.X, $screen.Bottom - $stripH, 0, 0, $bmp.Size)
    $g.Dispose(); $bmp
}

$form = New-Object System.Windows.Forms.Form
$form.FormBorderStyle = 'None'; $form.StartPosition = 'Manual'; $form.Bounds = $screen
$form.BackColor = [System.Drawing.Color]::Black; $form.TopMost = $true; $form.ShowInTaskbar = $false
$form.Show(); $form.Activate()
$t = [Diagnostics.Stopwatch]::StartNew()
while ($t.ElapsedMilliseconds -lt 2000) { [System.Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
$form.Close(); $form.Dispose()

$frames = @()
$t.Restart()
while ($t.ElapsedMilliseconds -lt 1500) {
    [System.Windows.Forms.Application]::DoEvents()
    $frames += ,@($t.ElapsedMilliseconds, (& $grab))
}
Start-Sleep -Milliseconds 1500
$final = & $grab

# Compare each frame with the settled look: mean brightness of a left-hand
# band of the strip (wallpaper only, no icons there).
function Get-Luma($bmp) {
    $sum = 0; $n = 0
    for ($x = 20; $x -lt 1200; $x += 16) { for ($y = 5; $y -lt $stripH; $y += 6) {
        $c = $bmp.GetPixel($x, $y); $sum += 0.299*$c.R + 0.587*$c.G + 0.114*$c.B; $n++ } }
    [math]::Round($sum / $n, 1)
}
$finalLuma = Get-Luma $final
$final.Save("$OutDir\final.png")
"settled brightness: $finalLuma"
$i = 0
foreach ($f in $frames) {
    $l = Get-Luma $f[1]
    $d = [math]::Round([math]::Abs($l - $finalLuma), 1)
    "{0,5} ms  brightness {1,6}  diff {2,5}" -f $f[0], $l, $d
    if ($d -gt 4) { $f[1].Save(("$OutDir\frame_{0:D4}ms.png" -f $f[0])) }
    $f[1].Dispose(); $i++
}
