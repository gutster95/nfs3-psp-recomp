# Need for Speed III: Hot Pursuit -> PSP (static recompilation)

Work in progress. A native PSP port of the PlayStation version of *Need for Speed III: Hot Pursuit*: every PS1
function is translated from MIPS R3000 to C and compiled for the PSP; the game's own PsyQ libraries run as
recompiled code against a thin hardware layer (BIOS HLE, CD-ROM, GPU -> GE, SPU/XA, MDEC, pad, memory card).

**No game data is part of this repository.** The port is built from your own disc by the tooling here.

Based on the [Gran Turismo 2 PSP recomp](https://github.com/gutster95/gt2-psp-recomp) (runtime and tooling).

## Supported discs (planned)
| Disc | Serial | Status |
|---|---|---|
| Need for Speed III: Hot Pursuit (USA) | SLUS-00620 | recompiles (2847 functions), runtime bring-up next |
| Need for Speed III: Hot Pursuit (Europe) (En,Fr,De,Es,It,Sv) | SLES-01154 | profile to be derived |

Target: 30 fps on a real PSP.

## Workflow (developer)
```
PYTHONPATH=src python -m nfs3psp extract "ISO/US/<disc>.cue" --out extracted-US
PYTHONPATH=src python -m nfs3psp functions          # partition into functions
PYTHONPATH=src python -m nfs3psp recomp             # -> generated/*.c + game.h
```
See `docs/ARCHITECTURE.md` and `docs/DEVLOG.md`.

## License
MIT (code in this repository only).
