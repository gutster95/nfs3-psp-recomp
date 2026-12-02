"""Derive a disc profile for another build of NFS3 from a known one (profiles.py), by code signatures (sigmap.py).

    python -m nfs3psp derive --ref us --ref-files extracted-US/files --files extracted-EU/files --name eu

Every code address of the reference profile (text ranges, setjmp, overlay loader, entry, extra starts, resume
points, the hook and override sites) is looked up in the new disc's code: the masked instruction signature around
the address must match exactly once (near the expected place first, then anywhere in the module). Data addresses
(the race HUD ordering table) are read from the instructions that use them. Hook / override sites must have the
bit-identical original instruction, and the code around them the same masked instructions (the patch code names
registers). The result is printed as a Profile(...) for profiles.py; anything not found is reported, never guessed.

--memprof-out maps the reference's memory profile (function ids "<module << 24 | address> <flags>") to the new
disc: only functions whose whole masked body is identical are kept (same code, same memory behaviour).
"""

from __future__ import annotations

import json
import re
import struct
from pathlib import Path

from . import sigmap
from .image import Image, load_overlays, load_psx_exe
from .profiles import PROFILES, Profile


class Code:
    """The code images of one disc: EXE (boot + resident) and the overlay FRONT.BIN."""

    def __init__(self, files: Path, exe: str, ovl_base: int) -> None:
        self.exe = load_psx_exe(files / exe)
        self.ovl = {o.name: o for o in load_overlays(files / "FRONT.BIN", ovl_base)}

    def image(self, mod: str) -> Image:
        return self.exe if mod in ("boot", "resident") else self.ovl[mod]


def find_exe(files: Path) -> str:
    cnf = (files / "SYSTEM.CNF").read_text(errors="replace")
    for line in cnf.splitlines():
        if line.strip().upper().startswith("BOOT"):
            return line.split("\\")[-1].split(";")[0].strip()
    raise SystemExit("SYSTEM.CNF names no boot executable")


class Mapper:
    def __init__(self, src: Code, dst: Code) -> None:
        self.src, self.dst = src, dst
        self.delta: dict[str, int] = {}     # last offset found per module (search hint)
        self.problems: list[str] = []

    def map(self, mod: str, a: int, what: str = "", exact: bool = False, quiet: bool = False) -> int | None:
        """The address in the new disc for code address a of module mod; None (and a problem) when not unique.
        exact: the instruction word at the address must be bit-identical too (patch sites)."""
        s, d = self.src.image(mod), self.dst.image(mod)
        hint = a + self.delta.get(mod, 0)
        for back in (0, 4, 8, 16, 32, 64):
            start = a - 4 * back
            if start < s.base:
                continue
            for n in (back + 8, back + 16, back + 32):
                if start + 4 * n > s.end:
                    continue
                for near in (hint - 4 * back, None):
                    hits = sigmap.find(s, start, d, n, near=near, window=0x2000) if near is not None \
                        else sigmap.find(s, start, d, n)
                    if len(hits) == 1:
                        r = hits[0] + 4 * back
                        if exact and d.word(r) != s.word(a):
                            self.problems.append(f"{what or mod} {a:08x} -> {r:08x}: instruction differs "
                                                 f"({s.word(a):08x} / {d.word(r):08x})")
                            return None
                        self.delta[mod] = r - a
                        return r
                    if len(hits) > 1 and near is not None:
                        break     # ambiguous even close by: a longer signature
        r = self._raw(s, d, a, hint)
        if r is not None:
            self.delta[mod] = r - a
            return r
        if not quiet:
            self.problems.append(f"{what or mod} {a:08x}: no unique match")
        return None

    @staticmethod
    def _raw(s: Image, d: Image, a: int, hint: int) -> int | None:
        """Fallback for data and repetitive code (BIOS call stubs): the raw words around the address, RAM pointers
        (0x80xxxxxx) as wildcards that must all have moved by the same amount, unique within +-64 KB."""
        def key(w: int) -> int | None:
            return None if w >> 24 == 0x80 else w
        for before, after in ((8, 8), (16, 16), (32, 16), (0, 16), (0, 32), (0, 44), (8, 1), (16, 1)):
            lo = max(s.base, a - 4 * before)
            hi = min(s.end, a + 4 * after)
            pat = [key(s.word(x)) for x in range(lo, hi, 4)]
            if sum(p is not None and p != 0 for p in pat) < 6:
                continue
            hits = []
            start = max(d.base, hint - (a - lo) - 0x10000)
            end = min(d.end - (hi - lo), hint - (a - lo) + 0x10000)
            ptrs = [(i, s.word(lo + 4 * i)) for i, p in enumerate(pat) if p is None]
            for x in range(start & ~3, end, 4):
                if not all(p is None or d.word(x + 4 * i) == p for i, p in enumerate(pat)):
                    continue
                shifts = {d.word(x + 4 * i) - w for i, w in ptrs}
                if len(shifts) > 1 or any(d.word(x + 4 * i) >> 24 != 0x80 for i, _ in ptrs):
                    continue
                hits.append(x + (a - lo))
            if len(hits) == 1:
                return hits[0]
        return None


