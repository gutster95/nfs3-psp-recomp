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
