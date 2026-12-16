"""Exercise the executable and real decoder using deterministic synthetic bytes."""
import pathlib
import subprocess
import sys

tool, decoder = sys.argv[1:3]
root = pathlib.Path(sys.argv[3])
schema = [
    ("CardKeyLow", 24), ("CardKeyHi", 24),
    ("CardKey2Low", 24), ("CardKey2Hi", 24),
    ("CardIV", 24), ("CardIV2", 24),
    ("KbitMasterKey", 16), ("KcMasterKey", 16),
    ("KbitIv", 8), ("KcIv", 8),
    ("icvps2LowKey", 16), ("icvps2HiKey", 16),
    ("icvps2LowIV", 8), ("icvps2HiIV", 8),
    ("SignatureMasterKey", 8), ("SignatureHashKey", 8),
    ("RootSigHashKey", 16), ("RootSigMasterKey", 8),
    ("ContentIV", 8), ("ContentTableIV", 8), ("ChallengeIV", 8),
]
raw = bytes((i * 73 + 19) % 256 for i in range(304))
entries = []
offset = 0
for name, size in schema:
    entries.append(f"{name} = {raw[offset:offset + size].hex()} # synthetic\r\n")
    offset += size
assert offset == len(raw)
source = root / "keys.txt"
expected = root / "expected.bin"
expected.write_bytes(raw)
names = ["mg_keystore.bin", "mg_card_keystore.bin", "mg_keystore_key.bin"]
count = 0


def run(args, success):
    global count
    result = subprocess.run([tool, *map(str, args)], capture_output=True)
    assert (result.returncode == 0) == success, result.stderr.decode(errors="replace")
    count += 1
    return result


def convert(text, label, success=False, flags=()):
    source.write_bytes(text.encode("ascii"))
    output = root / label
    output.mkdir()
    run([*flags, source, output], success)
    if not success:
        assert not list(output.iterdir()), label
    return output


template = run(["--template"], True).stdout.decode()
assert all(f"{name}=" in template for name, _ in schema)
full = "".join(entries)
first = convert(full, "first", True)
subprocess.run([decoder, str(first), str(expected)], check=True)
assert [len((first / name).read_bytes()) for name in names] == [1024, 96, 16]
assert not any((first / names[1]).read_bytes())
second = convert(full, "second", True)
subprocess.run([decoder, str(second), str(expected)], check=True)
assert (first / names[2]).read_bytes() != (second / names[2]).read_bytes()

for index, name in enumerate(names):
    output = root / f"collision{index}"
    output.mkdir()
    (output / name).write_bytes(b"preserve existing file")
    source.write_text(full, encoding="ascii")
    run([source, output], False)
    assert [entry.name for entry in output.iterdir()] == [name]
    assert (output / name).read_bytes() == b"preserve existing file"

bad = {
    "missing": "".join(entries[1:]),
    "duplicate": full + entries[0],
    "unknown": full + "Unknown=00\n",
    "odd": full.replace(entries[0].split(" = ")[1][:48], "a", 1),
    "short": full.replace(entries[0].split(" = ")[1][:48], "00", 1),
    "long": full.replace(entries[0].split(" = ")[1][:48], "00" * 25, 1),
    "nonhex": full.replace("CardKeyLow = ", "CardKeyLow = zz", 1),
    "embedded-nul": full + "\x00ignored",
    "line": full + "#" * 256,
    "empty": "",
    "noequals": full + "bad\n",
}
for label, text in bad.items():
    convert(text, label)
spaced = "\n# header\n" + "".join(
    name + " = " + " ".join(bytes.fromhex(line.split(" = ")[1].split(" #")[0]).hex().upper()[i:i+2]
                             for i in range(0, size * 2, 2)) + "\n"
    for (name, size), line in zip(schema, entries)
)
spaced_output = convert(spaced.rstrip("\n"), "spaced", True)
subprocess.run([decoder, str(spaced_output), str(expected)], check=True)
reverse = convert("".join(reversed(entries)), "reversed", True)
subprocess.run([decoder, str(reverse), str(expected)], check=True)
directory_collision = root / "directory-collision"
directory_collision.mkdir()
(directory_collision / names[2]).mkdir()
source.write_text(full, encoding="ascii")
run([source, directory_collision], False)
assert [entry.name for entry in directory_collision.iterdir()] == [names[2]]
partial = "".join(line for line in entries if not line.startswith("icvps2"))
convert(partial, "partial-default")
dvd = convert(partial, "dvd", True, ["--dvd-only"])
expected.write_bytes(raw[:192] + bytes(48) + raw[240:])
subprocess.run([decoder, str(dvd), str(expected)], check=True)
convert(partial + "icvps2LowIV=zz\n", "bad-optional", flags=["--dvd-only"])
convert("".join(entries[1:]), "missing-dvd", flags=["--dvd-only"])
run([source, root / "nonexistent"], False)
run([], False)
print(f"mgconvert: {count} CLI checks; full/partial production-decoder roundtrips pass")
