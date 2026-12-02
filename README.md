# Need for Speed III: Hot Pursuit -> PSP (static recompilation)

Work in progress. A native PSP port of the PlayStation version of *Need for Speed III: Hot Pursuit*: every PS1
function is translated from MIPS R3000 to C and compiled for the PSP; the game's own PsyQ libraries run as
recompiled code against a thin hardware layer (BIOS HLE, CD-ROM, GPU -> GE, SPU/XA, MDEC, pad, memory card).

**No game data is part of this repository.** The port is built from your own disc by the tooling here.

## Supported discs
| Disc | Serial | PSP folder | Status |
|---|---|---|---|
| Need for Speed III: Hot Pursuit (USA) | SLUS-00620 | PSP/GAME/NFS3PSP | front end and races run; performance work in progress |
| Need for Speed III: Hot Pursuit (Europe) (En,Fr,De,Es,It,Sv) | SLES-01154 | PSP/GAME/NFS3PSPEU | front end and races run (PAL, 50 Hz) |

Discs are recognised by their game code (SHA-1 over the EXE and FRONT.BIN), so other dumps of the same version work.

## Converter
Start `convert.bat` (Windows), `convert.command` (macOS) or `convert.sh` (Linux); Python 3 is needed. A local web
page opens: pick your disc image(s) (`.cue`, `.bin` or `.bin.ecm`), optionally the PSP's memory stick, and press
Start. The converter recompiles the game code, converts the disc into the data pack, downloads the pinned PSP
toolchain once (SHA-256 checked) and builds `output/PSP/GAME/<folder>` (EBOOT.PBP + NFS3.PAK), then copies it onto
the PSP if one was picked (only changed files). Custom firmware is needed to start it.

Target: 30 fps on a real PSP.

## Workflow (developer)
```
PYTHONPATH=src python -m nfs3psp extract "ISO/US/<disc>.cue" --out extracted-US
PYTHONPATH=src python -m nfs3psp functions          # partition into functions
PYTHONPATH=src python -m nfs3psp recomp             # -> generated/*.c + game.h
PYTHONPATH=src python -m nfs3psp pack "ISO/US/<disc>.cue" --out build/NFS3.PAK
python scripts/make_eboot_images.py                 # XMB icon/background (own artwork)
wsl -d <pspdev distro> -u root -- bash scripts/build.sh   # -> build/nfs3/EBOOT.PBP
powershell scripts/dev/package-psp.ps1 -Install E    # EBOOT.PBP + NFS3.PAK onto the memory stick
```
See `docs/ARCHITECTURE.md` and `docs/DEVLOG.md`.

## License
MIT (code in this repository only).
