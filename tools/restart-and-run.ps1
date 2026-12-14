# Restarts the Explorer shell, then starts Ghostbar.exe. Handy after a rebuild,
# since Explorer keeps the old helper DLL loaded until it restarts.
Add-Type @"
using System; using System.Runtime.InteropServices;
public class CtW { [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint p); }
"@
$h = [CtW]::FindWindow("Shell_TrayWnd", $null); $shellPid = 0
[CtW]::GetWindowThreadProcessId($h, [ref]$shellPid) | Out-Null
Write-Host "Restarting Explorer shell (pid $shellPid)..."
Stop-Process -Id $shellPid -Force
for ($i = 0; $i -lt 20; $i++) { Start-Sleep -Milliseconds 500; if ([CtW]::FindWindow("Shell_TrayWnd", $null) -ne [IntPtr]::Zero) { break } }
if ([CtW]::FindWindow("Shell_TrayWnd", $null) -eq [IntPtr]::Zero) { Write-Host "Explorer did not come back by itself; starting it."; Start-Process explorer.exe; Start-Sleep 5 }
Write-Host "Taskbar is back. Waiting a few seconds before starting Ghostbar..."
Start-Sleep 4
Start-Process "$PSScriptRoot\..\Ghostbar.exe"
Write-Host "Ghostbar started."
