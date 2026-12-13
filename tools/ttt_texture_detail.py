#!/usr/bin/env python3
"""Reproduce the curated table from owned USA v2.00 and Japan v1.20 discs."""
import argparse
from contextlib import ExitStack
import hashlib
import json
import math
import mmap
from pathlib import Path
import struct
import sys


def check(ok, message):
    if not ok:
        raise ValueError(message)


def parts(data):
    if len(data) < 16:
        return None
    count, off = struct.unpack_from('<II', data)
    if not 0 < count <= 256 or off != ((8 + 8 * count + 15) & ~15) or off > len(data):
        return None
    result = []
    for i in range(count):
        size, nxt = struct.unpack_from('<II', data, 8 + 8 * i)
        if off + size > len(data) or (i < count - 1 and not off + size <= nxt <= len(data)) or (i == count - 1 and nxt != 0xffffffff):
            return None
        result.append(data[off:off + size])
        off = nxt
    return result


class Disc:
    def __init__(self, data, expected_elf, executable=b'SLUS_200.01;1'):
        self.data = data
        layouts = [(2352, 24), (2352, 16), (2048, 0)]
        self.stride, self.offset = next(((s, o) for s, o in layouts if data[16 * s + o + 1:16 * s + o + 6] == b'CD001'), (0, 0))
        check(self.stride, 'unsupported disc sector layout')
        pvd = self.read(16, 2048)
        directory = self.read(struct.unpack_from('<I', pvd, 158)[0], struct.unpack_from('<I', pvd, 166)[0])
        files = {}
        off = 0
        while off < len(directory):
            size = directory[off]
            if not size:
                off = (off // 2048 + 1) * 2048
                continue
            check(size >= 34 and off + size <= len(directory), 'bad root directory record')
            name = directory[off + 33:off + 33 + directory[off + 32]]
            files[name] = struct.unpack_from('<I', directory, off + 2)[0], struct.unpack_from('<I', directory, off + 10)[0]
            off += size
        check(executable in files and b'TEKKEN.BIN;1' in files, 'expected executable/archive missing')
        self.elf = self.read(*files[executable])
        check(hashlib.sha256(self.elf).hexdigest() == expected_elf, 'source executable fingerprint mismatch')
        self.base = files[b'TEKKEN.BIN;1'][0]

    def read(self, lba, size):
        check(lba >= 0 and size >= 0, 'bad disc read')
        blocks = []
        for i in range((size + 2047) // 2048):
            off = (lba + i) * self.stride + self.offset
            length = min(2048, size - i * 2048)
            check(off + length <= len(self.data), 'truncated disc')
            blocks.append(self.data[off:off + length])
        return b''.join(blocks)

    def file(self, number):
        sector, size, _, index = struct.unpack_from('<4I', self.elf, 0x1cae40 + number * 16)
        sector -= 0x4820
        size -= 0x350a
        check(size > 0, 'empty stage archive')
        data = bytearray(self.read(self.base + sector, size))
        if index != 0xffff:
            key = (218319 * (number + 0xf3c) + (number - 0x348f) * 0x1234567) & 0xffffffffffffffff
            for off in range(0, min(2048, size) & ~3, 4):
                struct.pack_into('<I', data, off, struct.unpack_from('<I', data, off)[0] ^ (key & 0xffffffff))
                key = (key * 0x71c3ab9 + 0x3941) & 0xffffffffffffffff
        return bytes(data)


class JapanDisc(Disc):
    def __init__(self, data, expected_elf):
        super().__init__(data, expected_elf, b'SLPS_200.15;1')
        ph = struct.unpack_from('<I', self.elf, 28)[0]
        stride, count = struct.unpack_from('<HH', self.elf, 42)
        loads = [struct.unpack_from('<8I', self.elf, ph + i * stride) for i in range(count)]
        address = 0x5b8000
        load = next((p for p in loads if p[0] == 1 and p[2] <= address < p[2] + p[4]), None)
        check(load is not None, 'Japanese archive table missing')
        self.table = load[1] + address - load[2]

    def file(self, number):
        sector, size = struct.unpack_from('<2I', self.elf, self.table + number * 12)
        raw = self.read(self.base + sector - 0x4820, size - 0x350a)
        if parts(raw) is not None:
            return raw
        check(len(raw) >= 8, 'truncated Japanese archive')
        c0, c1 = struct.unpack_from('<2I', raw)
        valid = []
        for count in range(1, 257):
            key = c0 ^ count
            if c1 ^ ((key * 0x71c3ab9 + 0x3941) & 0xffffffff) != ((8 + 8 * count + 15) & ~15):
                continue
            data = bytearray(raw)
            for off in range(0, min(2048, len(data)) & ~3, 4):
                struct.pack_into('<I', data, off, struct.unpack_from('<I', data, off)[0] ^ key)
                key = (key * 0x71c3ab9 + 0x3941) & 0xffffffff
            if parts(data) is not None:
                valid.append(bytes(data))
        check(len(valid) == 1, 'Japanese archive decryption is not uniquely validated')
        return valid[0]


def materials(data):
    result = []
    for off in range(0, len(data) - 104, 4):
        if struct.unpack_from('<I', data, off)[0] == 0x01000404 and data[off + 6] == 1 and data[off + 7] & 0x6f == 0x60 and data[off + 14] == 5 and data[off + 15] & 0x6f == 0x6c:
            result.append((off, struct.unpack_from('<Q', data, off + 64)[0], struct.unpack_from('<Q', data, off + 48)[0]))
    return result


def rectangle(tex, clamp):
    out = []
    for mode, lo, hi, extent in ((clamp & 3, clamp >> 4 & 1023, clamp >> 14 & 1023, 1 << (tex >> 26 & 15)), (clamp >> 2 & 3, clamp >> 24 & 1023, clamp >> 34 & 1023, 1 << (tex >> 30 & 15))):
        if mode == 3:
            check(not (lo & (lo + 1)) and not (hi & lo), 'noncontiguous repeat region')
            lo, hi = hi, hi + lo
        elif mode != 2:
            lo, hi = 0, extent - 1
        check(hi >= lo, 'bad material rectangle')
        out.append((lo, hi + 1))
    return [out[0][0], out[1][0], out[0][1], out[1][1]]


def recipe_edits(data, mats, recipe):
    old, clamp, authored, ac, desired = (int(recipe[k], 0) for k in ('original_tex0', 'original_clamp', 'authored_tex0', 'authored_clamp', 'desired_tex0'))
    source_rect, target_rect = recipe['original_rectangle'], recipe['target_rectangle']
    check(rectangle(old, clamp) == source_rect and rectangle(authored, ac) == target_rect, 'recipe/source rectangle mismatch')
    uv_rect = recipe.get('uv_rectangle', target_rect)
    check(isinstance(uv_rect, list) and len(uv_rect) == 4 and
          all(isinstance(v, int) and not isinstance(v, bool) and 0 <= v <= 1024 for v in uv_rect) and
          uv_rect[2] > uv_rect[0] and uv_rect[3] > uv_rect[1], 'bad UV rectangle')
    for axis, mode in ((0, clamp & 3), (1, clamp >> 2 & 3)):
        check(mode not in (0, 3) or
              (uv_rect[axis] == target_rect[axis] and uv_rect[axis + 2] == target_rect[axis + 2]),
              'UV rectangle changes the repeated period')
    check(any(t == authored and c == ac for _, t, c in mats), 'authored target missing from source background')
    image_mask = (1 << 34) - 1
    if recipe.get('legacy_extent_override'):
        image_mask &= ~(15 << 26)
    check((desired & image_mask) == (authored & image_mask), 'target image fields changed')
    check((desired >> 34 & 1) == (old >> 34 & 1), 'TCC changed')
    tint = recipe.get('tint_rgb')
    if tint is None:
        check((desired >> 35 & 3) == (old >> 35 & 3), 'TFX changed without a tint recipe')
    else:
        check(len(tint) == 3 and all(isinstance(v, int) and 0 <= v <= 255 for v in tint), 'bad tint')
        check(old >> 35 & 3 in (0, 1) and desired >> 35 & 3 == 0, 'unsupported tint function')
    ax, ay, ar, ab = source_rect
    bx, by, br, bb = target_rect
    ux, uy, ur, ub = uv_rect
    sx, sy = (ur - ux) / (ar - ax), (ub - uy) / (ab - ay)
    tw, th, nw, nh = (1 << (t >> shift & 15) for t, shift in ((old, 26), (old, 30), (desired, 26), (desired, 30)))
    nc = 0
    for mode, start, extent, shift, ls, hs in ((clamp & 3, bx, br - bx, 0, 4, 14), (clamp >> 2 & 3, by, bb - by, 2, 24, 34)):
        if mode in (0, 3):
            check(extent > 0 and not (extent & (extent - 1)) and not (start & (extent - 1)), 'target region cannot preserve wrapping')
            mode, lo, hi = 3, extent - 1, start
        else:
            mode, lo, hi = 2, start, start + extent - 1
        check(0 <= lo < 1024 and 0 <= hi < 1024, 'target clamp bounds')
        nc |= (mode << shift) | (lo << ls) | (hi << hs)
    result = {}

    def put(off, value, kind=0):
        entry = [off, struct.unpack_from('<I', data, off)[0], value, struct.unpack_from('<I', data, off)[0], kind]
        check(off not in result or result[off] == entry, 'conflicting recipe word')
        result[off] = entry

    found = False
    for pos, tex, current_clamp in mats:
        if tex != old or current_clamp != clamp:
            continue
        found = True
        if tint is not None and old >> 35 & 3 == 1:
            check(not (struct.unpack_from('<I', data, pos + 8)[0] & 0x10), 'decal tint requires an unlit material')
        put(pos + 64, desired & 0xffffffff, 1)
        put(pos + 68, desired >> 32, 2)
        put(pos + 48, nc & 0xffffffff)
        put(pos + 52, nc >> 32)
        off = pos + 96
        while off + 4 <= len(data):
            word = struct.unpack_from('<I', data, off)[0]
            command, count = data[off + 3] & 127, data[off + 2] or 256
            if command == 1:
                if word == 0x01000404:
                    break
                off += 4
                continue
            if command < 0x60:
                break
            size = ((((command >> 2 & 3) + 1) * (32 >> (command & 3)) // 8 * count) + 3) & ~3
            check(off + 4 + size <= len(data), 'truncated UNPACK')
            if command & 0x6f == 0x64:
                for vertex in range(off + 4, off + 4 + size - 7, 8):
                    s, t = struct.unpack_from('<2f', data, vertex)
                    u, v = ((s * tw - ax) * sx + ux) / nw, ((t * th - ay) * sy + uy) / nh
                    check(all(map(math.isfinite, (s, t, u, v))), 'nonfinite UV')
                    put(vertex, struct.unpack('<I', struct.pack('<f', u))[0])
                    put(vertex + 4, struct.unpack('<I', struct.pack('<f', v))[0])
            if tint is not None and command & 0x6f == 0x6e:
                check(word & 0x4000, 'tint requires unsigned color UNPACK')
                for vertex in range(off + 4, off + 4 + size, 4):
                    rgba = list(data[vertex:vertex + 4])
                    if old >> 35 & 3 == 1:
                        check(rgba == [128] * 4, 'decal-to-modulate requires neutral RGB and unity alpha')
                    color = [min(255, (rgba[k] * tint[k] + 64) // 128) for k in range(3)] + [rgba[3]]
                    put(vertex, struct.unpack('<I', bytes(color))[0])
            off += 4 + size
    check(found, 'source material missing')
    return result


def generate(disc, config, runtime, japan):
    text = '''/* Generated by tools/ttt_texture_detail.py from the verified owned disc.
 * UV, CLAMP, palette and optional RGB corrections are reversible together. */
#ifndef TTT_TEXTURE_DETAIL_H
#define TTT_TEXTURE_DETAIL_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define TTT_N(a) (sizeof(a)/sizeof((a)[0]))
typedef struct { uint32_t offset, original, detailed, legacy, kind; } ttt_texture_edit;
typedef struct { uint32_t crc, getter, pointer, words[3], stage; } ttt_texture_profile;
typedef struct { uint32_t stage,size; const uint64_t* edits; size_t count; const uint32_t* values;
 const uint16_t* tex; size_t tex_count; const uint16_t* mscal; size_t mscal_count; uint64_t hash; } ttt_texture_asset;
static const ttt_texture_profile ttt_texture_profiles[] = {
'''
    for p in config['profiles']:
        v = [int(p[k], 0) for k in ('crc', 'getter', 'pointer')] + [int(w, 0) for w in p['words']] + [int(p['stage'], 0)]
        text += ' {0x%08Xu,0x%08Xu,0x%08Xu,{0x%08Xu,0x%08Xu,0x%08Xu},0x%08Xu},\n' % tuple(v)
    text += '};\n'
    descriptors = []
    generated_assets = []
    values = set()
    common_values = set()
    for asset in config['assets']:
        actual_stage = asset['stage']
        stage = asset.get('id', actual_stage)
        source = japan if asset.get('source') == 'japan' else disc
        first = 186 if asset.get('source') == 'japan' else 189
        geometry, textures = source.file(first + actual_stage * 7), source.file(first - 1 + actual_stage * 7)
        pp = parts(geometry)
        check(pp is not None and len(pp) == 7, 'bad geometry pack')
        data = pp[4]
        check(hashlib.sha256(data).hexdigest() == asset['geometry_sha256'], 'background fingerprint mismatch')
        check(hashlib.sha256(textures).hexdigest() == asset['texture_pack_sha256'], 'texture pack fingerprint mismatch')
        mats, edits = materials(data), {}
        previous_original = set()
        previous_count = asset.get('previous_recipe_count', len(asset['recipes']))
        check(0 <= previous_count <= len(asset['recipes']), 'bad previous recipe count')
        for recipe_index, recipe in enumerate(asset['recipes']):
            for off, entry in recipe_edits(data, mats, recipe).items():
                check(off not in edits or edits[off] == entry, 'overlapping current recipes disagree')
                if recipe_index >= previous_count:
                    check(off not in edits, 'new recipe overlaps a previous recipe')
                    previous_original.add(off)
                edits[off] = entry
        for recipe in asset['legacy_recipes']:
            for off, entry in recipe_edits(data, mats, recipe).items():
                if off in edits:
                    check(edits[off][1] == entry[1] and edits[off][4] == entry[4], 'legacy/current source mismatch')
                    edits[off][3] = entry[2]
                else:
                    entry[3] = entry[2]
                    edits[off] = entry
        generated_assets.append((stage, sorted(edits.values()), previous_original))
        values.update(v for entry in edits.values() for v in entry[1:4])
        if asset.get('source') != 'japan':
            common_values.update(v for entry in edits.values() for v in entry[1:4])
        tex = sorted({p + 64 for p, _, _ in mats})
        mscal = [off for off in range(0, len(data) - 3, 4) if struct.unpack_from('<I', data, off)[0] == 0x15000000]
        check(struct.unpack_from('<I', data, 96)[0] == 0, 'unexpected source cache tag')
        for name, offsets in (('tex0_offsets', tex), ('mscal_offsets', mscal)):
            deltas = [(v - (offsets[i - 1] if i else 0)) // 4 for i, v in enumerate(offsets)]
            check(all(not (v & 3) for v in offsets) and all(0 <= v <= 65535 for v in deltas), 'offset delta overflow')
            text += 'static const uint16_t ttt_%s_%u[] = {\n' % (name, stage)
            for i in range(0, len(deltas), 24):
                text += ' ' + ','.join(str(v) + 'u' for v in deltas[i:i + 24]) + ',\n'
            if not deltas:
                text += ' 0u,\n'
            text += '};\n'
        h = 14695981039346656037
        for (word,) in struct.iter_unpack('<I', data):
            h = ((h ^ word) * 1099511628211) & 0xffffffffffffffff
        descriptors.append((actual_stage, stage, len(data), len(tex), len(mscal), h))
    # Preserve common-layout indices when adding the regional variants.
    dictionary = sorted(common_values) + sorted(values - common_values)
    check(len(dictionary) <= 8192, 'packed value dictionary overflow')
    indices = {v: i for i, v in enumerate(dictionary)}
    text += 'static const uint32_t ttt_texture_values[] = {\n'
    for i in range(0, len(dictionary), 8):
        text += ' ' + ','.join('0x%08Xu' % v for v in dictionary[i:i + 8]) + ',\n'
    text += '};\n'
    for stage, entries, previous_original in generated_assets:
        text += 'static const uint64_t ttt_edits_%u[] = {\n' % stage
        packed = []
        for off, original, detailed, legacy, kind in entries:
            check(not (off & 3) and off // 4 < (1 << 19) and kind <= 2, 'packed edit bounds')
            value = (off // 4) | (kind << 19) | (indices[original] << 21) | (indices[detailed] << 34) | (indices[legacy] << 47)
            if off in previous_original:
                value |= 1 << 60
            packed.append(value)
        for i in range(0, len(packed), 4):
            text += ' ' + ','.join('0x%015XULL' % v for v in packed[i:i + 4]) + ',\n'
        text += '};\n'
    text += 'static const ttt_texture_asset ttt_assets[] = {\n'
    for actual_stage, stage, size, nt, nm, h in descriptors:
        text += ' {%uu,%uu,ttt_edits_%u,TTT_N(ttt_edits_%u),ttt_texture_values,ttt_tex0_offsets_%u,%uu,ttt_mscal_offsets_%u,%uu,0x%016XULL},\n' % (actual_stage, size, stage, stage, stage, nt, stage, nm, h)
    return text + '};\n' + runtime + '\n#undef TTT_N\n#endif\n'


def main():
    here = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--disc', type=Path, required=True)
    parser.add_argument('--japan-disc', type=Path, required=True, help='owned Japan v1.20 BIN/ISO for the distinct sky layouts')
    parser.add_argument('--output', type=Path, default=here.parent / 'patch_manager/ttt/texture_detail.h')
    parser.add_argument('--check', action='store_true', help='check regeneration without writing')
    args = parser.parse_args()
    check(args.output.resolve() != args.disc.resolve(), 'output must not replace the input disc')
    config = json.loads((here / 'ttt_texture_detail_recipes.json').read_text())
    check(config['format'] == 2, 'unsupported recipe format')
    check(args.output.resolve() != args.japan_disc.resolve(), 'output must not replace the Japanese disc')
    with ExitStack() as stack:
        f = stack.enter_context(args.disc.open('rb'))
        data = stack.enter_context(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ))
        jf = stack.enter_context(args.japan_disc.open('rb'))
        jd = stack.enter_context(mmap.mmap(jf.fileno(), 0, access=mmap.ACCESS_READ))
        generated = generate(Disc(data, config['source_elf_sha256']), config, (here / 'ttt_texture_detail_runtime.h.in').read_text(), JapanDisc(jd, config['japan_elf_sha256']))
    if args.check:
        check(args.output.read_text() == generated, 'generated header differs')
        print('texture detail: exact disc-to-header regeneration passed')
    else:
        args.output.write_text(generated, encoding='utf-8', newline='\n')
        print(args.output)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, struct.error) as error:
        print('error:', error, file=sys.stderr)
        sys.exit(1)
