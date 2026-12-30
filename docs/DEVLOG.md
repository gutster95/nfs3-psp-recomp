# Devlog

## 2026-11-27 - Start
- Discs: USA SLUS-00620 (bin sha1 a4c5e5a5...), Europe SLES-01154 (bin sha1 1a6811b3...). 781 files each; only
  the EXE name and LICENSEx.DAT differ in the file list. EXEs have the same size (0x117000), entry US 0x800C6CA8,
  EU 0x800C6D58; EU code differs from 0x800472DC on (shifted).
- Online search: no PS1 widescreen / 60 fps cheat codes found for NFS3 (PC has VEG's Modern Patch; nfs-recompiled
  and NFS3VITA are recomps of the **PC** version - useful for understanding game logic, not PS1 addresses).
  -> 16:9 view window and frame interval must be found in the code ourselves.
- Found the overlay scheme: "front.bin" (string 0x8004822C) loaded by 0x8008B278 to 0x80010008; EXE window
  0x80010008-0x800472D8 is all zero. "%sDCT.BIN" loaded to 0x80112BF8 right after it.
- Source file names left in the EXE: game/common/colrdr.cpp, game/psx/stmrdpsx.cpp (C++), PsyQ bios.c 1.86
  (1997/03/28), intr.c 1.76, sys.c 1.129, Control TAP driver 3.0.
- BIOS stubs: files (B0:32-46), events, pad (B0:12-16), card (A0:AB/AC, B0:4A-50), interrupts, setjmp A0:13 only.
- Tooling copied from the GT2 port, profile `us`: 2848 functions (resident 2388, ovl0 459, boot 1),
  187817 instructions, 171 dynamic calls, 112 dynamic jumps, 0 branches in delay slots.

## 2026-11-27 - First boot (PPSSPP, me_gpu=0)
- Recompiler: branch targets on delay slots (hand-written libc loops, 4 sites): label + the slot as a normal
  instruction, skipped on the fall-through path; regflow gets a node for it.
- Runtime fixes for NFS3 (all generic PS1 behaviour GT2 never used):
  - BIOS A0 libc functions (atoi, strcat, strcmp, strcpy, strncpy, strlen, strchr, strstr, toupper/lower,
    memcpy, memset, memchr, rand/srand, InitHeap, _96_init), B0:38 logged.
  - Events: mode 0x2000 sets "ready"; WaitEvent (B0:0A, polls interrupts until ready) and TestEvent (B0:0B)
    - libspu SpuWrite waits for its DMA completion event.
  - Timer interrupts (io_timers_tick: "IRQ at target" timers 0-2 from the real clock) and the BIOS root counter
    handlers (DeliverEvent(0xF2000000+n, EvSpINT), ack per ChangeClearRCnt). NFS3 counts game ticks in an RCnt2
    callback (0x800E6B14, timer 2 at sysclk/8, target 33075 = 128 Hz).
  - DICR sub-word writes: libapi sets the channel enables with `sb` to 0x1F8010F6; the byte was stored as the whole
    word and cleared all enables -> libspu's DMA4 transfer callback never came (SPU transfer queue 0x8012CE64 hung).
  - BIOS memory card file system (cardfs.c: open/lseek/read/write/close/format/firstfile/nextfile/rename/erase on
    the card image). Save name "BASLUS-00620".
  - CD: the sector buffer stays loadable after a FIFO reset until the next sector (movie streaming reads the header,
    resets the FIFO, reads the sector again) - found with a CD event ring (cd ev C/I/A/R/D).
- State: FRONT.BIN loads (vblank 14), card check, intro movies play (MDEC ~1700 macroblocks/s, XA 150 sectors/s).

## 2026-11-27 - Front end and first race (PPSSPP), intro movie on the PSP
- 24-bit display conversion enabled for every game (was GT2 Arcade only): the intro movies (Dolby logo) show
  correctly on the real PSP (PSPLink screenshots).
- PSP crash (address error, sh to PS1 address 1) traced through exprint -> mem_slow_w16 -> f_800d0f1c (libgte
  VectorNormalS-type, hand-written): it calls 0x800d0f8c, which returns its results in t0-t2, and expects a1 to
  survive the call. The GT2 register flow assumed the C ABI (calls kill all caller-saved registers, results only
  in v0/v1) -> a1 was never written back, t0-t2 not reloaded. regflow.py now uses exact semantics: CLOB = every
  register a function or its callees may write (solved first), a call kills only its callee's CLOB (minus
  callee-saved), callers reload exactly that. Costs some extra reloads after calls (to be trimmed with liveness).
- Stack switches: libapi SetSp (0x800c6e04, `move v0, sp; jr ra; move sp, a0`) runs GTE code on a scratchpad
  stack (0x1F8003FC). Callers of such functions (recomp.py SP_SWITCH_SYMS) reload r29 after the call;
  rt_check_sp accepts scratchpad stacks.
- PPSSPP (me_gpu=0, START every 300 vblanks): intro movies -> front end (Track Hometown, Corvette, Opponents,
  Race screens) -> **race on Hometown with HUD**, pause menu. ~40k primitives/s in the race.
- Known: road texture shows as a blue/purple checkerboard; the PSP stopped answering PSPLink after the address
  error (needs a power cycle).

