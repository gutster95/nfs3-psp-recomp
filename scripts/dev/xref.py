"""Find code references (lui/addiu|ori|load pairs) to addresses in a PS-X EXE. Usage: xref.py EXE ADDR..."""
import sys
sys.path.insert(0, "src")
from nfs3psp.image import load_psx_exe
from nfs3psp.mips import decode

exe = load_psx_exe(sys.argv[1])
targets = {int(a, 16) for a in sys.argv[2:]}
n = len(exe.data) // 4
hi = {}
for i in range(n):
    pc = exe.base + 4 * i
    ins = decode(exe.word(pc), pc)
    if ins.op == "lui":
        hi[ins.rt] = (ins.imm << 16, pc)
    elif ins.rs in hi and ins.op in ("addiu", "ori", "lw", "lh", "lhu", "lb", "lbu", "sw", "sh", "sb"):
        base = hi[ins.rs][0]
        v = (base | ins.imm) if ins.op == "ori" else (base + ins.imm) & 0xFFFFFFFF
        if v in targets:
            print(f"{pc:08x}: {ins.text():32s} -> {v:08x} (lui at {hi[ins.rs][1]:08x})")
    if ins.kind in (1, 2, 3, 4, 5):
        pass
