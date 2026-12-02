# Stage the EBOOT + data pack into PPSSPP's portable memstick, run for N seconds, show the log.
# PPSSPP: tools\ppsspp. Needs build\nfs3\EBOOT.PBP and build\NFS3.PAK.
#   -Seconds N        run time
#   -InputFile path   scripted input (input.txt: "<vblank> <button> <frames>" lines)
# build\settings.txt is copied next to the EBOOT when present (PPSSPP: me_gpu=0).
#   -Region eu        the European build (build\nfs3-eu, build\NFS3-EU.PAK, folder NFS3PSPEU)
param([int]$Seconds = 15, [string]$InputFile = "", [string]$Region = "us")
$proj = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$pp = Join-Path $proj "tools\ppsspp"
$eu = $Region -eq "eu"
$g = Join-Path $pp ("memstick\PSP\GAME\NFS3PSP" + $(if ($eu) { "EU" } else { "" }))
New-Item -ItemType Directory -Force $g | Out-Null
Copy-Item (Join-Path $proj ("build\nfs3" + $(if ($eu) { "-eu" } else { "" }) + "\EBOOT.PBP")) $g
if (-not (Test-Path "$g\NFS3.PAK")) {
    New-Item -ItemType HardLink -Path "$g\NFS3.PAK" -Target (Join-Path $proj ("build\NFS3" + $(if ($eu) { "-EU" } else { "" }) + ".PAK")) | Out-Null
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
