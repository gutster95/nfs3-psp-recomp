#!/bin/bash
# Build the game EBOOT (dev: inside the WSL distro GT2PSPDev; converter: Linux, macOS). Needs
# `python -m nfs3psp recomp` to have been run (generated/).
# Output: build/nfs3/EBOOT.PBP (+ nfs3psp.prx for PSPLink, nfs3psp ELF for psp-gdb / addr2line)
# XMB images: build/ICON0.PNG and build/PIC1.PNG (scripts/make_eboot_images.py) when they exist.
set -euo pipefail
[ -f /etc/profile.d/pspdev.sh ] && . /etc/profile.d/pspdev.sh   # WSL setup; the pspdev Docker image sets PSPDEV/PATH itself
PROJ="$(cd "$(dirname "$0")/.." && pwd)"
# NFS3_WORK: scratch directory for builds (dev WSL distro: /root, on the Linux FS - much faster than /mnt/c; the
# converter on Linux/macOS: a folder the user can write)
WORK="${NFS3_WORK:-/root}"
[ -n "${PSPDEV:-}" ] && export PATH="$PSPDEV/bin:$PATH"
# Media Engine library (once per setup): third_party/me-custom-core -> $WORK/mepoc/build/mecorelib
[ -f "$WORK/mepoc/build/mecorelib/libme-core-lib.a" ] || bash "$PROJ/scripts/me/build-sample.sh" poc > /dev/null
B=${NFS3_BUILD_DIR:-$WORK/nfs3build}
mkdir -p "$B"
cd "$B"
psp-cmake -DNFS3_GEN_DIR="${NFS3_GEN_DIR-}" -DGEN_EXTRA="${GEN_EXTRA--Os -DNFS3_NO_TRACE -DNFS3_GTE_OUTLINE}" \
    -DRT_EXTRA="${RT_EXTRA-}" -DALL_EXTRA="${ALL_EXTRA-}" \
    -DNFS3_ICON0="$PROJ/build/ICON0.PNG" -DNFS3_PIC1="$PROJ/build/PIC1.PNG" \
    -DME_LIB_DIR="$WORK/mepoc/build/mecorelib" -DME_INC_DIR="$WORK/meinc" "$PROJ/runtime" >/dev/null   # re-run: picks up new source files
make -j"$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" > make.log 2>&1 || { grep -E "error|Error" make.log | head -30; exit 1; }
grep -E "warning" make.log | head -20 || true
test -f EBOOT.PBP
OUT="$PROJ/${NFS3_OUT:-build/nfs3}"
mkdir -p "$OUT"
cp EBOOT.PBP nfs3psp.prx nfs3psp "$OUT/"   # prx + elf: PSPLink / psp-gdb
ls -l "$OUT/EBOOT.PBP"
