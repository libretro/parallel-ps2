"""Synthetic depth-bank rendering, state ownership and pipeline controls."""
import argparse
import hashlib
import json
import mmap
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess

MIB4 = 4194304
CASES = ('depth_bank32', 'depth_bank24', 'depth_bank16s',
         'depth_bank_reverse', 'depth_bank_loop')


def inspect_state(path, size, case):
    with path.open('rb') as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        header = 8 if size == 8 else 4
        signature = struct.pack('<II', 9, 2 * MIB4) if size == 8 else struct.pack('<IQQ', 8, 0, 1)
        candidates, start = [], 0
        while True:
            start = data.find(signature, start)
            if start < 0:
                break
            if start + header + 208 <= len(data) and struct.unpack_from('<Q', data, start + header + 200)[0] == 65536:
                candidates.append(start)
            start += 1
        assert len(candidates) == 1, candidates
        blob = candidates[0]
        # Fifteen global registers, two contexts, vertex/dummy/transfer fields.
        vm = blob + header + 360
        assert vm + size * MIB4 // 4 <= len(data)
        if case != 'depth_bank_loop':
            raw = struct.unpack_from('<Q', data, blob + header + 208)[0]
            assert raw & 512 == (0 if case == 'depth_bank_reverse' else 512)
        unit = 2 if case == 'depth_bank16s' else 4
        marker = struct.pack('<H', 0x3456) if unit == 2 else struct.pack(
            '<I', 0xab123456 if case == 'depth_bank24' else 0x123456)
        def count(lo, hi):
            total, pos = 0, lo
            while True:
                pos = data.find(marker, pos, hi)
                if pos < 0:
                    return total
                total += (pos - vm) % unit == 0
                pos += 1
        counts = (count(vm, vm + MIB4), count(vm + MIB4, vm + 2 * MIB4) if size == 8 else 0)
        assert counts == ((32, 32) if size == 8 else (64, 0)), (case, counts)
        view = memoryview(data)[vm:vm + size * MIB4 // 4]
        digest = hashlib.sha256(view).hexdigest()
        view.release()
        return counts, digest


def main():
    parser = argparse.ArgumentParser()
    for arg in ('bios_tool', 'frontend', 'core8', 'scratch'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--core4', type=Path)
    parser.add_argument('--report', type=Path)
    parser.add_argument('--high-res-only', action='store_true')
    args = parser.parse_args()
    args.scratch.mkdir(parents=True, exist_ok=True)
    results = []
    def run(size, case, control='cold', cache=None, load=None, options=None):
        out = args.scratch / ('%s-%s-%s' % (size, case, control))
        out.mkdir()
        bios, state = out / 'synthetic.bin', out / 'state.bin'
        subprocess.run([str(args.bios_tool), '--bios', str(bios), case], check=True, stdout=subprocess.DEVNULL)
        if cache:
            dest = out / 'pcsx2/cache'
            dest.mkdir(parents=True)
            data = (cache / 'pcsx2/cache' / 'pgs_pipelines.bin').read_bytes()
            if control == 'list-only':
                # the driver's cache cut off: its size, the header's last word, 0
                nb = struct.unpack_from('<I', data, 28)[0]
                data = data[:len(data) - nb]
                data = data[:28] + b'\0\0\0\0' + data[32:]
            (dest / 'pgs_pipelines.bin').write_bytes(data)
        env = os.environ.copy()
        env.update(VN_RENDERER='paraLLEl-GS', VN_FRAMES='120', VN_HASH_IMAGE='1', VN_HASH_RGB='1',
                   VN_EXPECT_RUN='78563412', VN_COUNT_PIPELINES='1', VN_COUNT_ALLOCS='1', VN_VERBOSE='1',
                   LRPS2_BIOS=str(bios), VN_DUMP_STATE=str(state))
        if load:
            env['VN_LOAD_STATE'] = str(load)
        if options:
            env['VN_OPTIONS'] = options
        with (out / 'run.log').open('wb') as log:
            done = subprocess.run([str(args.frontend), str(args.core8 if size == 8 else args.core4), str(out), 'v2'],
                                  env=env, stdout=log, stderr=subprocess.STDOUT)
        text = (out / 'run.log').read_text(errors='replace')
        if done.returncode:
            raise AssertionError(text[-5000:])
        assert 'pipelines: 0 built on the frame' in text
        assert 'graphics pipelines: 0 built on the frame' in text
        assert 'render passes: 0 made while the frames ran' in text
        assert 'a state saved straight after its load is the same' in text
        if 'allocations:' in text:
            assert 'allocations: 0 by the core during play' in text
            assert 'allocations: 0 by the build-ahead threads' in text
        counts, digest = inspect_state(state, size, case)
        def number(pattern):
            found = re.search(pattern, text)
            assert found, pattern
            return int(found[1])
        fallback = re.search(r'Shading: (\d+) dispatches drawn with the dynamic ubershader', text)
        record = dict(size=size, case=case, control=control, banks=counts, vram_sha256=digest,
                      frame_pipelines=0, compute_ahead=number(r'pipelines: 0 built on the frame.*?, (\d+) on compile threads'),
                      graphics_ahead=number(r'graphics pipelines: 0 built on the frame.*?, (\d+) on compile threads'),
                      handed_over=number(r'Pipeline handovers: (\d+) results'),
                      sibling_dispatches=int(fallback[1]) if fallback else 0)
        results.append(record)
        print('pgs8:', size, case, control, counts, 'handover', record['handed_over'], flush=True)
        return out, record
    if not args.high_res_only:
        for size in (8, 4) if args.core4 else (8,):
            for case in CASES:
                run(size, case)
        cold = args.scratch / '8-depth_bank32-cold'
        expected = next(x for x in results if x['size'] == 8 and x['case'] == 'depth_bank32')
        for control in ('list-only', 'warm'):
            _, result = run(8, 'depth_bank32', control, cache=cold)
            assert result['vram_sha256'] == expected['vram_sha256']
        _, result = run(8, 'depth_bank32', 'fresh-state', load=cold / 'state.bin')
        assert result['vram_sha256'] == expected['vram_sha256']
    for label, options in (
            ('hires2x', 'pcsx2_pgs_ssaa=4x SSAA (ordered, can high-res);pcsx2_pgs_high_res_scanout=enabled'),
            ('hires4x', 'pcsx2_pgs_ssaa=16x SSAA (ordered, can high-res 4x);pcsx2_pgs_high_res_scanout=enabled (4x)')):
        for case in ('depth_bank_loop', 'depth_bank16s'):
            run(8, case, label, options=options)
    if args.report:
        args.report.write_text(json.dumps(results, indent=2) + '\n')
    print('pgs8: bank rendering, state round trips and pipeline controls pass')


if __name__ == '__main__':
    main()
