# NFS3 PSP

Need for Speed III: Hot Pursuit (PlayStation) running natively on the PSP. Not in an emulator: the game's MIPS code
is recompiled to C and built as a regular PSP program, with the PS1 hardware (GPU, GTE, SPU, CD drive, MDEC movies,
memory card) rewritten for the PSP.

You bring your own disc. This repository has no game code and no game data. The converter turns your disc into a
PSP folder on your own computer.

## What you need

- A PSP with custom firmware
- Your own Need for Speed III: Hot Pursuit disc as `.cue`/`.bin` (or `.bin.ecm`)

  | Version | Serial | PSP folder |
  |---|---|---|
  | USA | **SLUS-00620** | `PSP/GAME/NFS3PSP` |
  | Europe (English, French, German, Spanish, Italian, Swedish) | **SLES-01154** | `PSP/GAME/NFS3PSPEU` |

  Each version gets its own folder and save data, so both can sit side by side. The European version runs at 50 Hz
  like on a PAL PlayStation, so game speed and lap times match a PAL console.
- Python 3 on your computer (Windows: from python.org, tick "Add python.exe to PATH"; Linux and macOS usually have it)
- About 2 GB of free disk space while converting

## Converting

1. Download `nfs3-psp-converter-0.1.1.zip` from [Releases](https://github.com/gutster95/nfs3-psp-recomp/releases/latest)
   and unpack it (downloading the repository works the same way).
2. Start the converter:
   - Windows: double-click `convert.bat`
   - macOS: double-click `convert.command`
   - Linux: run `./convert.sh`
3. Your browser opens. Under **Your disc**, click **Browse** and pick the disc image, or paste its path. The disc is
   checked at once; the converter tells you which version it found.
4. To install straight onto your PSP: connect it by USB, start **USB Connection** on the PSP and pick its memory
   stick under **Your PSP** (or click **Find PSP**). If the game is already on the PSP, only the files that changed
   are copied - an update usually replaces just the start file, not the 470 MB data pack. Saves and settings stay.
5. Click **Start**. Without a PSP selected, the result is in `output/PSP/GAME` (`NFS3PSP` or `NFS3PSPEU`): copy it to
   your memory stick under `PSP/GAME`, or press **Install on PSP only** later. Start the game from the XMB.

The first run downloads a PSP compiler (about 150 MB, checked against a fixed checksum). After that a conversion
takes a few minutes. Everything happens locally; nothing is uploaded anywhere.

The converter recognises a disc by its game code (the executable and FRONT.BIN), not by the whole image, so other
dumps of a supported version work too. Other builds are rejected with "Unknown game code".

## Settings menu

Press **L + R + SELECT** at any time - title screen, menus or in a race - to open the settings menu. The game
pauses while it is open; closing it saves the settings.

| Option | |
|---|---|
| Picture | **16:9** (the 3D view is widened, the HUD moves out to the edges) or **4:3** |
| Texture filter | **smooth** (bilinear filtering on 3D textures) or **sharp** |
| FPS / CPU counter | frame rate and CPU load in the corner |
| L / R buttons | which shoulder buttons act as the PS1's L1/R1 |
| Media Engine (faster) | draws the graphics on the PSP's second CPU: about 8 fps more in races. Takes effect at the next start. On by default; switch it off if you see glitches |

## Features

- Native code on the PSP, rendered at the PSP's resolution (480x272) instead of a scaled 320x240 picture.
- Real 16:9: the camera sees more to the sides, the track renderer's culling is widened so nothing pops in at the
  edges, the HUD keeps its proportions and sits at the screen edges.
- Bilinear texture filtering on the 3D scene (text and menus stay sharp).
- No CD drive: the disc is converted into a data pack on the memory stick; loading is fast and silent.
- Saves go to normal PSP save data.
- Media Engine mode (second CPU, on by default) for higher frame rates.

## Performance

Measured on a PSP-3000 in a race, 16:9:

| | main CPU only | with the Media Engine |
|---|---|---|
| easy stretch (scripted test) | ~52 fps | ~58 fps (capped at 60) |
| real driving | ~43 fps | ~50 fps, 60 in light scenes, ~30 in the heaviest |

The game's own limit is 60 fps. Heavy scenes (many cars, dense scenery) still drop: the PSP has no geometry
coprocessor, so the PS1's GTE math runs in software, and every PS1 primitive becomes its own GE draw call.

## Known issues

- Europe with the Media Engine on: graphics glitches in the front-end menus (on the language screen, rows that were
  highlighted before keep the left half of their light streak). Races are fine. Without the Media Engine the menus
  are clean.
- Heavy race scenes drop to ~30 fps.
- If you see flicker or tearing, switch the Media Engine off in the settings menu (it takes effect at the next start).
- PSP-1000 (32 MB): one report so far (issue #1): Europe reaches a race, USA crashed while loading one. Not solved yet.

## How it works (developers)

```
PYTHONPATH=src python -m nfs3psp extract "ISO/US/<disc>.cue" --out extracted-US
PYTHONPATH=src python -m nfs3psp recomp                       # -> generated/*.c + game.h (profile us)
PYTHONPATH=src python -m nfs3psp recomp --disc eu --files extracted-EU/files --out generated-eu
PYTHONPATH=src python -m nfs3psp pack "ISO/US/<disc>.cue" --out build/NFS3.PAK
PYTHONPATH=src python -m nfs3psp derive                       # profile of another build from a known one
wsl -d <pspdev distro> -u root -- bash scripts/build.sh       # -> build/nfs3/EBOOT.PBP
python scripts/build_psp.py --pspdev <toolchain>              # the converter's build, no WSL/CMake
```

Every PS1 function becomes a C function; the game's PsyQ libraries run as recompiled code against a thin hardware
layer (BIOS HLE, CD-ROM, GPU -> GE, SPU/XA, MDEC, pad, memory card). The European profile is derived from the USA one
by masked instruction signatures. See `docs/ARCHITECTURE.md` and `docs/DEVLOG.md`.

## Legal

Unofficial fan project, not affiliated with or endorsed by Electronic Arts or Sony Interactive Entertainment. Need
for Speed is a trademark of Electronic Arts. No game code or data is included; you need your own original disc.

## License

MIT (code in this repository only). `third_party/me-custom-core`: MIT, see its LICENSE.md.
