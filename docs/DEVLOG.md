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
