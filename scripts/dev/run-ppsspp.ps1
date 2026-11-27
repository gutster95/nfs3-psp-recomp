# Stage the EBOOT + data pack into PPSSPP's portable memstick, run for N seconds, show the log.
# PPSSPP: tools\ppsspp (or the GT2 project's copy). Needs build\nfs3\EBOOT.PBP and build\NFS3.PAK.
#   -Seconds N        run time
#   -InputFile path   scripted input (input.txt: "<vblank> <button> <frames>" lines)
# build\settings.txt is copied next to the EBOOT when present (PPSSPP: me_gpu=0).
param([int]$Seconds = 15, [string]$InputFile = "")
$proj = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$pp = Join-Path $proj "tools\ppsspp"
if (-not (Test-Path $pp)) { $pp = Join-Path (Split-Path -Parent $proj) "GT2 Port\tools\ppsspp" }
$g = Join-Path $pp "memstick\PSP\GAME\NFS3PSP"
New-Item -ItemType Directory -Force $g | Out-Null
Copy-Item (Join-Path $proj "build\nfs3\EBOOT.PBP") $g
if (-not (Test-Path "$g\NFS3.PAK")) {
    New-Item -ItemType HardLink -Path "$g\NFS3.PAK" -Target (Join-Path $proj "build\NFS3.PAK") | Out-Null
}
$set = Join-Path $proj "build\settings.txt"
if (Test-Path $set) { Copy-Item $set $g }
Remove-Item "$g\input.txt" -ErrorAction SilentlyContinue
if ($InputFile) { Copy-Item (Resolve-Path $InputFile) "$g\input.txt" }
Remove-Item "$g\nfs3log.txt" -ErrorAction SilentlyContinue
$p = Start-Process (Join-Path $pp "PPSSPPWindows64.exe") -ArgumentList "`"$g\EBOOT.PBP`"" -PassThru
Start-Sleep $Seconds
Stop-Process $p -ErrorAction SilentlyContinue
Start-Sleep 1
Get-Content "$g\nfs3log.txt"
