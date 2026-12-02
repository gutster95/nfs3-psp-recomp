# Architecture

A native PSP port by static recompilation: every function of the PS1 executable and its overlay becomes a C
function compiled for the PSP's Allegrex CPU. The game's own PsyQ/EA libraries keep running as recompiled code
against a thin layer that emulates the PS1 hardware at register level (GPU, SPU, CD-ROM, MDEC, timers, pad) or at
BIOS level (memory card, events). No game data is in the repository: the tools build everything from the user's disc.

```
disc (.cue/.bin)  --extract-->  files (SLUS_006.20, FRONT.BIN, ...)  --functions/recomp-->  generated/*.c + game.h
                  --pack----->  build/NFS3.PAK (sector pack the runtime's CD-ROM reads)
generated/ + runtime/  --scripts/build.sh (WSL, pspdev)-->  build/nfs3/EBOOT.PBP
PSP: ms0:/PSP/GAME/NFS3PSP/{EBOOT.PBP, NFS3.PAK}
```

## Tooling (src/nfs3psp, `PYTHONPATH=src python -m nfs3psp <cmd>`)
- `disc.py`, `ecm.py`: MODE2/2352 images, ISO9660 walk, XA Form 2 files kept raw.
- `pack.py`: the data pack NFS3.PAK (magic `NFS3PAK1`): runs of sectors, Form 1 as 2048 bytes, Form 2 / streams
  (XA audio, STR movies) as raw 2336-byte sectors. Indexed by LBA, so the runtime serves the game's own CD commands.
