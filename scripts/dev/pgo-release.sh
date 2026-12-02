#!/bin/bash
# Profile for the release build (converter, scripts/build_psp.py --pgo-use data/pgo/<profile>), Git Bash on Windows.
#   scripts/dev/pgo-release.sh us|eu
# 1. instrumented build with scripts/build_psp.py --pgo-gen in the WSL distro GT2PSPDev (Linux GCC writes usable
#    profile file names; the same GCC 15.2 as the Windows toolchain package)
# 2. a race on the real PSP through PSPLink (build/input-race.txt, me_gpu=0: __gcov_dump hangs after the ME ran);
#    autoexit writes the counters to host0:/pgo
# 3. the .gcda files -> data/pgo/<profile>/{src,generated}/<file>.gcda (committed: counters, no game data)
# Needs generated/ (us) or generated-eu/ (eu) from `python -m nfs3psp recomp` and, for eu, build/NFS3-EU.PAK linked
# as build/psp/PSP/GAME/NFS3PSP/eu/NFS3.PAK (scripts/psp-run.sh NFS3_SUB=eu).
set -euo pipefail
PROJ="$(cd "$(dirname "$0")/../.." && pwd)"
W="$(cygpath -w "$PROJ")"
P="${1:?usage: pgo-release.sh us|eu}"
case "$P" in us) GEN=generated; SUB="";; eu) GEN=generated-eu; SUB=eu;; *) echo "us or eu"; exit 1;; esac
HOST="$PROJ/build/psp/PSP/GAME/NFS3PSP"
ROOT="$HOST${SUB:+/$SUB}"
WORK=build/psp-work-pgogen
MSYS_NO_PATHCONV=1 wsl -d GT2PSPDev -u root --cd "$W" -- python3 scripts/build_psp.py --pspdev /opt/pspdev \
    --gen "$GEN" --pgo-gen --work "$WORK" --out "build/pgogen-$P" --title "NFS3 PGO"
mkdir -p "$HOST/pgo"
find "$HOST/pgo" -maxdepth 1 -name '*.gcda' -delete
cp "$ROOT/settings.txt" "$PROJ/build/settings.pgo-$P.bak" 2>/dev/null || true
printf "me_gpu=0\nwidescreen=1\n" > "$ROOT/settings.txt"
NFS3_SUB="$SUB" NFS3_PRX_DIR="$WORK/rt-$GEN-pgogen" bash "$PROJ/scripts/psp-run.sh" 165 "$PROJ/build/input-race.txt" \
    > "$PROJ/build/pgo-release-$P.txt" 2>&1 || true
if [ -f "$PROJ/build/settings.pgo-$P.bak" ]; then cp "$PROJ/build/settings.pgo-$P.bak" "$ROOT/settings.txt"; else rm -f "$ROOT/settings.txt"; fi
grep -q "profile data written" "$PROJ/build/psp-last-nfs3log.txt" || { echo "no profile written (build/psp-last-nfs3log.txt)"; exit 1; }
OUT="$PROJ/data/pgo/$P"
rm -rf "$OUT"
mkdir -p "$OUT/src" "$OUT/generated"
n=0
for f in "$HOST"/pgo/*.gcda; do
    b="$(basename "$f")"
    rest="${b##*#rt-$GEN-pgogen#}"          # src#ge.c.gcda / generated#resident.c.gcda
    [ "$rest" = "$b" ] && continue
    cp "$f" "$OUT/${rest//#//}"
    n=$((n + 1))
done
echo "profile $P: $n files in data/pgo/$P ($(du -sh "$OUT" | cut -f1))"
