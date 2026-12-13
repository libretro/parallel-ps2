#!/usr/bin/env python3
"""What the x86 baseline flags buy the compiler, function by function.

Builds every shared (not multi-ISA tier) object of the static Makefile
twice from its real compile command: as configured (A) and with
-msse4.1 and -msse3 taken out, an SSE2 baseline (B). Both builds record
GCC's vectorizer report (-fopt-info-vec-optimized). Then reports

  - the sources that do not build at SSE2 (SSE4.1 intrinsics in shared
    code),
  - the loops and blocks vectorized in only one build,
  - per function: the SSE3/SSSE3/SSE4.1 instructions in A, and A's and
    B's instruction counts, for every function that has any or that
    grows by more than 15% (and 8 instructions) at SSE2,
  - per source, whether it calls such intrinsics or GS vectors itself
    ("explicit") or the compiler chose them ("compiler").

Run from the tree root; needs gcc and objdump. Work goes to OUT (default
/tmp/isa_codegen). Not a test: an investigation tool for moving the
baseline, to be re-run after each change.

  python3 tools/isa_codegen_survey.py [-j N] [--out DIR] [--top N]
"""
import argparse, collections, glob, json, os, re, shlex, subprocess, sys

SSE3 = {'addsubps', 'addsubpd', 'haddps', 'haddpd', 'hsubps', 'hsubpd', 'movddup', 'movshdup', 'movsldup', 'lddqu'}
SSSE3 = {'pshufb', 'palignr', 'pabsb', 'pabsw', 'pabsd', 'phaddw', 'phaddd', 'phaddsw', 'phsubw', 'phsubd',
         'phsubsw', 'psignb', 'psignw', 'psignd', 'pmaddubsw', 'pmulhrsw'}
SSE41 = {'blendps', 'blendpd', 'blendvps', 'blendvpd', 'pblendvb', 'pblendw', 'dpps', 'dppd', 'extractps',
         'insertps', 'pextrb', 'pextrd', 'pextrq', 'pinsrb', 'pinsrd', 'pinsrq', 'pmaxsb', 'pmaxsd', 'pmaxuw',
         'pmaxud', 'pminsb', 'pminsd', 'pminuw', 'pminud', 'pmuldq', 'pmulld', 'ptest', 'roundps', 'roundpd',
         'roundss', 'roundsd', 'packusdw', 'pcmpeqq', 'phminposuw', 'mpsadbw', 'movntdqa'}
INTRIN = re.compile(r'_mm_(blend_ps|blend_pd|blendv_ps|blendv_epi8|blend_epi16|insert_epi(8|32|64)|'
                    r'extract_epi(8|32|64)|extract_ps|insert_ps|(min|max)_ep(i8|i32|u16|u32)|shuffle_epi8|'
                    r'cvtep[iu](8|16|32)_epi(16|32|64)|testz_si128|testc_si128|round_(ps|ss|pd|sd)|floor_|ceil_|'
                    r'packus_epi32|mullo_epi32|mul_epi32|sign_epi|abs_epi|alignr_epi8|hadd_|hsub_|cmpeq_epi64|'
                    r'dp_ps|minpos_epu16|stream_load|maddubs|mulhrs)')


def isa_of(m):
    if m.startswith('pmovsx') or m.startswith('pmovzx') or m in SSE41:
        return 'sse4.1'
    if m in SSSE3:
        return 'ssse3'
    if m in SSE3:
        return 'sse3'
    return None


def jobs(out):
    cmds = subprocess.run(['make', '-n', '-B'], capture_output=True, text=True).stdout.split('\n')
    res, src_of = [], {}
    for c in cmds:
        if not re.search(r'(^|\s)-c(\s|$)', c) or 'MULTI_ISA_UNSHARED_COMPILATION' in c:
            continue
        m = re.search(r'-o ?(\S+\.o)', c)
        s = re.search(r'\s(\S+\.(c|cpp))(\s|$)', c)
        if not m:
            continue
        obj = m.group(1)
        if s:
            src_of[obj] = s.group(1)
        for v in ('A', 'B'):
            o = os.path.join(out, v, obj)
            cc = c.replace(m.group(0), '-o' + o)
            if v == 'B':
                cc = re.sub(r'(\s)-msse4\.1\b', r'\1', cc)
                cc = re.sub(r'(\s)-msse3\b', r'\1', cc)
            cc += ' -fopt-info-vec-optimized=%s.vec' % o
            res.append('mkdir -p %s && ( %s ) > %s.log 2>&1 || echo FAILED %s' % (
                shlex.quote(os.path.dirname(o)), cc, shlex.quote(o), obj))
    return res, src_of


