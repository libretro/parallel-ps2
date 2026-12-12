#!/usr/bin/env python3
"""Rebuild only the independently mapped Korean R5900 pose helper."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
LABELS = ("ENTRY", "POST", "RESTORE", "CACHE_BEGIN", "FLAGS", "COUNTS",
          "CODE_END", "STATE_END", "CACHE_SIZE", "NATIVE_ENTRY", "NATIVE_POST")


def substitute(text, old, new):
    text, count = re.subn(r"0x%Xu" % old, "0x%Xu" % new, text, flags=re.I)
    assert count, hex(old)
    return text


def generate(check):
    with tempfile.TemporaryDirectory(prefix="ttt-korea-pose-") as directory:
        work = Path(directory)
        for name in ("build.py", "guest.c", "affine.h", "entry.S", "pose.ld"):
            shutil.copyfile(HERE / name, work / name)
        source = (work / "guest.c").read_text()
        for old, new in ((0x884EE0, 0x8816E0), (0x879640, 0x875E40),
                         (0x5F5C20, 0x5F2420), (0x5F5C18, 0x5F2418),
                         (0x1FAB068, 0x1FA7868), (0x4334C0, 0x43BEC0)):
            source = substitute(source, old, new)
        (work / "guest.c").write_text(source)
        source = (work / "entry.S").read_text()
        for old in (0x879BA0, 0x87A3F0, 0x885440, 0x885C90):
            source, count = re.subn("0x%x" % old, "0x%x" % (old - 0x3800),
                                   source, flags=re.I)
            assert count, hex(old)
        assert "0x00357bd0" in source
        source = source.replace("0x00357bd0", "0x0039b760")
        (work / "entry.S").write_text(source)
        source = (work / "pose.ld").read_text()
        assert " . = ALIGN(16);" in source
        (work / "pose.ld").write_text(source.replace(" . = ALIGN(16);",
                                                   " . = 0x000FC4D0;"))
        subprocess.run(["python3", str(work / "build.py")], check=True)
        reference = (HERE / "generated.h").read_text()
        generated = (work / "generated.h").read_text()
        for label in LABELS:
            pattern = r"#define TTT_POSE_" + label + r" (\S+)"
            assert re.search(pattern, reference)[1] == re.search(pattern, generated)[1], label
        header = generated.replace("TTT_POSE_", "TTT_KOREA_POSE_")
        header = header.replace("LRPS2_TTT_POSE_", "LRPS2_TTT_KOREA_POSE_")
        for name, content in (("generated_korea.h", header),
                              ("generated_korea.inc", (work / "generated.inc").read_text())):
            target = HERE / name
            if check:
                assert target.read_text() == content, name
            else:
                target.write_text(content)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    generate(parser.parse_args().check)
