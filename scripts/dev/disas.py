"""Disassemble a PS-X EXE (or a raw blob with --base). Usage: dis.py FILE START COUNT [--base HEX]"""
import sys
sys.path.insert(0, "src")
from nfs3psp.image import load_psx_exe, Image
from nfs3psp.mips import decode
args = sys.argv[1:]
if "--base" in args:
    i = args.index("--base"); base = int(args[i + 1], 16); del args[i:i + 2]
    im = Image("raw", base, open(args[0], "rb").read())
else:
    im = load_psx_exe(args[0])
a = int(args[1], 16)
for _ in range(int(args[2])):
    if not im.contains(a): break
    ins = decode(im.word(a), a)
    print(f"{a:08x}: {ins.word:08x}  {ins.text()}")
    a += 4
