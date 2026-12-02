"""Per-disc constants of Need for Speed III: Hot Pursuit (PS1): USA (SLUS-00620) and Europe (SLES-01154).

Memory map (docs/DEVLOG.md 2026-11-27): the EXE loads at 0x80010000; 0x80010008-0x800472D8 is zero in the EXE: the
window FRONT.BIN (front end code + data, the only overlay) is loaded into (loader ``ovl_loader``, no arguments). In
races the window is heap. The race code is resident. ``use(name)`` switches program.py and recomp.py to a disc.
"""

from __future__ import annotations

from dataclasses import dataclass, field, replace


@dataclass
class Profile:
    name: str                 # "us" / "eu"
    exe: str                  # main executable on the disc
    prefix: str               # symbol prefix of the generated code ("" / "a")
    boot_text: tuple[int, int]
    resident_text: tuple[int, int]
    overlay_entry_table: int
    setjmp: int
    longjmp: int
    ovl_loader: int           # overlay loader (wrapped by the runtime)
    ovl_jump: int | None      # load overlay a0 and longjmp to a1 (program.py _overlay_jump_targets); None: off
    extra_starts: dict[str, set[int]] = field(default_factory=dict)
    extra_resume: dict[str, set[int]] = field(default_factory=dict)   # resume points after jalr (found at run time)
    switch_starts: bool = False  # program.py: switch cases split off their jr become starts (off by default)
    resume_inside: dict[str, set[int]] = field(default_factory=dict)   # resume points inside loops (entry switch)
    resume_jalr: bool = False   # recomp.py: every jalr return address is an in-place resume point (task switches)
    resume_full_return: bool = False   # recomp.py: resume points return their callee-saved registers (task switches)
    hooks: dict[tuple[str, int], str] = field(default_factory=dict)       # recomp.py HOOKS: C code before an insn
    overrides: dict[tuple[str, int], str] = field(default_factory=dict)   # recomp.py OVERRIDE: C code replacing it
    text_exclude: dict[str, list[tuple[int, int]]] = field(default_factory=dict)   # data the text detection took
    # memory profiles (data/memprof/<name>/*.txt, from NFS3_MEMPROF runs, keyed by function address) apply to this
    # exact code: functions never seen touching I/O get unchecked memory accesses
    memprof: bool = False
    # PAL build: the game counts 20 ms per vblank (measured: the lap clock advances 6.0 s per 300 vblanks on the EU
    # disc, 5.0 s on the USA discs), so the runtime delivers 50 Hz vblanks (game.h NFS3_VBLANK_US)
    pal: bool = False

    # NFS3: the overlay file, its load address and the end of the overlay window (start of the resident data); the
    # loader takes no overlay number (the runtime records ovl_fixed); the program entry (CRT start in the EXE)
    ovl_file: str = "FRONT.BIN"
    ovl_base: int = 0x80010008
    ovl_hi: int = 0x800472D8
    ovl_fixed: int = 0
    entry: int = 0
    exe_lba: int = 0          # LBA of the EXE on the disc (main.c loads it from the data pack)
    # RAM address of the ordering table the race HUD is drawn from (its own DrawOTag after the 3D scene's): 16:9
    # keeps its primitives in 4:3 proportions (ge.c); 0 = unknown
    hud_ot: int = 0


US = Profile(
    name="us", exe="SLUS_006.20", prefix="",
    # boot: the 2-instruction stub `jr ra; li v0, 0` the EXE keeps at 0x80010000 (FRONT.BIN loads at 0x80010008)
    boot_text=(0x80010000, 0x80010008), resident_text=(0x800496D8, 0x800F3F18),
    overlay_entry_table=0, setjmp=0x800CCC54, longjmp=0xFFFFFFFC,   # setjmp: BIOS A0:13 stub (libapi intr.c only)
    ovl_loader=0x8008B278, ovl_jump=None, entry=0x800C6CA8, exe_lba=170,
    overrides={
        # 16:9 culling: the track/scenery polygon renderer 0x800AFB5C counts, per vertex after RTPS, x < z and -x < z
        # with x = MAC1, z = MAC3 (camera space) and drops polygons outside the 90-degree cone. The GTE squeezes only
        # the projected x for 16:9 (gte.c), so polygons beyond the old side edges were dropped: they flashed in at
        # the screen edges. With widescreen the cone is 4/3 wider: x * 3/4 < z. (build/findcull.py: the only
        # MAC1-vs-MAC3 comparisons in the code.)
        **{("resident", a): (f"c->r[{d}] = g_widescreen ? (uint32_t)((int64_t)(int32_t)c->r[{s}] * 3 < "
                             f"(int64_t)(int32_t)c->r[{t}] * 4) : (uint32_t)((int32_t)c->r[{s}] < (int32_t)c->r[{t}]);")
           for a, d, s, t in ((0x800AFCD8, 10, 8, 7), (0x800AFCE0, 5, 8, 7), (0x800AFD4C, 2, 15, 25),
                              (0x800AFD5C, 2, 2, 25), (0x800AFDDC, 2, 6, 17), (0x800AFDEC, 2, 2, 17),
                              (0x800AFE20, 2, 12, 24), (0x800AFE30, 2, 2, 24))},
    },
    hud_ot=0x80129D20,   # walklog: 2nd list of each race frame, ~100 packets, own clip area for the minimap
    memprof=True,   # data/memprof/us: PPSSPP run front end -> race (2026-11-28)
    hooks={
        # libetc VSync(mode) 0x800CC300 (found by its "VSync: timeout" message; v_wait 0x800CC448): frame work
        # statistics (gpuvbl.c). VSync(-1) returns the counter, VSync(1) the hblank count: no wait.
        ("resident", 0x800CC300): "rt_vsync_enter((int32_t)c->r[4] >= 0 && c->r[4] != 1);",
        ("resident", 0x800CC430): "rt_vsync_leave();",
    },
)