def vec_sites(root):
    d = collections.defaultdict(set)
    for f in glob.glob(root + '/**/*.vec', recursive=True):
        for l in open(f, errors='replace'):
            m = re.match(r'(\S+?):(\d+):\d+: optimized: (.*)', l)
            if m:
                kind = 'loop' if 'loop vectorized' in m.group(3) else 'block'
                d[(os.path.normpath(m.group(1)), int(m.group(2)), kind)].add(m.group(3))
    return d


def funcs(obj):
    out = subprocess.run(['objdump', '-d', '--no-show-raw-insn', '-C', obj], capture_output=True, text=True).stdout
    fs, cur = {}, None
    for l in out.split('\n'):
        m = re.match(r'[0-9a-f]+ <(.*)>:$', l)
        if m:
            cur = m.group(1)
            fs[cur] = []
            continue
        m = re.match(r'\s+[0-9a-f]+:\s+(\S+)', l)
        if m and cur:
            fs[cur].append(m.group(1))
    return fs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-j', type=int, default=os.cpu_count() or 2)
    ap.add_argument('--out', default='/tmp/isa_codegen')
    ap.add_argument('--top', type=int, default=60)
    a = ap.parse_args()

    js, src_of = jobs(a.out)
    script = os.path.join(a.out, 'jobs.sh')
    os.makedirs(a.out, exist_ok=True)
    open(script, 'w').write('\n'.join(js) + '\n')
    print('building %d objects (%d sources x 2) ...' % (len(js), len(js) // 2), file=sys.stderr)
    r = subprocess.run('tr "\\n" "\\0" < %s | xargs -0 -P%d -I{} sh -c "{}"' % (shlex.quote(script), a.j),
                       shell=True, capture_output=True, text=True)
    failed = sorted(set(l.split()[1] for l in r.stdout.split('\n') if l.startswith('FAILED')))

    print('== sources that do not build at the SSE2 baseline')
    for f in failed:
        print('  ' + src_of.get(f, f))

    A, B = vec_sites(os.path.join(a.out, 'A')), vec_sites(os.path.join(a.out, 'B'))
    only_a = sorted(k for k in A if k not in B)
    only_b = sorted(k for k in B if k not in A)
    print('\n== vectorization sites: baseline %d, SSE2 %d; only at baseline %d, only at SSE2 %d'
          % (len(A), len(B), len(only_a), len(only_b)))
    for k in only_a:
        print('  baseline only: %s:%d (%s)' % k)
    for k in only_b:
        print('  SSE2 only:     %s:%d (%s)' % k)

    rows = []
    for obj_a in sorted(glob.glob(os.path.join(a.out, 'A', '**', '*.o'), recursive=True)):
        obj = os.path.relpath(obj_a, os.path.join(a.out, 'A'))
        obj_b = os.path.join(a.out, 'B', obj)
        fa = funcs(obj_a)
        fb = funcs(obj_b) if os.path.exists(obj_b) else None
        for name, ins in fa.items():
            hi = collections.Counter(x for x in (isa_of(i) for i in ins) if x)
            nb = len(fb[name]) if fb is not None and name in fb else None
            if hi or (nb is not None and nb > len(ins) * 1.15 and nb - len(ins) >= 8):
                rows.append((obj, name, len(ins), nb, dict(hi)))
    json.dump(rows, open(os.path.join(a.out, 'functions.json'), 'w'))

    explicit = {}
    for obj, s in src_of.items():
        t = open(s, errors='replace').read() if os.path.exists(s) else ''
        explicit[obj] = bool(INTRIN.search(t)) or 'gs_vector.h' in t or 'GSVector' in t
    print('\n== functions with SSE3+ instructions at the baseline, or >15%% bigger at SSE2: %d' % len(rows))
    print('   %-44s %-48s %6s %6s %-8s %s' % ('object', 'function', 'base', 'sse2', 'source', 'sse3+'))
    for obj, name, na, nb, hi in sorted(rows, key=lambda r: -(sum(r[4].values()) + max(0, (r[3] or 0) - r[2])))[:a.top]:
        print('   %-44s %-48s %6d %6s %-8s %s' % (obj[-44:], name[:48], na, nb if nb is not None else '-',
                                                  'explicit' if explicit.get(obj) else 'compiler', hi))
    print('\nfull per-function data: %s' % os.path.join(a.out, 'functions.json'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
