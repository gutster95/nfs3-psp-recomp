# Stage the EBOOT + data pack into PPSSPP's portable memstick, run for N seconds, show the log.
# PPSSPP: tools\ppsspp (or the GT2 project's copy). Needs build\nfs3\EBOOT.PBP and build\NFS3.PAK.
param([int]$Seconds = 15, [string]$Shot = "")
$proj = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$pp = Join-Path $proj "tools\ppsspp"
if (-not (Test-Path $pp)) { $pp = Join-Path (Split-Path -Parent $proj) "GT2 Port\tools\ppsspp" }
$g = Join-Path $pp "memstick\PSP\GAME\NFS3PSP"
New-Item -ItemType Directory -Force $g | Out-Null
Copy-Item (Join-Path $proj "build\nfs3\EBOOT.PBP") $g
if (-not (Test-Path "$g\NFS3.PAK")) {
    New-Item -ItemType HardLink -Path "$g\NFS3.PAK" -Target (Join-Path $proj "build\NFS3.PAK") | Out-Null
}
if (Test-Path (Join-Path $proj "build\settings.txt")) { Copy-Item (Join-Path $proj "build\settings.txt") $g }
Remove-Item "$g\nfs3log.txt" -ErrorAction SilentlyContinue
$p = Start-Process (Join-Path $pp "PPSSPPWindows64.exe") -ArgumentList "`"$g\EBOOT.PBP`"" -PassThru
Start-Sleep $Seconds
if ($Shot) {
    Add-Type -AssemblyName System.Windows.Forms, System.Drawing
    $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
    $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    $gr = [System.Drawing.Graphics]::FromImage($bmp)
    $gr.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size)
    $bmp.Save($Shot)
}
Stop-Process $p -ErrorAction SilentlyContinue
Start-Sleep 1
Get-Content "$g\nfs3log.txt"
