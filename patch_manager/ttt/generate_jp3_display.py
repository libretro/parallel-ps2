#!/usr/bin/env python3
"""Rebuild/check the explicitly audited Japan 3.00 display words.

--elf additionally verifies the exact retail executable and every original
word. No address inference or instruction-immediate relocation is performed.
GNU R5900 binutils are required to verify the installed UI helper.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
WORD = re.compile(r'\{0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u\}')
def rows(body):
    return [(int(a, 16), int(v, 16)) for a, v in WORD.findall(body)]
def block(text, kind, name):
    pattern = r'static const ' + kind + ' ' + name + r'\[\] = \{(.*?)\n\};'
    found = re.search(pattern, text, re.S)
    if not found:
        raise ValueError('Missing array: ' + name)
    return found

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--elf', type=Path)
    args = parser.parse_args()
    schema = json.loads((HERE / 'jp3_display_words.json').read_text())
    guards = [(int(a, 16), int(v, 16)) for a, v in schema['guards']]
    if args.elf:
        data = args.elf.read_bytes()
        if hashlib.sha256(data).hexdigest() != schema['elf_sha256']:
            raise ValueError('Retail executable identity differs')
        start = struct.unpack_from('<I', data, 32)[0]
        stride, count = struct.unpack_from('<HH', data, 46)
        sections = [struct.unpack_from('<10I', data, start + i * stride) for i in range(count)]
        for address, expected in guards:
            section = next(q for q in sections if q[1] != 8 and q[3] <= address < q[3] + q[5])
            value = struct.unpack_from('<I', data, section[4] + address - section[3])[0]
            if value != expected:
                raise ValueError('Original word differs at %08X' % address)
    assembly = HERE.parents[1] / 'tests/jp3display/ui.S'
    if hashlib.sha256(assembly.read_bytes()).hexdigest() != schema['ui_assembly_sha256']:
        raise ValueError('UI assembly changed; re-audit the installed words')
    ui = [(int(a, 16), int(v, 16)) for a, v in schema['arrays']['ttt_ui_06979f19']['words']]
    with tempfile.TemporaryDirectory(prefix='ttt-jp3-display-') as name:
        temp = Path(name)
        subprocess.run([os.environ.get('MIPS_AS', 'mipsel-linux-gnu-as'), '-march=r5900', '-o', str(temp / 'ui.o'), str(assembly)], check=True)
        subprocess.run([os.environ.get('MIPS_LD', 'mipsel-linux-gnu-ld'), '-e', '_start', '-Ttext=0xf7800', '-o', str(temp / 'ui.elf'), str(temp / 'ui.o')], check=True)
        subprocess.run([os.environ.get('MIPS_OBJCOPY', 'mipsel-linux-gnu-objcopy'), '-O', 'binary', '-j', '.text', str(temp / 'ui.elf'), str(temp / 'ui.bin')], check=True)
        binary = (temp / 'ui.bin').read_bytes()
        symbols = subprocess.check_output([os.environ.get('MIPS_NM', 'mipsel-linux-gnu-nm'), str(temp / 'ui.elf')], text=True)
        end = next(int(fields[0], 16) for line in symbols.splitlines() if len(fields := line.split()) == 3 and fields[2] == 'code_end')
        assert end < 0xf7fc0
        expected = [(a, struct.unpack_from('<I', binary, a - 0xf7800)[0]) for a in range(0xf7800, end, 4)]
        expected += [(a, struct.unpack_from('<I', binary, a - 0xf7800)[0]) for a in (0xf7fc0, 0xf7fc4)]
        if expected != [(a, v) for a, v in ui if a < 0x100000]:
            raise ValueError('Installed UI words differ from assembled R5900 code')
    files = {}
    for label, item in schema['arrays'].items():
        path = HERE / item['file']
        text = files.get(path, path.read_text())
        found = block(text, 'lrps2_patch_write_t', label)
        wanted = [(int(a, 16), int(v, 16)) for a, v in item['words']]
        if len(set(a for a, _ in wanted)) != len(wanted):
            raise ValueError('Duplicate write in ' + label)
        if rows(found[1]) != wanted:
            if args.check:
                raise ValueError('Generated words differ: ' + label)
            body = '\n' + ''.join(' {0x%08Xu, 0x%08Xu},\n' % r for r in wanted).rstrip()
            text = text[:found.start(1)] + body + text[found.end(1):]
        files[path] = text
    path = HERE / 'display_fingerprints.h'
    text = path.read_text()
    found = block(text, 'elf_word_fingerprint', 'ttt_display_jp3_words')
    if rows(found[1]) != guards:
        if args.check:
            raise ValueError('Original fingerprint words differ')
        body = '\n' + ''.join(' {0x%08Xu, 0x%08Xu},\n' % r for r in guards).rstrip()
        text = text[:found.start(1)] + body + text[found.end(1):]
    files[path] = text
    if not args.check:
        for path, text in files.items():
            path.write_text(text)
    print('JP3 display: six arrays, assembled UI helper, %d original guards verified' % len(guards))
if __name__ == '__main__':
    main()
