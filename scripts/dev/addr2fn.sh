#!/bin/bash
# Map PRX-relative addresses (exprint "Address", or EPC/RA minus the module base) to the nearest symbol.
#   scripts/dev/addr2fn.sh <elf> <hex offset>...
[ -f /etc/profile.d/pspdev.sh ] && . /etc/profile.d/pspdev.sh
export PATH=/opt/pspdev/bin:$PATH
ELF=$1; shift
psp-nm -n "$ELF" | grep -i " t " > /tmp/addr2fn.nm
for a in "$@"; do
    awk -v A=$((a)) '{ v = strtonum("0x" $1); if (v <= A) last = $0; else { printf "%s -> %s (+0x%x)\n", "'"$a"'", last, A - strtonum("0x" substr(last, 1, 8)); exit } }' /tmp/addr2fn.nm
done