## 2026-11-27 - Reference runs (PCSX-Redux) - the "road checkerboard" is real
- build/ref/*.lua (not committed: build/ is ignored; templates in docs below): same input as the port's
  build/input-skip.txt (START 8 vsyncs every 300 from 600), screenshots (takeScreenShot) and VRAM dumps
  (PCSX.GPU.getVRAM(): 1024x512x16 in the first 1 MB of a 2 MB slice). scripts/dev/redux-raw2png.py converts.
- Reference timeline (USA): front end like the port; the original's race loading screens (car, track) take until
  vsync ~4100 (port: ~3000 - the port loads faster), then an intro fly-over, then the countdown on the grid.
- Suspected bug: blue/lavender checkerboard road in the port. Chased through VRAM compare (texture pages and CLUTs
  identical to the original), a texture/CLUT cache check, GE sync experiments, scripts/dev/geseq.py (draw order
  with E1/E2/E6 state of a geframe.bin). Result: the road quads at the start sample the start-zone checkerboard
  texture (page 704,0, u 0x40-0x5F) - the original shows the same checkerboard on the grid (countdown frames). Not a
  bug; the "correct" software-path screenshots were taken during the intro fly-over. Lesson: compare frames of the
  same game moment (lap clock / camera), not the same vsync.
- Kept: settings.txt sw8=1/2/3 (8-bit textured polygons, all/gouraud/flat, through the software rasterizer).

## 2026-11-28 - GT2 leftovers removed, own EBOOT
- Everything inherited from the GT2 port that only made sense there is gone: the start-menu launcher (Simulation /
  Arcade PRXs), the Arcade pack (GT2A.PAK), GT2's game patches (16:9 view windows, near-plane clipper
  widescreen.c, 60 fps frame stepping, car/track LOD, mirror/smoke switch), the race HUD squeeze / deferred HUD of
  the 16:9 mode (it keyed on GT2's ordering table layout and could misfire in NFS3's front end, which also runs as
  overlay 0), the race button remap and d-pad shifting (they were on by default and keyed on GT2's race HUD), the
  memory card fast path (GT2's card task), the kanji ROM loader (Japanese GT2), the GT2 profile derivation
  (derive.py, sigmap.py), freeze-hunt and Media Engine probe programs, the GT2 save tool.
- Renamed: runtime header nfs3rt.h, macros NFS3_*, CMake target / PRX nfs3psp, pack magic NFS3PAK1 (existing packs
  patched in place: 8 header bytes), work dirs /root/nfs3build, /root/nfs3pgo.
- 16:9 (settings.txt widescreen=1) now only stretches the picture and is off by default: NFS3 has no view window
  patch yet.
- EBOOT: title "Need for Speed III: Hot Pursuit", own XMB icon/background and save icon (scripts/make_eboot_images.py,
  own artwork, no game assets; Images/icon.png / background.* of the user are used when present).
- Settings menu (L+R+SELECT): FPS/CPU counter and L/R mapping only.
- PPSSPP, PSPLink shell and PCSX-Redux copied into tools/ (ignored): the project no longer reaches into ../GT2 Port.
- docs/ARCHITECTURE.md rewritten as a self-contained description.
- PPSSPP check with build/input-skip.txt: front end -> race as before (~85k primitives per 120 vblanks).

## 2026-11-28 - Performance groundwork
- libetc VSync found at 0x800CC300 (its "VSync: timeout" message at 0x80048DE8, v_wait 0x800CC448); profile hooks
  feed the frame work statistics. NFS3 never waits in VSync: ~14000 VSync(-1) calls/s come from libgpu's
  timeout helpers 0x800D07EC/0x800D0820 (DrawSync-style busy waits).
- Memory profile (data/memprof/us, PPSSPP run front end -> race, NFS3_MEMPROF build): 1202 functions only touch
  RAM/scratchpad and get unchecked accessors, 65 touch I/O, 5 read low RAM (null pointers) and stay checked.
  EBOOT 4.8 -> 3.7 MB. PPSSPP: front end and race as before.
- PPSSPP race: ~40k primitives/s, all on the GE (software-rasterized primitives only around the race start).

## 2026-11-28 - First PSP measurements; texture windows on the GE
- Real PSP (PSPLink, build/input-race.txt: front end -> Hometown, X held = driving, triangle = camera): the race
  mostly runs at 36-60 fps (frames presented per second, now in the log as "pacing: fps"), but drops to **3 fps**
  in scenes like the rock wall: the ME's GPU walk took 150 ms per frame.
- Cause: primitives with a texture window (GP0(E2), NFS3 tiles terrain/rock textures with it) went to the
  software rasterizer, and before each one the whole 1 MB VRAM was copied back from eDRAM (ge_pull 1024x512),
  ~1000-4000 times per 2 s.
- Step 1: pull only the stale 64x32 blocks of texture page, CLUT and drawing area, one GE sync for all (pull_rects):
  3 -> 12-13 fps.
- Step 2: texture windows on the GE. For a window mask that covers the high bits contiguously (M = 256 - W) the
  PS1 formula is "the W x H tile at the window offset, repeated": the GE samples a W x H texture whose base is that
  tile inside the cached page (buffer width 256) with GU_REPEAT. Other masks stay in software.
- libetc VSync's statistics hooks; triangle in races changes the camera (useful for tests).
- NFS3 has real replays (post-race menu "replay" / "save replay" to the memory card, race parameter REPLAY): the
  way to get identical benchmark runs. DEMO1-3AV.XA are attract-mode movies, not engine demos.
- First GE texture-window build froze the PSP (screen frozen, PSPLink dead) ~15 s into driving. With tiles below
  16 texels (lw/lh < 4) kept in software and a settings switch tw_ge=0 for bisecting: 180-s run without a hang,
  every texture window on the GE (up to 21000 per 2 s), no software primitives left. ME walk 12 -> 2.6 ms.
  **Race 32-60 fps, average 47** (was 3 fps in the rock wall scenes).
- 16:9 option (settings.txt widescreen=1): projected x squeezed to 3/4 in the GTE (RTPS/RTPT), presented at 480
  pixels. Not tested on the PSP yet.

## 2026-11-28 - Music: SPU IRQ; input recording
- Music repeated one note while sound effects worked. NFS3 streams .MUS music into a ring buffer in SPU RAM and
  refills it from the SPU interrupt (I_MASK 0x24D has bit 9; SpuSetIRQ address moves through the ring in 0x400-byte
  steps). The runtime had no SPU IRQ. Now: SPUCNT bit 15 + 6 and address 0x1DA4 * 8; fires when a voice decodes
  the block holding the address or a transfer writes it, SPUSTAT bit 6 until the game clears SPUCNT bit 6; the mixer
  thread sets a flag, the game thread raises IRQ 9 in rt_poll. PPSSPP: ~12 IRQs/s in races, the ring advances.
- Input recording for repeatable runs: settings.txt record=1 writes rec.txt (pad state changes keyed by the
  game's pad read index), play=1 replays it instead of the PSP controls. PPSSPP: record vs replay timelines match.

## 2026-11-28 - Game speed: no more dropped timer ticks
- The game felt slow: the race clock advanced 16.95 s in 20.18 s of real time (84%). NFS3 advances its clock and
  simulation by one tick per timer 2 interrupt (128 Hz, RCnt2 event callback). io_timers_tick raised at most one
  interrupt per poll and dropped every period that fell due during a poll gap (the game waits for the Media
  Engine) or while the previous interrupt was pending. Now due periods are counted and raised one by one after
  the BIOS acknowledged the previous one (cap 64). Race clock 20.00 s in 20.18 +- 0.13 s; 247-264 timer 2
  interrupts per 2 s; race 31-55 fps (avg ~42).
- The input recording made before this fix was taken at 84% game speed and no longer replays the same race.
- No published PS1 frame rate figure found for NFS3; 30 fps is the target, timing now follows real time.

## 2026-11-28 - GPU path back on the main CPU
- Input replays are not deterministic for NFS3: the simulation steps by real-time timer ticks, so small frame
  timing differences change the car's path within seconds. Replays (rec.txt) are used to get into the race the
  same way; race performance is compared as average / minimum fps over ~40 two-second windows.
- ME profile (NFS3_ME_PROF, profile.txt next to the EBOOT starts the sampler): the ME was 58% idle while the game
  spun in DrawSync - NFS3 waits right after each DrawOTag, so CPU and ME never overlap and the hand-over only adds
  latency (9 ms post -> done for ~4 ms of ME work). A/B over the same replay: ME 38.4 avg / 29 min fps, main CPU
  45.3 / 32. me_gpu now defaults to 0.
- Main CPU profile in the race (TRACE build): game code ~49%, GPU path ~40% (OT walk/lists 8, texture setup 8,
  emit 6, decode 6, touch 4), IRQ/poll 9%, GTE 5%. Hottest game function 0x800AFB5C (645 instructions, polygon
  renderer) with ~21% of the game code samples, then 0x800B16D4, 0x800AA6C0, 0x800AFAE0, 0x800DFF50.

## 2026-11-28 - Benchmark script, hot functions, PSPLink stability
- Benchmark: build/input-race.txt (START through the front end, X held from vblank 4400, triangle camera switches)
  gives nearly identical runs; race average / min fps over ~40 windows: -Os 52.5 / 32, -O2 51.0 / 30 (no gain,
  -Os stays), TRACE build 51.4 / 30.
- data/hot_functions.txt (make_linkfile.py -> runtime/ld/linkfile.prx): the GT2 game functions in it were replaced
  by the 60 most sampled NFS3 race functions (89% of the game code samples). Not measured yet on the PSP.
- PSPLink connection deaths: the shell and the log over USB died mid-run while the game kept running (user saw it
  running). The PSP does not time-slice equal priorities; the game thread (0x20) starved PSPLink. A 200 us sleep
  per vblank did not help; under PSPLink (started from host0:) the game thread now drops to priority 0x30. Not
  verified yet. pakpath.txt makes PSPLink runs read NFS3.PAK from the memory stick (ms0:/PSP/GAME/NFS3PSP).
- Hang watchdog (watchdog.c): priority 0x08, writes ms0:/PSP/GAME/NFS3PSP/hang.txt when the game thread stops
  polling for 3 s.

## 2026-11-28 - PSP resolution (hi-res) on by default
- settings.txt shot_at=<vblank> / shot_every=<n>: screenshots of the PSP display buffer (shotN.bmp) - presentation
  checks in PPSSPP without a PSP.
- hires=1 (frames drawn a second time, mapped to PSP pixels, 363x272 for 4:3) checked in PPSSPP across intro,
  front end and race: correct, except stale pictures in the side bands - they were only cleared in widescreen
  mode; now always when the picture does not cover all 480 columns. hires is the default now. On the real PSP not
  verified yet (GT2 had problems only with the perspective-correct pgxp pass, which stays off).

## 2026-11-28 - 16:9 with the PSP resolution
- widescreen=1 + hires (PPSSPP): the GTE squeezes projected x to 3/4 and the hi-res pass maps 3D primitives over
  all 480 columns, so the game draws a true 16:9 view (no stretched 3D). NFS3 picks track sections by distance,
  not by the 4:3 view cone: no missing geometry at the sides seen. The horizon renderer 0x800B97F8 caps H at 700
  for the sky; the view setup 0x800C4D68 takes H from 0x80125BF4.
- 2D primitives (hud_map): mapped into the centre 4:3 area (HUD looks as in 4:3, centred); larger ones (over 30% of
  width or height: sky pieces, overlays) stay stretched; screens without 3D (menus, loading) are 4:3 as a whole;
  movies (24-bit display) 4:3. The drawing area moves with the element (the minimap draws inside its own).
  Anchoring HUD elements to the screen edges (GT2 style, with groups) tore NFS3's lap time from its icon.
- Known: primitives whose vertices the game moves after the GTE (a billboard corner, skid marks) count as 2D and
  are squeezed; "one GTE vertex is enough" fixed those but hit HUD elements by coordinate coincidence. Not on the
  PSP yet; widescreen stays off by default.

## 2026-11-28 - PSP check: hi-res flickers, PSPLink stays up
- With the game thread at priority 0x30 under PSPLink the connection stayed up for whole runs (pack over USB).
- hi-res on the real PSP: the race flickers with half-drawn pictures (screenshots: HUD pieces missing, lower half
  empty). NFS3 draws a picture in several lists and reads displayed frames back; in hi-res those draws land in the
  PSP buffer on screen. hires is off again; the default presentation is now 1x scaled to the full height
  (sharp=0, 363x272). hires=1 / widescreen=1 stay for experiments.
- Hot function list A/B (gas script, PSPLink): NFS3 list 46.6 avg / 31 min, old list 47.0 / 26 - no measurable
  effect. Both runs ~5 fps below the 52.5 run before the PSPLink priority change; PSPLink now takes CPU time for
  the log whenever it wants (does not apply when started from the memory stick).
- The NFS3PSP folder was gone from the memory stick (ms0:) again; PSPLink runs read the pack over USB.

## 2026-11-28 - Hi-res on the PSP: flicker, speed, triple buffering
- Flicker in hi-res: 95% of the primitives went into the PSP buffer on screen. NFS3 switches the display to the
  finished picture (GP1(05)) and right away draws the next one into the old buffer; the runtime presented a
  vblank later. Now a display switch presents at once (hi-res), and bind() waits for the PSP vblank before
  drawing into the old buffer: no primitive into the buffer on screen, clean screenshots - but 30 fps locked.
- Triple buffering: frames own a PSP buffer (Frame.buf, 0-2); a 3D picture whose buffer is still on screen (or
  pending) moves to the third buffer instead of waiting. 3D detection (GTE vertex marks) now also in 4:3 hi-res
  (it only ran with widescreen, so the move never happened).
- 4:3 picture 362 columns (59-421): whole-pixel edges; at 363 both edges sat at x.5 and flickered.
- Game speed: in races the game polls only ~85 times a second (GPU path on the main CPU, no polls inside); one
  timer tick per poll ran the 128 Hz clock at ~60% (the user noticed). All due ticks are now delivered per poll
  (up to 32): race clock 20.23 s in 20.17 s, 255-258 ticks per 2 s, none dropped. The fps numbers measured
  since me_gpu=0 were too high (the slowed game simulated less per frame).
- 1x frame pass in hi-res: NFS3 reads a whole displayed frame now and then (pause screen background); the 1x pass
  stayed on for good after the first read, now it turns off 4 s after the last read.
- The "gpu: vblank" statistics counted the extra hi-res presents (looked like 120 Hz vblanks); fixed.
- PSPLink: psp-run.sh ends the game after each run (left running, the USB link died later and the next run had no
  PSPLink). usbhostfs_pc output goes to build/usbhostfs.log.
- Race fps (gas script, correct game speed): 1x 40-59 (avg ~50); hi-res 28-54 (avg ~38).
- Cheap 3D picture detection for triple buffering: GTE projections per picture (a counter in RTPS/RTPT) instead of
  marking every GTE vertex in a hash (that is only needed for the 16:9 3D/2D mapping): race 38 -> 44 fps average in
  4:3 hi-res. The same count decides "2D screen" in 16:9 (the per-primitive count took a race picture for a 2D
  screen now and then: black corners in the sky).
- PSPLink: psp-run.sh now sets autoexit=<seconds + 5> for the run; the game quits itself back to PSPLink (a PSPLink
  reset of the running game froze the PSP).
- PSP results (gas script, correct game speed): 1x ~50 avg; hi-res 4:3 (now default) 32-60, avg ~44; hi-res 16:9
  27-43, avg ~32 (the per-vertex marks cost ~25%); one 16:9 screenshot of 16 still showed a black left band.
- Pause screen flickered in hi-res between the real picture and an old one: NFS3 reads the displayed frame back
  as the pause background, and its 1x copy in PS1 VRAM was stale. Before a read turns the 1x pass on, the GE
  scales the hi-res picture back into the frame (frame_to_1x): pause screen stable (16 screenshots).
- HOME -> quit left the PSP at "please wait": quit_game ran on the callback thread while the game thread kept
  running. The callback now only requests the quit; the game thread quits at its next poll (as autoexit, which
  works), the callback quits itself after 2 s as a fallback. Not verified yet.
- 16:9 pictures in 4:3 with black bands now and then: every present marked the other frame "new picture starts",
  also while a slow picture was still being drawn into it - misread as a 2D screen mid-way and moved to the third
  buffer half-drawn. Marked only when a new picture is shown. Not verified yet (PSPLink died: the pack reads over
  USB during loads seem to kill the USB link - pack back onto the memory stick).
- Pause screen / road textures, corrected picture: NFS3 does not read the frame back for the pause screen, it copies
  it within VRAM (op 0x80). Scaling the hi-res picture back into the PS1 frame (GE or CPU) broke the road textures
  for the rest of the race (cause not found; the road's page 640,256 and CLUT 704,301 lie outside the frames).
  The fix that made the pause screen stable was the "new picture only when a new picture is shown" change. The
  scaled picture now only serves VRAM -> CPU readbacks (gpu_read; none seen in NFS3 so far), VRAM is not written.
- PSPLink/USB: the link died with heavy USB traffic (pack reads, screenshots) - the user swapped the USB cable.
  logdir.txt next to the PRX (ms0:/PSP/GAME/NFS3PSP/) puts the log and screenshots on the memory stick; the log is
  copied to host0: when the game quits; screenshots via `pspsh -e "cp ms0:/... host0:/..."`. NFS3.PAK is on the
  memory stick again (pakpath.txt). HOME -> quit works from the XMB (user).
- Texture memo (setup_texture) was off in hi-res and for texture windows: on now, the window is part of the key:
  race ~40 -> ~42 fps average (hi-res 4:3, gas script).
- Profile-guided build (scripts/dev/pgo.sh, profile run with build/input-race.txt, autoexit writes the counters to
  host0:/pgo): race 37-61, average ~46 (+10%). The EBOOT on the memory stick is this PGO build.
- Where the race frame goes (bench_stage=N in settings.txt cuts the primitive path, PSP, gas script, non-PGO):
  decode only (stage 2/3) ~64 fps (the game alone would run at its 60 fps cap), texture setup without GE commands
  (9) ~62, + texture GE commands (10) ~57, + bind/scissor/touch (16) ~51, + vertex mapping (17) ~49, + draw
  commands (18) ~45, full ~42-44. GE sync waits only ~5 ms per 2 s: the CPU side is the limit, not the GE.
- Texture memo hits only ~25% in races (NFS3 sorts by depth, textures alternate). The texture GE commands are raw
  cmd() writes now (CLUT load, mode only on format changes, image + flush) instead of pspgu calls: ~44 -> ~47.
  Skipping the texture cache flush gave ~49 but showed other textures' texels (HUD icons) - the GE needs it.
- No effect: vertex arena in RAM instead of eDRAM, sceGuDrawArray every 8/32/128 draws, runtime -O3 (slower).
- PGO: log.c's counters (written by two threads) were inconsistent and failed the build silently - the benchmark
  then ran the old non-PGO EBOOT. pgo.sh uses -fprofile-correction now. New PGO build: race 42-56, average ~51
  (gas script; was ~46 / min 37 before the texture command change).
- 16:9 HUD detection by ordering table: NFS3 draws each race picture with two DrawOTags - the 3D scene (~460
  packets, two alternating OTs) and the HUD from a fixed OT at 0x80129D20 (~100 packets, own clip area for the
  minimap; settings walklog=<vblank> showed it). Profile field hud_ot -> game.h NFS3_HUD_OT; gpu_walk flags the HUD
  list, and in 16:9 every primitive outside it is 3D. The per-vertex GTE marks (hash) are only used by the pgxp
  pass now. 16:9 race 32 -> ~46 fps (4:3 ~47.5, non-PGO); the billboard and the dotted skid lines are right now.
- Settings menu (L+R+SELECT): "Picture 4:3 / 16:9" switches live (frames set up again).
- User test (16:9, own driving): polygons flashing in at the 16:9 edges (the game still culls by its 4:3 view)
  and thin black lines on the road. Zoomed: a 1-pixel horizontal dashed gap between two rows of road polygons -
  T-junction seams that close at 320x240 open at the PSP resolution. Opaque 3D polygons in the hi-res pass now
  grow ~0.4 PSP pixels away from their centre (settings crack_fix=0 turns it off).
- settings shot_max=<n> (default 16) for long screenshot series.

## 2026-11-29 - 16:9 culling, road lines
- Polygons flashing in at the 16:9 edges: the track/scenery renderer 0x800AFB5C culls per polygon in camera space
  - after each RTPS it reads MAC1 (x) and MAC3 (z) and counts x < z and -x < z (a 90-degree cone). The GTE squeeze
  for 16:9 changes only the projected x, so polygons in the extra side areas were dropped. Profile overrides make
  the 8 comparisons x * 3/4 < z with widescreen (build/findcull.py found no other MAC1-vs-MAC3 comparisons).
  PPSSPP: a missing wedge of road at the left edge is filled now. Cars/objects use other code (still to check).
- Dotted / dashed lines on the road in hi-res: not seams (growing opaque polygons by 0.4-0.8 px changed nothing,
  measured with build/holes.py) but texture sampling: the GE samples the texels at the maximum u / v that the PS1
  never draws (right/bottom edges excluded) - the neighbouring texture's border. Hi-res polygons use float UVs
  (FVtx) moved half a texel towards the polygon's UV centre. The grow code was removed.
- Texture filtering (settings filter=1, default; menu "Texture filter smooth/sharp"): bilinear for opaque textured
  primitives of 3D pictures in the hi-res pass - not the race HUD's list, not 2D screens, not semi-transparent
  primitives (exact STP alpha), not CLUTs with transparent entries (black fringes), not slivers under 3 PSP pixels
  (far road rows mixed in the next texture row). UV inset 1.5 texels when filtered (filter_inset=<tenths>).
  PPSSPP still shows some half-dark dots along road polygon edges with filtering (exactly half the brightness;
  not changed by the inset) - to check on the real PSP.
- Media Engine in parallel: DMA2 lists are copied at DMA time into compact snapshots (me_post_walk_snap: packets in
  list order, ring of 2 x 1 MB, at most 3 lists in flight) and complete for the game at once; the ME draws them
  while the game builds the next picture. ME now also with hi-res (frame_to_1x skipped on the ME). PSP: 300-s run
  without a hang, rapid screenshots clean. me_gpu=1 is the default again. PGO build, gas script, race:
  4:3 hi-res 53-65, avg ~62 (was ~53); 16:9 46-64, avg ~59 (was ~50). The game's own cap is ~60-64.
- Known: the fps digits are not drawn into hi-res pictures with the ME.
- User play test of the ME build: "worst build so far" - glitches, unsynchronised timing, flickering menus, uneven
  frame rate (log: 38-64 fps in races). The gas-script benchmark did not show it. me_gpu is off by default again;
  the asynchronous snapshots stay as an option (me_gpu=1) until the menu flicker and the timing are understood.

## 2026-11-29 - Real play is heavier; textured draw path
- Real play profile (TRACE build, profile.txt on the memory stick, user driving, 16:9): race ~35 fps avg (min 21).
  game code 36%, GE draw emit 24%, prim decode 8.5%, IRQ/poll 8.3%, texture setup 7.8%, lists 5%, GTE 4.7%; no GE
  or scanout waits. The gas script is too light (straight driving).
- Gas script, 16:9, bench stages: full ~37, untextured (19) ~55, texture set up but drawn untextured (20) ~47,
  textured without UV inset / filter decisions (21) ~44. No GE sync waits in any case.
- Swizzled texture pages (swizzle=1, default; CPU reorders each page after its GE copy, window tile offsets in
  blocks): ~37 -> ~40. CLUT loads: ~9000 8-bit / 35000 4-bit per 2 s - not the bus problem.
- The UV inset and filter size test read the vertices back from the vertex arena in uncached eDRAM. One pass in
  local variables, each vertex written once: ~40 -> ~43.

## 2026-11-29 - Media Engine: tearing found and fixed
- Phone videos of the ME build showed torn pictures (horizontal bands, half-drawn ground). Burst screenshots
  (burst_at / burst_at2: 16 consecutive vblanks copied to RAM, then written) looked clean - they copy the buffer
  after it is drawn, so tearing needs a camera.
- Causes, all in the hi-res present path with the GPU on the ME:
  1. The ME called sceDisplaySetFrameBuf itself after its own GE wait. Now the picture's list goes to the main
     CPU's service thread with the buffer to show (ge_kick), which draws the fps digits and swaps when the GE is done.
  2. ge_kick dropped a finished list's pending swap (g_inflight cleared without apply_swap): the bookkeeping kept the
     first shown buffer "on screen" forever and the ME drew into the real one. Now the swap is recorded first.
  3. Two swaps in one vblank interval left the buffer before the previous one on screen. The service thread now
     swaps at most once per vblank, and each buffer remembers the vcount it was replaced at (still_scanned).
  4. g_gte_nproj was defined in ge.c (ME data block) but counted by the main CPU: the ME's cache write-backs
     reset it, so every race picture counted as a 2D screen (no third buffer, no filtering). It now lives in gte.c.
- Menu settings in the ME data block (widescreen, filter, fps) are set through the ME (me_set_setting / CMD_SET).
- me_ahead (default 2): display lists the game may run ahead of the ME. me pacing statistics: vblanks between
  swaps and present->swap latency. Gas script, ME, 16:9 (non-PGO): ~59 fps, 1 vblank between swaps.

## 2026-11-29 - Real play with the ME; ME profile
- User race with ME (PGO): 50.4 fps avg (no ME 42.8); 43% of windows at 55-60, dips to ~30 where scenes have ~1300
  prims per picture (vs ~700). Throughput ~45k prims/s in both cases; the game waits on the ME (back-pressure).
- ME phase profile (gas script, -DNFS3_ME_PROF): draw emit 33-41%, tex setup 12-14%, prim decode 11-13%, idle 26-35%.
- me_cached=1 (opt-in, untested on hardware): the ME writes display lists and vertices through its cache and writes
  them back per list (vflush_me / me_list_end) instead of uncached stores.
- data/bench/rec-user-race.txt: the user's input recording (menus + a real race) as the new benchmark.

## 2026-12-02 - Europe (SLES-01154)
- `python -m nfs3psp derive` (derive.py + sigmap.py from the GT2 port): every code address of the US profile is
  found in the EU code by masked instruction signatures; hook / override sites need the identical instruction and
  the same masked code around them. 0 problems: entry 0x800C6D58, resident text 0x800496D8-0x800F3FC8, setjmp stub
  0x800CCD04, overlay loader 0x8008B27C, overlay window unchanged (FRONT.BIN differs but holds no profile
  addresses), VSync hooks 0x800CC3B0 / 0x800CC4E0, the 8 16:9 culling compares 0x800AFD10-0x800AFE68 (+0x38),
  HUD OT 0x80129DD0 (from the lui/addiu pairs that build it), EXE LBA 171. Profile `eu` = US with these, pal=True.
- --memprof-out maps the US memory profile (functions with identical masked bodies only: 1254 of 1271). That alone
  hung the EU build at boot: libgpu's queue function (EU 0x800D002C) polls GPUSTAT bit 26 on a path the US
  profile run never took (a libgpu flag set later on US), so it had unchecked accesses and read RAM. An own EU run
  (PPSSPP, NFS3_MEMPROF, gas script) is OR-ed with the mapped one: exactly this function differed. 1306 functions
  unchecked, 66 with I/O. (The same latent hazard exists for any profile: functions are flagged by what one run saw.)
- EU build: generated-eu/, build/nfs3-eu, build/NFS3-EU.PAK. PPSSPP: boot -> race. PSP (PSPLink, NFS3_SUB=eu
  scripts/psp-run.sh runs host0:/eu with its own pack over USB, gas script, 4:3/16:9 widescreen=1, me_gpu=0):
  race 51.2 fps average (min 32, max 64), 50 Hz vblanks (120 vblanks = 2.4 s), clean autoexit.
- scripts/dev/run-ppsspp.ps1 -Region eu.

## 2026-12-02 - Converter
- converter/ (from the GT2 port): local web app (Python standard library), convert.bat / .command / .sh. Up to two
  discs (USA and/or Europe), identified by code id -> extract -> recomp (profile + edition) -> pack -> pinned
  toolchain download (the GT2 port's release packages, SHA-256 checked; same toolchain) -> scripts/build_psp.py
  (Windows-native, no WSL) -> output/PSP/GAME/NFS3PSP and NFS3PSPEU (EBOOT.PBP + NFS3.PAK) -> optional install onto
  the memory stick (only changed files). Neutral XMB images converter/ICON0.PNG / PIC1.PNG
  (make_eboot_images.py --release); the user's own build/ICON0.PNG / PIC1.PNG win when present.
- third_party/me-custom-core (MIT) vendored from the GT2 port (identical to the sources the WSL build used).
- Headless test through the API (both ISOs): identified, converted in one run. The converter's PRXs on the PSP
  (gas script, 16:9, me_gpu=0, release -O2 without PGO): USA race 54.0 fps average (min 28), Europe 51.7 (min 33).

## 2026-12-02 - me_cached on hardware, replay benchmark, watchdog exit
- Watchdog: in autoexit runs a hang of 8 s without polls (e.g. the game thread spinning on the ME) writes
  HANG-EXIT to ms0:/nfs3hang.txt, stops the ME and quits back to PSPLink - unattended runs can't leave the PSP stuck.
- me_cached=1 on the PSP (ME, 16:9, non-PGO): no hang, no visible difference in the log. Gas script: both 59.5 fps
  (capped). User recording (play=1, rec.txt): the recording ends at pad read 2973 (vblank ~2983, ~50 s: menus + ~20 s
  of racing); after that the runs diverge (no input), so only the recorded part compares: per-2-s fps
  47 46 37 34 30 32 34 35 38 44 42 (cached 0) vs 47 38 37 34 30 32 34 36 39 49 54 (cached 1) - no measurable gain;
  the dips to ~30 are the ~45k prims/s ME throughput limit (85-95k prims per 2 s window). me_cached stays opt-in.
- The replay works (same scenes up to the end of the recording); a longer recording (a full race) would make it the
  realistic benchmark.
- Converter page restyled for NFS (asphalt black, amber/orange accents, red/blue police light bar).

## 2026-12-02 - Release PGO measured, ME switch in the menu, ME function profile, screenshots
- scripts/build_psp.py: --pgo-gen / --pgo-use. Sources, objects and include dirs are passed relative to the project
  (cwd = project), so GCC's per-function checksums (they include the source file name) match on every machine, and
  the profile sits next to each object (plain -fprofile-use: the Windows-hosted GCC builds broken names for
  -fprofile-use=<dir>, "dir\C:\...\x.gcda"). scripts/dev/pgo-release.sh us|eu: instrumented build in WSL (same GCC
  15.2), gas-script race on the PSP, profile -> data/pgo/<profile>. Checked: 0 checksum mismatches in ge.c and
  resident.c with the Windows compiler.
- Result (PSP, gas script, 16:9, me_gpu=0, back to back): release -O2 52.2 fps, release -O2 + PGO 47.5. PGO is not
  used by the converter and the profile is not committed (the earlier dev gain was -Os -> -O2 plus layout luck; the
  16 KB I-cache makes the build layout swing results by ~10%).
- In-game settings menu: "Media Engine (faster)" on/off, saved as me_gpu, takes effect at the next start (shows
  "(next start)"). Same release build, gas script: ME off 49.9, ME on 58.3 fps. Default stays off. Not tested with
  real buttons yet (scripted input does not reach the menu).
- ME function profile (-finstrument-functions on the GPU path, ME_PROF/ME_FPROF, gas script): idle 37.5%, draw 15%,
  submit 6.9%, setup_texture 4.5% (+ full 1.7, page_ver 1.3, clut_get 1.1, tex_page 1.0), exec 3.5%, cmd 3.2%.
  No single hot spot; a bigger gain needs batching primitives with equal state into one draw.
- Screenshots (build/shots/, not in git): US 16:9 with the user's recording, EU 16:9 gas script.
- Known (EU, 16:9): in a long pause the picture switches to 4:3 with black side bands now and then - the paused
  pictures have no GTE projections and count as 2D screens (WIDE_2D_SCREEN). The US pause stayed 16:9 in the same
  test. To investigate.

## 2026-12-02 - 16:9 HUD at the edges, pause screen
- User test: the race HUD stayed in the centre 4:3 area, the pause screen flickered, thin dark lines on the road.
- HUD (race HUD ordering table only): elements keep their 4:3 size and move out by zones - left part of the PS1
  picture (lap times) 60 PSP pixels left, right part (minimap, position) 60 right, the middle (speed, gear, pause
  menu, messages) stays. Primitives in a small drawing area of their own (minimap) take that area's zone; over 90%
  of the width (fades, pause darkening) stretched. No WIDE_2D_SCREEN special case any more.
- Pause flicker (PPSSPP, user recording + START): when pausing, NFS3 copies one frame into the other (op 0x80,
  320x240) and then only draws the pause panel. The port mirrored the PS1 VRAM copy, which held a stale 1x picture
  (the 1x pass is off), into the hi-res buffer, and the next picture of a frame counted the last race picture's GTE
  projections and moved to the third buffer (an older picture): the two buffers alternated. Now a frame-to-frame
  copy copies the PSP picture (GE copy between the display buffers) and resets both frames' projection marks;
  16:9 bands for pictures without projections are gone (they blacked out the sides of the paused picture).
  12 screenshots in the pause: identical, 16:9. Also covers the EU "pause flips to 4:3" report (not re-tested on EU).
- Road lines: not gaps (pictures pre-filled with magenta showed none) and not semi-transparent primitives; the
  same lines appear in the 1x rendering. Left as they are for now (user's decision). settings copylog=<vblank> logs
  VRAM copies and frame reads.
- PSP check (user): the speed's hundreds digit went left with the lap times (its centre lay left of the zone
  border). Zones now go by the element's edges: left if it ends before 34% of the width, right if it starts after
  70%. Speed digits together again (PPSSPP, 101-112 km/h).
- Screenshots on L+R+SELECT also with the Media Engine (the displayed buffer, no GE sync), written to logdir.txt's
  directory. PSPLink's `scrshot host0:/x.bmp` takes one from the PC without touching the game.
- Europe with the Media Engine (never tested before; the user's run froze when the race started): with the gas
  script one run hung in the intro movie (game stuck inside an interrupt handler: in_irq 1, i_stat 04d, DMA2 flag
  set, polls going on), the next run of the same build reached the race (52.7 fps). A build without the memory
  profile ran fine, but a memory-profile recording run with the ME found no function with I/O missing from the
  profile - not the cause. Intermittent; open.
- Git Bash converted NFS3_BUILD_DIR=/root/... into a Windows path for wsl: EU builds ran on /mnt/c and failed now
  and then ("game.h: No such file"). Use MSYS_NO_PATHCONV=1 for such wsl calls.
- Europe + ME, language screen (PSP only; PPSSPP and the PSP without the ME were clean): earlier highlighted rows
  kept their left half lit. No uploads, fills or copies on that screen, only primitives. With synchronous ME walks
  (me_async=0) it was clean: the asynchronous list snapshots are now used only while the race HUD's list was seen
  in the last 2 s (races); menus and movies walk synchronously. PSP: language screen clean (one transitional
  picture per change, as with synchronous walks), gas-script race 57.9 fps, intro without the hang. Cause inside
  the async path not found yet. settings copylog=<vblank> now also logs uploads and fills.
- Europe + ME language screen, continued (PSP, scripted up/down, screenshots): the game redraws the background each
  picture in four strips (8-bit pages 0x94-0x97; the first strip 253 wide covers the left half); after a selection
  change the first strip does not reach the screen for some pictures, with the ME only (the same run without the
  ME is clean). Ruled out: async lists, swizzle=0, texture slots (texfresh=1 copies pages on every use),
  uncached vertices, fps digits, draw_kick=1, buffer alternation (tbdiag: "pres:" per present, "prim:" per
  primitive). Open; next step: capture the GE list of a broken picture with and without the ME.

## 2026-12-03 - Media Engine on by default

- After the release the Media Engine GPU path (me_gpu) is the default again (me.c). settings.txt me_gpu=0 or the
  menu switch turn it off (next start). Players who already saved the menu keep their stored value. The Europe +
  ME menu glitch stays a known issue (README, Reddit draft).

## 2026-12-30 - GitHub issue #1 (PSP-1000): crash on save, US crash on race load

- Saving on a card without a save crashed (US and EU): BIOS A0:AC (_card_load) was missing. NFS3 calls it after
  _new_card before it creates the file and polls the SwCARD events. Now it delivers that event like _card_info
  (card.c). PPSSPP, me_gpu=0: "save settings" on an empty card -> "settings saved" on US and EU; US restarted with
  the save: loaded, race starts. Not tested on a real PSP.
- US, race load: "desiredInd:119 is BS" + B0:38 (range check in 8009e800), then a jump to cf4ff0f0 from the libetc
  interrupt dispatcher (800cc848): PS1 RAM incl. the handler table at 8010ce78 is corrupted. Open, not reproduced;
  the same track loads from the same reads in our runs. The reporter's PSP-1000 is the first run on the ME's
  "table 3" (all our logs: table 2), with menu glitches before the crash. Unproven suspect: the ME path. Next: a
  report with me_gpu=0 and a checksum of the disc image.

- Release 0.1.1: this fix, otherwise 0.1 (converter zip = git archive of the tag minus docs/release).