def lui_addiu(img: Image, a: int, span: int = 16) -> int | None:
    """The 32-bit constant built by a lui/addiu (or lui/load-store offset) pair starting at a."""
    w = img.word(a)
    if w >> 26 != 0x0F:
        return None
    rt, hi = (w >> 16) & 31, (w & 0xFFFF) << 16
    for i in range(1, span):
        x = img.word(a + 4 * i)
        op, rs = x >> 26, (x >> 21) & 31
        if rs == rt and (op == 0x09 or 0x20 <= op <= 0x2E):
            lo = x & 0xFFFF
            return (hi + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xFFFFFFFF
    return None


def data_ref(m: Mapper, mod: str, lo: int, hi: int, value: int, what: str) -> int | None:
    """A data address the reference builds with lui/addiu inside [lo, hi): map those pairs to the new disc and
    read the value there (all pairs that map must agree)."""
    s = m.src.image(mod)
    found: dict[int, int] = {}
    for a in range(lo, hi - 64, 4):
        if s.word(a) >> 26 == 0x0F and lui_addiu(s, a) == value:
            r = m.map(mod, a, what, quiet=True)
            if r is not None:
                v = lui_addiu(m.dst.image(mod), r)
                if v is not None:
                    found[v] = found.get(v, 0) + 1
    if len(found) == 1:
        return next(iter(found))
    if found:
        m.problems.append(f"{what}: references disagree ({', '.join(f'{v:08x} x{n}' for v, n in found.items())})")
    else:
        m.problems.append(f"{what}: {value:08x} not built by a lui/addiu pair")
    return None


def same_around(src: Image, a: int, dst: Image, r: int, lo: int = 32, hi: int = 36) -> bool:
    return all(sigmap._mask(src.word(a + o)) == sigmap._mask(dst.word(r + o))
               for o in range(-lo, hi, 4) if src.contains(a + o) and dst.contains(r + o))


def zero_window_end(exe: Image, start: int) -> int:
    a = start
    while exe.word(a) == 0:
        a += 4
    return a


def derive(ref: Profile, src_files: Path, files: Path, name: str) -> tuple[str, list[str], Mapper]:
    src = Code(src_files, ref.exe, ref.ovl_base)
    exe = find_exe(files)
    dst = Code(files, exe, ref.ovl_base)
    m = Mapper(src, dst)
    out: dict[str, object] = {}

    # boot stub and overlay window: the EXE's zero window after the 2-instruction stub
    if any(src.exe.word(a) != dst.exe.word(a) for a in range(*ref.boot_text, 4)):
        m.problems.append("boot stub differs")
    out["boot_text"] = ref.boot_text
    if zero_window_end(src.exe, ref.ovl_base) != ref.ovl_hi:
        m.problems.append("reference overlay window end is not the end of its EXE's zero window")
    out["ovl_hi"] = zero_window_end(dst.exe, ref.ovl_base)

    m.delta["resident"] = dst.exe.entry - src.exe.entry
    if src.exe.entry != ref.entry:
        m.problems.append(f"reference entry {ref.entry:08x} is not its EXE entry {src.exe.entry:08x}")
    out["entry"] = dst.exe.entry
    e = m.map("resident", ref.entry, "entry")
    if e is not None and e != dst.exe.entry:
        m.problems.append(f"entry maps to {e:08x}, EXE header says {dst.exe.entry:08x}")
    r0 = m.map("resident", ref.resident_text[0], "resident text start")
    r1 = m.map("resident", ref.resident_text[1] - 4, "resident text end")
    out["resident_text"] = (r0, r1 + 4 if r1 is not None else None)
    out["overlay_entry_table"] = ref.overlay_entry_table
    out["setjmp"] = m.map("resident", ref.setjmp, "setjmp")
    out["longjmp"] = ref.longjmp if ref.longjmp == 0xFFFFFFFC else m.map("resident", ref.longjmp, "longjmp")
    out["ovl_loader"] = m.map("resident", ref.ovl_loader, "overlay loader")
    out["ovl_jump"] = m.map("resident", ref.ovl_jump, "overlay jump") if ref.ovl_jump else None

    def map_set(d: dict[str, set[int]], what: str) -> dict[str, set[int]]:
        return {mod: {x for x in (m.map(mod, a, f"{what} {mod}") for a in sorted(addrs)) if x is not None}
                for mod, addrs in d.items()}

    out["extra_starts"] = map_set(ref.extra_starts, "extra start")
    out["extra_resume"] = map_set(ref.extra_resume, "extra resume")
    out["resume_inside"] = map_set(ref.resume_inside, "resume inside")
    out["text_exclude"] = {mod: [(m.map(mod, lo, "text exclude"), (m.map(mod, hi - 4, "text exclude end") or -4) + 4)
                                 for lo, hi in rs] for mod, rs in ref.text_exclude.items()}

    # hook / override sites: identical instruction, same masked code around (the C code names registers)
    def sites(d: dict[tuple[str, int], str], what: str) -> dict[tuple[str, int], int]:
        r = {}
        for (mod, a) in sorted(d):
            x = m.map(mod, a, f"{what} {mod}", exact=True)
            if x is None:
                continue
            if not same_around(src.image(mod), a, dst.image(mod), x):
                m.problems.append(f"{what} {mod} {a:08x} -> {x:08x}: surrounding code differs")
                continue
            r[(mod, a)] = x
        return r
    out["hook_map"] = sites(ref.hooks, "hook")
    out["override_map"] = sites(ref.overrides, "override")

    if ref.hud_ot:
        out["hud_ot"] = data_ref(m, "resident", ref.resident_text[0], ref.resident_text[1], ref.hud_ot, "hud_ot")

    idx = files.parent / "index.json"
    if idx.exists():
        ent = next((x for x in json.loads(idx.read_text()) if x["path"].upper() == exe.upper()), None)
        out["exe_lba"] = ent["lba"] if ent else None
    else:
        m.problems.append(f"{idx} missing: exe_lba unknown")
        out["exe_lba"] = None

    lines = [f"{name.upper()} = replace(", f"    {ref.name.upper()},", f'    name="{name}", exe="{exe}",']
    for k, v in out.items():
        if k in ("hook_map", "override_map"):
            lines.append(f"    # {k}: " + ", ".join(f"{mod}:{a:08x}->{x:08x}" for (mod, a), x in v.items()))
            continue
        lines.append(f"    {k}={fmt(v)},")
    lines.append(")")
    return "\n".join(lines), m.problems, (m, out)


def map_memprof(m: Mapper, ref_mods: list[str], src_path: Path, dst_path: Path,
                funcs_src: dict[str, list[tuple[int, int]]], funcs_dst: dict[str, set[int]]) -> tuple[int, int]:
    """Map a memory profile to the new disc: function ids by signature; only functions whose masked bodies are
    identical (and that are function starts there) are kept."""
    ends = {(mod, a): b for mod, fs in funcs_src.items() for a, b in fs}
    kept, dropped, lines = 0, 0, []
    for line in src_path.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            lines.append(line)
            continue
        fid, flags = line.split()
        v = int(fid, 16)
        mod = ref_mods[v >> 24]
        a = 0x80000000 | (v & 0xFFFFFF)
        end = ends.get((mod, a))
        x = m.map(mod, a, quiet=True) if end is not None else None
        if x is None or x not in funcs_dst.get(mod, set()) or \
                not all(sigmap._mask(m.src.image(mod).word(a + o)) == sigmap._mask(m.dst.image(mod).word(x + o))
                        for o in range(0, end - a, 4)):
            dropped += 1
            continue
        lines.append(f"{(v >> 24) << 24 | (x & 0xFFFFFF):08x} {flags}")
        kept += 1
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    dst_path.write_text("\n".join(lines) + "\n")
    return kept, dropped


def fmt(v) -> str:
    if v is None:
        return "None  # NOT FOUND"
    if isinstance(v, int):
        return f"0x{v:08X}" if v > 0xFFFF else str(v)
    if isinstance(v, tuple):
        return "(" + ", ".join(fmt(x) for x in v) + ")"
    if isinstance(v, list):
        return "[" + ", ".join(fmt(x) for x in v) + "]"
    if isinstance(v, set):
        return "{" + ", ".join(fmt(x) for x in sorted(v)) + "}" if v else "set()"
    if isinstance(v, dict):
        return "{" + ", ".join(f'"{k}": {fmt(x)}' for k, x in sorted(v.items())) + "}" if v else "{}"
    return repr(v)


def cmd(args) -> None:
    from . import program
    from .profiles import use
    ref = PROFILES[args.ref]
    text, problems, (m, out) = derive(ref, Path(args.ref_files), Path(args.files), args.name)
    print(text)
    print(f"# {len(problems)} problems")
    for p in problems:
        print("#  ", p)
    if args.memprof_out:
        use(ref.name)
        mods_src = program.build(Path(args.ref_files))
        funcs_src = {md.name: [(f.start, f.end) for f in md.funcs] for md in mods_src}
        # the new disc's functions: the derived profile applied to the reference (only the fields derive sets)
        from dataclasses import replace
        fields = {k: v for k, v in out.items() if k not in ("hook_map", "override_map", "exe_lba", "hud_ot")}
        p = replace(ref, name=args.name, exe=find_exe(Path(args.files)), **fields)
        program.use_profile(p)
        mods_dst = program.build(Path(args.files))
        funcs_dst = {md.name: {f.start for f in md.funcs} for md in mods_dst}
        if [md.name for md in mods_src] != [md.name for md in mods_dst]:
            raise SystemExit("module lists differ")
        outdir = Path(args.memprof_out)
        for f in sorted(Path("data/memprof", ref.name).glob("*.txt")):
            k, d = map_memprof(m, [md.name for md in mods_src], f, outdir / f.name, funcs_src, funcs_dst)
            print(f"# memprof {f.name}: {k} functions mapped, {d} dropped -> {outdir / f.name}")
