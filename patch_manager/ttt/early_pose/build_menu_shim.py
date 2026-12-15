"""Build the legacy-compatible secondary menu shim and verify old callsites."""
import re
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ENTRY = 0xD9A00
LEGACY_CODE = 0xE1000
REVS = {
    "120": (0xE1B38, (0xE3AFC, 0xE3B2C)),
    "200": (0xE1B3C, (0xE3B00, 0xE3B30)),
}
def jal(address):
    return 0x0C000000 | address >> 2

def main():
    guest = Path(__file__).resolve().parent
    destination = guest/"menu_shim_image.h"
    legacy_header = (guest/"generated.h").read_text()
    header = []
    with tempfile.TemporaryDirectory(prefix="ttt-menu-shim-") as directory:
        root = Path(directory)
        linker = root/"shim.ld"
        linker.write_text(
            "OUTPUT_ARCH(mips)\nENTRY(secondary_menu_shim)\n"
            "SECTIONS { . = 0xd9a00; .text : { *(.text.entry) *(.text*) *(.rodata*) } "
            "/DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.eh_frame*) } "
            "ASSERT(. <= 0xde000, \"shim overlaps pose scratch\") }\n")
        for rev,(target,calls) in REVS.items():
            array = re.search(rf"early_{rev}_image\[\] = \{{([^}}]*)\}}", legacy_header)
            assert array is not None, rev
            words = [int(word, 16) for word in re.findall(r"0x([0-9A-Fa-f]+)u", array[1])]
            assert len(words) == 0x3000//4
            for site in calls:
                offset = (site-LEGACY_CODE)//4
                assert words[offset:offset+2] == [jal(target), 0x24040001]
            flags = ["-DTTT_EARLY_REV200"] if rev=="200" else []
            obj,elf,blob = (root/f"{rev}.{e}" for e in ("o","elf","bin"))
            subprocess.run(["mipsel-linux-gnu-gcc","-march=r5900","-mabi=32","-mhard-float","-msingle-float","-mno-abicalls","-fno-pic","-G0",
                            "-Os","-ffreestanding","-fno-builtin","-fno-tree-loop-distribute-patterns",
                            "-fno-asynchronous-unwind-tables","-fstack-usage",*flags,"-I",str(guest),
                            "-c",str(guest/"menu_shim.c"),"-o",str(obj)],
                           check=True,timeout=12)
            subprocess.run(["mipsel-linux-gnu-ld","-T",str(linker),f"--defsym=old_hud={target:#x}",
                            "-o",str(elf),str(obj)],check=True,timeout=12)
            nm=subprocess.check_output(["mipsel-linux-gnu-nm","-n",str(elf)],text=True)
            assert any(row.startswith(f"{ENTRY:08x} ") and row.endswith(" secondary_menu_shim") for row in nm.splitlines())
            subprocess.run(["mipsel-linux-gnu-objcopy","-O","binary","-j",".text",str(elf),str(blob)],check=True,timeout=12)
            payload=blob.read_bytes()
            assert 0<len(payload)<=0x4600 and len(payload)%4==0
            stack=obj.with_suffix(".su").read_text()
            assert sum(int(row.split("\t")[1]) for row in stack.splitlines()) < 512
            print(rev,len(payload),[hex(site) for site in calls],stack.strip(),sep=" | ")
            header.append(f"static const unsigned char jp{rev}_shim[]={{")
            header.extend(" "+",".join(str(byte) for byte in payload[i:i+24])+"," for i in range(0,len(payload),24))
            header.append("};")
        generated = "\n".join(header)+"\n"
        if sys.argv[1:] == ["--check"]:
            assert destination.read_text() == generated, "menu shim image is stale"
        elif not sys.argv[1:]:
            destination.write_text(generated)
        else:
            raise SystemExit("usage: build_menu_shim.py [--check]")


if __name__ == "__main__":
    main()
