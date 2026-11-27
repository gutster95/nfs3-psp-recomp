# Architecture

Inherited from the GT2 port (see its docs/ARCHITECTURE.md); NFS3-specific decisions below.

## Program model (profiles.py, program.py)
- The EXE (SLUS_006.20, 0x117000 bytes at 0x80010000, entry 0x800C6CA8) holds an **empty window**
  0x80010008-0x800472D8. FRONT.BIN (front end: code + data, no header) is loaded raw into it by 0x8008B278
  (no arguments, async EA file API 0x800D658C/0x800D7698). During races the window is heap.
- Modules: `resident` (text 0x800496D8-0x800F3F18: race code, EA libraries, PsyQ), `boot` (the stub
  `jr ra; li v0,0` at 0x80010000 that survives the overlay), `ovl0` (FRONT.BIN, code 0x80014B78-0x80042B10).
  This maps onto the GT2 runtime's module order (resident, boot, ovl0..) unchanged.
- The front loader is wrapped by the runtime (GT2_OVL_LOADER); it records overlay GT2_OVL_FIXED (0).
- setjmp only as the BIOS A0:13 stub (PsyQ intr.c, ResetCallback); no longjmp, no task switching: no resume points.
