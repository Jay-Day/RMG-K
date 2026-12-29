"""Writes ../GameFixesSmashRemix.inc from smash-remix-2.0.1.asm.

    python gen.py <smashremix>/assembler/bass.exe Smash_Remix_2.0.1.z64 [--check]

--check writes nothing and fails when the .inc isn't what the source makes.
"""
import hashlib
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
SOURCE = HERE / "smash-remix-2.0.1.asm"
OUT = HERE.parent / "GameFixesSmashRemix.inc"
MD5 = "2b2d6b295106c54216b7fc7a2f14346e"
CARGO = 0x000C9004  # part 1 is this one word, part 2 the rest
BLOCK = 0x10000
MAX_GAP = 0x20  # unchanged bytes inside one patch, so a script stays whole


def main():
    args = [a for a in sys.argv[1:] if a != "--check"]
    if len(args) != 2:
        sys.exit(__doc__)
    bass, rom_path = args
    rom = pathlib.Path(rom_path).read_bytes()
    if hashlib.md5(rom).hexdigest() != MD5:
        sys.exit("that isn't Smash Remix 2.0.1")
    with tempfile.TemporaryDirectory() as tmp:
        target = pathlib.Path(tmp) / "patched.z64"
        target.write_bytes(rom)
        subprocess.run([bass, "-o", str(target), str(SOURCE)], check=True)
        new = target.read_bytes()
    if len(new) != len(rom):
        sys.exit("the patched ROM has another size")

    runs = []
    for block in range(0, len(rom), BLOCK):
        if rom[block:block + BLOCK] == new[block:block + BLOCK]:
            continue
        for at in range(block, block + BLOCK, 4):
            if rom[at:at + 4] != new[at:at + 4]:
                if runs and at - runs[-1][1] <= MAX_GAP:
                    runs[-1][1] = at + 4
                else:
                    runs.append([at, at + 4])

    lines = ["// Written by GameFixes/gen.py from GameFixes/smash-remix-2.0.1.asm.",
             "// { ROM offset, new word, the word Smash Remix 2.0.1 has there }", ""]
    for name, part in (("kRemixCargoStale", [r for r in runs if r[0] == CARGO]),
                       ("kRemixJapanese", [r for r in runs if r[0] != CARGO])):
        lines.append("constexpr RomWordPatch %s[] = {" % name)
        for start, end in part:
            for at in range(start, end, 4):
                lines.append("    { 0x%08x, 0x%s, 0x%s }," % (at, new[at:at + 4].hex(), rom[at:at + 4].hex()))
        lines.append("};")
    text = "\n".join(lines) + "\n"
    if "--check" in sys.argv:
        if OUT.read_text() != text:
            sys.exit("GameFixesSmashRemix.inc isn't what the source makes")
        print("GameFixesSmashRemix.inc is up to date")
    else:
        OUT.write_text(text, newline="\n")
        print("%d patches, %d words" % (len(runs), sum((e - s) // 4 for s, e in runs)))


main()