def _rekey(d: dict[tuple[str, int], str], amap: dict[int, int]) -> dict[tuple[str, int], str]:
    """Hook / override sites of a derived profile: the reference's C code at the mapped addresses (derive.py checked
    that the instruction is identical and the masked code around it the same, so the register numbers hold)."""
    return {(mod, amap[a]): code for (mod, a), code in d.items()}


# Europe (SLES-01154): derived from US by `python -m nfs3psp derive` (0 problems). PAL: the game counts 20 ms per
# vblank. Memory profile data/memprof/eu: the US profile mapped by derive (1254 of 1271 functions with identical
# bodies) plus an own EU run - the mapped one alone hung at boot: libgpu's queue function (EU 0x800D002C) polls
# GPUSTAT on a path the US run never took, so the US profile had it as "no I/O" (the flags of both are OR-ed).
EU = replace(
    US,
    name="eu", exe="SLES_011.54",
    entry=0x800C6D58, resident_text=(0x800496D8, 0x800F3FC8), setjmp=0x800CCD04, ovl_loader=0x8008B27C,
    exe_lba=171, hud_ot=0x80129DD0, pal=True,
    hooks=_rekey(US.hooks, {0x800CC300: 0x800CC3B0, 0x800CC430: 0x800CC4E0}),
    overrides=_rekey(US.overrides, {0x800AFCD8: 0x800AFD10, 0x800AFCE0: 0x800AFD18, 0x800AFD4C: 0x800AFD84,
                                    0x800AFD5C: 0x800AFD94, 0x800AFDDC: 0x800AFE14, 0x800AFDEC: 0x800AFE24,
                                    0x800AFE20: 0x800AFE58, 0x800AFE30: 0x800AFE68}),
)

PROFILES = {p.name: p for p in (US, EU)}


@dataclass
class Edition:
    """A set of discs that belong together on the PSP: one PSP/GAME folder with its own launcher and save data."""
    name: str
    folder: str               # ms0:/PSP/GAME/<folder>
    title: str                # XMB title and save data title
    save_game: str            # save data game name, 9 characters (folder ms0:/PSP/SAVEDATA/<save_game>00CARD1)


EDITIONS = {e.name: e for e in (
    Edition("usa", "NFS3PSP", "Need for Speed III: Hot Pursuit", "NFS3PSP00"),
    Edition("eur", "NFS3PSPEU", "Need for Speed III: Hot Pursuit (Europe)", "NFS3PSPEU"),
)}


@dataclass
class Disc:
    sha1: str                 # of the whole .bin (single track, MODE2/2352) of the dump the profile was made from
    profile: str              # PROFILES key
    edition: str              # EDITIONS key
    title: str                # shown in the converter
    code: str = ""            # code id (code_id): SHA-1 over the main EXE + FRONT.BIN - what the profile depends on


DISCS = {d.sha1: d for d in (
    Disc("a4c5e5a54f63e04d2a93b170749f9d5261afb879", "us", "usa", "Need for Speed III: Hot Pursuit (USA) SLUS-00620",
         code="8485b8d1dbf6c747f1b279d0763ef359671f9026"),
    Disc("1a6811b33f322bd15b0d48db72bd36a27de1501d", "eu", "eur",
         "Need for Speed III: Hot Pursuit (Europe) SLES-01154", code="6125acb8288b9bca1280bb14cca8d55b0040122e"),
)}
CURRENT = US


def use(name: str) -> Profile:
    """Switch the recompiler (program.py, recomp.py) to a disc."""
    global CURRENT
    p = PROFILES[name]
    CURRENT = p
    from . import program, recomp
    program.use_profile(p)
    recomp.use_profile(p)
    return p


def code_id(disc) -> str:
    """Code id of a disc image (disc.Disc): SHA-1 over the main EXE and FRONT.BIN - what the recompiled code and the
    profile depend on, so differently dumped images are recognised by their game code."""
    import hashlib
    import re
    files = {e.path.upper(): e for e in disc.walk() if not e.is_dir}
    exe = sorted(p for p in files if re.fullmatch(r"S[A-Z]{3}_\d{3}\.\d{2}", p))
    h = hashlib.sha1()
    for p in exe + ["FRONT.BIN"]:
        if p in files:
            h.update(disc.read(files[p].lba, files[p].size))
    return h.hexdigest()


def identify(disc) -> Disc | None:
    """The profile and edition of a disc image by its game code (code_id); None when the code is unknown."""
    code = code_id(disc)
    return next((d for d in DISCS.values() if d.code == code), None)


def edition_of(profile: str, edition: str | None = None) -> Edition:
    """The edition a build of this profile is for: given, or the only one the profile has (DISCS)."""
    eds = {d.edition for d in DISCS.values() if d.profile == profile}
    if edition:
        if edition not in eds:
            raise KeyError(f"profile {profile} is not part of edition {edition} ({', '.join(sorted(eds))})")
        return EDITIONS[edition]
    if len(eds) != 1:
        raise KeyError(f"profile {profile} belongs to {len(eds)} editions: pass --edition ({', '.join(sorted(eds))})")
    return EDITIONS[eds.pop()]