- `profiles.py`: one **profile** per game build (text ranges, overlay loader, entry, hooks/overrides at that
  build's addresses, PAL, memory profile) and one **edition** per PSP folder (folder, title, save name). Discs are
  identified by a code id (SHA-1 over the EXE + FRONT.BIN).
- Versions: USA SLUS-00620 (profile `us`, edition `usa`, folder NFS3PSP) and Europe SLES-01154 (profile `eu`,
  edition `eur`, folder NFS3PSPEU, PAL: 50 Hz vblanks). `derive.py` + `sigmap.py` derive a profile from a known one
  by masked instruction signatures (code moved by a few bytes; data addresses read from the lui/addiu pairs that
  build them; hook/override sites must be bit-identical with the same masked code around). A memory profile is
  never only mapped from another build: each build gets its own profile run (functions are flagged by the paths
  one run took), OR-ed with the mapped one.
- `program.py`, `analysis.py`: partition every module into functions, separate code from data, switch tables.
- `recomp.py` + `regflow.py` + `flagflow.py`: MIPS -> C (below). Emits one `.c` per module, `funcs.h`, `tables.c`
  (address -> function per module) and `game.h` (the profile's constants for the runtime: no per-version `#ifdef`s).

## Program model
- The EXE (SLUS_006.20, 0x117000 bytes at 0x80010000, entry 0x800C6CA8) holds an **empty window**
  0x80010008-0x800472D8. FRONT.BIN (front end: code + data, no header) is loaded raw into it by 0x8008B278
  (no arguments, async EA file API 0x800D658C/0x800D7698). During races the window is heap.
- Modules: `resident` (text 0x800496D8-0x800F3F18: race code, EA libraries, PsyQ), `boot` (the stub
  `jr ra; li v0,0` at 0x80010000 that survives the overlay), `ovl0` (FRONT.BIN, code 0x80014B78-0x80042B10).
  Calls into the window go through the currently loaded module (`rt_call_ovl`).
- The front loader is wrapped by the runtime (`NFS3_OVL_LOADER`); it records overlay `NFS3_OVL_FIXED` (0).
- setjmp only as the BIOS A0:13 stub (PsyQ intr.c, ResetCallback); no longjmp, no task switching: no resume points.

## Recompiler (recomp.py)
- One C function per PS1 function on a `PsxCpu` context; PS1 registers live in C locals and are written back only
  where a callee can read them. The register flow is interprocedural and exact (regflow.py: `CLOB` = registers a
  function or its callees may write; hand-written library code returns results in t0-t2 and keeps a1 alive).
- Delay slots resolved statically; `jr ra` -> `return`; other `jr` -> switch over known labels or `rt_jump`;
  `jalr` -> `rt_call` (dispatch by address and loaded module).
- Memory: 2 MB RAM array at a link-time constant address, all mirrors masked. Inline fast path for RAM, out of line
  for scratchpad / I/O. Stack and memory-profiled functions use unchecked accesses (`ram_*o`). Exact R3000 results
  where code depends on them (division by zero, lwl/lwr).
- `POLL()` at backward branches (budgeted) delivers interrupts, CD sectors, timers and vblanks.
- GTE: commands inlined with the command word known at compile time (gte_fast.h); FLAG only computed where the
  game reads it (flagflow.py: 179 of 186 commands without FLAG).
- Patches: `HOOKS` (C before an instruction) and `OVERRIDE` (C instead of one) from the profile.
- Stack switches: libapi SetSp (0x800c6e04) runs GTE code on a scratchpad stack; callers reload sp after the call
  (`SP_SWITCH_SYMS`), `rt_check_sp` accepts scratchpad stacks.

## Runtime (runtime/)
| File | Role |
|---|---|
| main.c | entry, settings.txt, 333 MHz, start of all subsystems, loads the EXE from the pack |
| core.c | dispatcher, overlay loader wrapper, `rt_poll` (interrupts, vblank pacing, menu) |
| bios.c, cardfs.c, card.c, savedata.c | BIOS HLE (A0/B0/C0, events, root counter events), memory card file system on a 128 KB card image stored as PSP save data |
| io.c | I/O registers, interrupt controller, DMA, timers |
| cdrom.c | CD-ROM controller at register level, served from NFS3.PAK (async read-ahead) |
| gpu.c, gpuvbl.c | GP0/GP1 command stream, DMA2 ordering-table walk, frame statistics |
| ge.c | GPU -> PSP GE renderer: PS1 VRAM in eDRAM, texture page / CLUT cache, semi-transparency, mask bit, presentation (24-bit movie frames converted) |
| raster.c | software rasterizer (reference, 8-bit textures with settings.txt sw8) |
| me.c | Media Engine: the GPU path (ordering-table walk + GE list building) runs on the second CPU (settings.txt me_gpu) |
| gte.c, gte_fast.h | GTE |
| spu.c, mdec.c | SPU (ADPCM voices, ADSR, reverb, CD-XA), MDEC (movies) |
| sio.c, menu.c | pad (DualShock incl. analog), scripted input (input.txt), in-game settings menu (L+R+SELECT) |
| log.c, prof.c | ring-buffer log written by a low-priority thread, phase profiler |

## Build
- `scripts/build.sh` (WSL distro with pspdev): CMake build of runtime + generated code -> `build/nfs3/EBOOT.PBP`
  (+ `nfs3psp.prx` for PSPLink, `nfs3psp` ELF for addr2line). Generated code `-Os -DNFS3_NO_TRACE
  -DNFS3_GTE_OUTLINE`; runtime `-O2`. `scripts/build_psp.py` does the same without bash/CMake (converter).
- XMB images: `scripts/make_eboot_images.py` renders own artwork (no game assets) into build/ICON0.PNG,
  build/PIC1.PNG and the save icon (runtime/src/save_icon.h); the user's own pictures in Images/ are used instead
  when present.
- Linker script `runtime/ld/linkfile.prx` (scripts/make_linkfile.py) places hot functions first (16 KB I-cache).
- `scripts/dev/pgo.sh`: profile-guided build (instrumented run on the PSP through PSPLink).

## Testing
- PPSSPP (tools/ppsspp, `scripts/dev/run-ppsspp.ps1`) for quick checks, PCSX-Redux (tools/downloads, Lua scripts
  in docs/ref-lua.md) as the reference of what the game should do at the same moment, the real PSP through PSPLink
  (`scripts/psp-run.sh`) as the verdict. `build/input-skip.txt` drives the front end into a race.
