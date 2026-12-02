#!/bin/bash
# Run the current build on a real PSP through PSPLink (Git Bash on Windows).
# Needs: PSP connected by USB with PSPLink running (libusb-win32 driver for "PSP Type B").
# Host root (host0:/) = build/psp/PSP/GAME/NFS3PSP (NFS3.PAK + nfs3psp.prx); the game's log is written there live.
#   scripts/psp-run.sh [seconds] [input-script-file]
# NFS3_SUB=eu: run the build from build/<NFS3_PRX_DIR> in the subfolder host0:/eu (its own NFS3.PAK, settings, log).
# The game quits itself after [seconds] (autoexit; PSP_KEEP=1: leaves it running); prints the log's statistics at the end. "scripts/psp-run.sh 0" only resets the PSP.
set -u
PROJ="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="$PROJ/tools/downloads/pspsh-windows-3.2.1/x/psplinkusb-windows"
HOST="$PROJ/build/psp/PSP/GAME/NFS3PSP"
SUB="${NFS3_SUB:-}"
ROOT="$HOST${SUB:+/$SUB}"
SECS="${1:-60}"
INPUT="${2:-}"

if ! tasklist | grep -qi usbhostfs_pc; then
    powershell -NoProfile -Command "Start-Process -WindowStyle Hidden -WorkingDirectory '$(cygpath -w "$HOST")' -FilePath '$(cygpath -w "$TOOLS/usbhostfs_pc.exe")' -ArgumentList '-n','.' -RedirectStandardOutput '$(cygpath -w "$PROJ/build/usbhostfs.log")' -RedirectStandardError '$(cygpath -w "$PROJ/build/usbhostfs.err")'" || exit 1
    sleep 3
fi
sh_() { (cd "$TOOLS" && timeout 15 ./pspsh.exe -e "$1" 2>&1); }

# back to a clean PSPLink (ends a running game), then wait until the shell answers again
sh_ "reset" >/dev/null
for i in $(seq 1 30); do
    sleep 1
    sh_ "ls host0:/" 2>/dev/null | grep -q "NFS3.PAK" && break
done
[ "$SECS" = 0 ] && exit 0

cp "$PROJ/${NFS3_PRX_DIR:-build/nfs3}/nfs3psp.prx" "$ROOT/"
rm -f "$ROOT/input.txt"
[ -n "$INPUT" ] && cp "$INPUT" "$ROOT/input.txt"
rm -f "$ROOT/nfs3log.txt"
if [ "${PSP_KEEP:-0}" != 1 ] && [ "$SECS" -gt 0 ]; then
    grep -v '^autoexit=' "$ROOT/settings.txt" 2>/dev/null > "$ROOT/settings.tmp"; mv "$ROOT/settings.tmp" "$ROOT/settings.txt"
    echo "autoexit=$((SECS + 5))" >> "$ROOT/settings.txt"
fi
sh_ "./${SUB:+$SUB/}nfs3psp.prx" | head -3
sleep "$SECS"
rm -f "$PROJ/build/psp-last-nfs3log.txt"
[ "${PSP_KEEP:-0}" = 1 ] || sleep 12   # autoexit + log close
cp "$ROOT/nfs3log.txt" "$PROJ/build/psp-last-nfs3log.txt" || echo "psp-run: no nfs3log.txt - the game did not start (PSPLink?)" >&2
grep -v '^autoexit=' "$ROOT/settings.txt" 2>/dev/null > "$ROOT/settings.tmp"; mv "$ROOT/settings.tmp" "$ROOT/settings.txt"
# The game ends itself: unless PSP_KEEP=1, autoexit=<seconds> is added to settings.txt for the run (sceKernelExitGame
# back to PSPLink). Left running, the USB link died sooner or later; a PSPLink reset of the running game froze the
# PSP.
grep -E "gpu: vblank|^profile|FATAL|^pacing|^me: |^idle" "$ROOT/nfs3log.txt" | tail -30
# race frame rate: the presented frames per second ("pacing: fps") of the 2-s windows with more than 40000
# primitives (race scenes; the front end draws far fewer), min / average / max
awk '/^gpu: vblank/ { pr = 0; for (i = 1; i <= NF; i++) if ($i == "prims") pr = $(i-1) }
     /^pacing: fps/ { f = $3 + 0; if (pr > 40000 && f > 0) { s += f; n++; if (!mn || f < mn) mn = f; if (f > mx) mx = f } }
     END { if (n) printf "RACE: %.1f fps average (min %d, max %d) over %d samples\n", s / n, mn, mx, n }' "$ROOT/nfs3log.txt"
