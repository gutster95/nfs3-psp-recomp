# Assemble a folder ready to copy onto a real PSP memory stick: build\psp\PSP\GAME\NFS3PSP\{EBOOT.PBP, NFS3.PAK}
# and, with -Install <drive>, copy it onto the memory stick (only files that changed).
# EBOOT.PBP: scripts/build.sh (or scripts/dev/pgo.sh build) -> build\nfs3. The pack comes from
# `python -m nfs3psp pack <cue>` (converted once on the PC from the user's disc), hard-linked (no extra disk space).
# Dev files in the folder (input.txt, settings.txt, logs, nfs3psp.prx for PSPLink) are never copied to the stick.
param([string]$Install = "")
$proj = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$g = Join-Path $proj "build\psp\PSP\GAME\NFS3PSP"
New-Item -ItemType Directory -Force $g | Out-Null
Copy-Item (Join-Path $proj "build\nfs3\EBOOT.PBP") $g -Force
$pak = Join-Path $proj "build\NFS3.PAK"
$dst = Join-Path $g "NFS3.PAK"
if ((Test-Path $pak) -and -not (Test-Path $dst)) { New-Item -ItemType HardLink -Path $dst -Target $pak | Out-Null }
$files = "EBOOT.PBP", "NFS3.PAK"
Get-ChildItem $g -File | Where-Object { $_.Name -in $files } | Select-Object Name, Length
if ($Install) {
    $t = Join-Path ($Install.TrimEnd(':', '\') + ":\") "PSP\GAME\NFS3PSP"
    New-Item -ItemType Directory -Force $t | Out-Null
    foreach ($f in $files) {
        $s = Join-Path $g $f; $d = Join-Path $t $f
        if (-not (Test-Path $s)) { continue }
        $same = (Test-Path $d) -and ((Get-Item $d).Length -eq (Get-Item $s).Length) -and
                ((Get-FileHash $d -Algorithm MD5).Hash -eq (Get-FileHash $s -Algorithm MD5).Hash)
        if ($same) { "$f unchanged" } else { Copy-Item $s $d -Force; "$f copied" }
    }
}
