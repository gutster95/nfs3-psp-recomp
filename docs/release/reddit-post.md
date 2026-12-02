Post for r/PSP (also fits r/needforspeed and r/emulation). Title, images and body below.

---

**Title:** After GT2, I recompiled Need for Speed III: Hot Pursuit into a native PSP game - 16:9, PSP resolution, no CD loading (USA + Europe)

**Images** (build/shots/reddit, in this order):
1. 1-start-go.png
2. 2-motel-strip.png
3. 3-desert-town.png
4. 4-canyon.png
5. 5-car-select.png
6. 6-europe-race.png

**Body:**

Some of you saw the Gran Turismo 2 port a while ago. Same idea, different game: Need for Speed III: Hot Pursuit,
the PS1 version, running on the PSP as a normal homebrew program. It doesn't use an emulator. The PS1 code gets
translated to C and compiled for the PSP, and the PS1 hardware (graphics chip, geometry math, sound, CD drive,
memory card) is rebuilt on top of what the PSP has.

**What's different from playing it in POPS**

- Rendered at 480x272 instead of a stretched 320x240 picture
- Proper 16:9. You actually see more of the road at the sides, and I widened the game's own culling so scenery
  doesn't pop in at the edges. The HUD keeps its normal shape
- Optional texture smoothing on the 3D scene (menus and text stay sharp)
- No CD drive, so loading is quick and quiet
- Saves go to regular PSP save data
- Settings menu on L + R + SELECT: 16:9 / 4:3, texture filter, FPS counter, shoulder button layout, and a
  "Media Engine" switch

**Versions**

- USA **SLUS-00620**
- Europe **SLES-01154** (all six languages)

Each one gets its own PSP folder and its own saves. The European one runs at 50 Hz like a PAL PlayStation, so lap
times and game speed are the same as on a PAL console.

**No game files are shared**

You run a converter on your PC (Windows, macOS, Linux, double-click, it opens in your browser), pick your own
.cue/.bin and it builds the PSP folder from your disc. If your PSP is plugged in over USB it installs it directly,
and updates only copy what changed. The disc is recognised by its game code, so any clean dump of those two
versions should work. You need custom firmware.

**Frame rate, honestly**

The game itself caps at 60. On the main CPU alone races sit around 43 fps when you actually drive (more on open
stretches). With the Media Engine switch on, the PSP's second CPU does the graphics work and that goes up to about
50 on average, 60 in lighter parts. Busy sections with lots of scenery still drop to around 30. The PSP has no
geometry coprocessor, so all of the PS1's 3D math runs in software, and every PS1 polygon turns into its own draw
call on the PSP. That's where the time goes, and it's what I'm working on next.

The Media Engine mode is off by default for now. It's the newer part and I want more people to try it before it
becomes the default. Switch it on in the settings menu and restart the game.

**Known issues**

- European version in 16:9: during a long pause the picture sometimes flips to 4:3 with black bars
- Heavy scenes drop to ~30 fps
- Only tested on a PSP-3000. If you have a 1000 or 2000, I'd like to hear whether it runs

**Download and instructions**

https://github.com/gutster95/nfs3-psp-recomp

**Disclaimer:** This project was heavily supported by AI. The recompiler and especially the performance work
wouldn't have happened without it.

---

Before posting:
- Push the current master first (the converter, the Europe support and the settings menu are only local so far).
- There is no GitHub release yet: either make one and link `releases/latest`, or keep the repository link (the
  converter runs straight from the downloaded repository).
- Test the "Media Engine" menu switch with real buttons once before posting; scripted input does not reach the menu.
- The numbers: main CPU ~43 / ME ~50 fps are from the user's own race (2026-11-29); the scripted test gives ~52 / ~58.
