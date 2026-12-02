Post for r/PSP (also fits r/needforspeed and r/emulation). Title, images and body below.

---

**Title:** After GT2, I recompiled Need for Speed III: Hot Pursuit into a native PSP game (16:9, PSP resolution, no CD loading, USA + Europe)

**Images** (build/shots/reddit, in this order):
1. 1-start-go.png
2. 2-motel-strip.png
3. 3-desert-town.png
4. 4-canyon.png
5. 5-car-select.png
6. 6-europe-race.png

**Body:**

Some of you saw the Gran Turismo 2 port a while ago. This one is Need for Speed III: Hot Pursuit, the PS1 version,
running on the PSP as a normal homebrew program. Like GT2, I built it together with AI. There's no emulator involved.
The PS1 code gets translated to C and compiled for the PSP, and the PS1 hardware (graphics chip, geometry math, sound,
CD drive, memory card) is rebuilt on top of what the PSP has.

Compared to playing it in POPS:

- It renders at 480x272 instead of stretching a 320x240 picture
- 16:9 shows more of the road at the sides. The game's own culling is widened so scenery doesn't pop in at the edges,
  and the HUD moves out to the screen edges
- Optional texture smoothing on the 3D scene (menus and text stay sharp)
- There's no CD drive to wait for, so loading is quick and quiet
- Saves go to regular PSP save data
- L + R + SELECT opens a settings menu: 16:9 / 4:3, texture filter, FPS counter, shoulder button layout, and a
  "Media Engine" switch

It works with the USA disc (SLUS-00620) and the European one (SLES-01154, all six languages). Each gets its own PSP
folder and its own saves. The European version runs at 50 Hz like a PAL PlayStation, so lap times and game speed match
a PAL console.

I don't share any game files. You run a converter on your PC (Windows, macOS or Linux; double-click and it opens in
your browser), pick your own .cue/.bin, and it builds the PSP folder from your disc. If your PSP is plugged in over USB
it installs directly, and updates only copy what changed. The converter recognises the disc by its game code, so any
clean dump of those two versions should work. You need custom firmware.

Frame rate

The game caps itself at 60. On the main CPU alone, races sit around 43 fps when you actually drive, more on open
stretches. With the Media Engine switch on, the PSP's second CPU does the graphics work and the average goes up to
about 50, with 60 in lighter parts. Busy sections with lots of scenery still drop to around 30. The PSP has no geometry
coprocessor, so all of the PS1's 3D math runs in software, and every PS1 polygon becomes its own draw call on the PSP.
Most of the frame time goes there, and that's what we're working on next.

Media Engine mode is off by default for now because it's the newer part, and I'd like more people to try it before I
make it the default. Turn it on in the settings menu and restart the game.

Known issues:

- The menus still glitch with the Media Engine on, mostly in the European version (the language screen leaves old
  highlight streaks behind, for example). Races are fine, and with the Media Engine off the menus are clean
- Heavy scenes drop to ~30 fps
- I've only tested on a PSP-3000. If you have a 1000 or 2000, I'd like to hear whether it runs

Download and instructions: https://github.com/gutster95/nfs3-psp-recomp

Disclaimer: this port was made with heavy AI assistance. Without it, neither the recompiler nor the performance work
would exist.

---

Before posting:
- Push the current master first (the converter, the Europe support and the settings menu are only local so far).
- There is no GitHub release yet: either make one and link `releases/latest`, or keep the repository link (the
  converter runs straight from the downloaded repository).
- Test the "Media Engine" menu switch with real buttons once before posting; scripted input does not reach the menu.
- The numbers: main CPU ~43 / ME ~50 fps are from the user's own race (2026-11-29); the scripted test gives ~52 / ~58.
