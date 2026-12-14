"""The core runs on any x86_64 CPU: only plain SSE2 (and SSE3 in C++, which
parallel-gs needs) outside the multi-ISA tiers. Disassembles every object
of a built core that is not a tier object and lists each function that
holds an SSSE3, SSE4.x, AVX or wider instruction. Functions built for a
wider CPU on purpose, behind a target attribute and a runtime CPU check,
say so in their name (..._avx2, ..._sse41, ..._vpclmul); the few that
cannot are listed in ALLOWED.

It fails on a fused multiply-add anywhere in the software renderer's or
the vertex trace's objects, of any tier. In a multi-ISA build it also
requires the sse4 tier's copy of each
function in TIERED, the ones SSE2 measurably slows in play.

usage: python3 scan.py <build dir>   (the repo root for the make build)"""
import os
import re
import subprocess
import sys

WIDER = set("""
pshufb palignr phaddw phaddd phaddsw phsubw phsubd phsubsw pabsb pabsw pabsd
pmaddubsw pmulhrsw psignb psignw psignd
blendpd blendps blendvpd blendvps dppd dpps extractps insertps movntdqa
mpsadbw packusdw pblendvb pblendw pcmpeqq pextrb pextrd pextrq phminposuw
pinsrb pinsrd pinsrq pmaxsb pmaxsd pmaxud pmaxuw pminsb pminsd pminud
pminuw pmovsxbd pmovsxbq pmovsxbw pmovsxdq pmovsxwd pmovsxwq pmovzxbd
pmovzxbq pmovzxbw pmovzxdq pmovzxwd pmovzxwq pmuldq pmulld ptest roundpd
roundps roundsd roundss pcmpgtq pcmpestri pcmpestrm pcmpistri pcmpistrm
crc32b crc32w crc32l crc32q""".split())

# Named functions built for a wider CPU on purpose
NAMED = re.compile(r"(ssse3|sse4|sse41|sse42|avx|pclmul|vpclmul)", re.I)
# libretro-common's, behind target attributes and chosen from the CPU at
# run time (encoding_deflate.c, encoding_crc32.c)
ALLOWED = {"rd_adler_blocks32", "rd_adler_blocks64", "crc_msb_tail"}

# Built per tier because SSE2 makes them measurably slower in play (each
# takes signed or rounding 16/32-bit min, max or multiply SSE2 lacks, on
# every call); a multi-ISA build must carry the sse4 tier's copy of each.
TIERED = ["ReverbUpsample", "ReverbDownsample", "gs_tc_target_add_dirty"]

# The software renderer and the vertex trace it draws by draw the same on
# every tier: no fused multiply-add in their objects, any tier (both build
# systems build them with -ffp-contract=off; MSVC by a pragma).
EXACT = re.compile(r"(Renderers/SW/|GSVertexTrace)")
FMA = re.compile(r"^vf(n?m(add|sub)|maddsub|msubadd)")

# Tier objects: the make build's foo.sse4.o, CMake's GS-sse4.dir/...
TIER_MAKE = re.compile(r"\.(sse4|avx|avx2)\.o$")
TIER_CMAKE = re.compile(r"-(sse4|avx|avx2)\.dir(/|$)")
SKIP_DIRS = {"tests", ".git"}


def objects(root):
	for dp, dn, fn in os.walk(root):
		dn[:] = [d for d in dn if d not in SKIP_DIRS]
		if TIER_CMAKE.search(dp):
			continue
		for f in fn:
			if f.endswith(".o") and not TIER_MAKE.search(f):
				yield os.path.join(dp, f)


def all_objects(root):
	for dp, dn, fn in os.walk(root):
		dn[:] = [d for d in dn if d not in SKIP_DIRS]
		for f in fn:
			if f.endswith(".o"):
				yield os.path.join(dp, f)


def scan(path):
	out = subprocess.run(["objdump", "-d", "--no-show-raw-insn", path],
		capture_output=True, text=True).stdout
	found = {}
	fn = "?"
	for line in out.splitlines():
		m = re.match(r"^[0-9a-f]+ <(.*)>:$", line)
		if m:
			fn = m.group(1)
			continue
		parts = line.split("\t")
		if len(parts) < 2:
			continue
		insn = parts[1].split(None, 1)
		if not insn:
			continue
		op = insn[0]
		args = insn[1] if len(insn) > 1 else ""
		if op in WIDER or (op.startswith("v") and re.search(r"%[xyz]mm|%k[0-7]", args)):
			found.setdefault(fn, set()).add(op)
	return found


def main():
	root = sys.argv[1]
	count = 0
	bad = 0
	for path in objects(root):
		count += 1
		for fn, ops in sorted(scan(path).items()):
			base = re.sub(r"[.\[].*$", "", fn)
			if NAMED.search(base) or base in ALLOWED:
				continue
			bad += 1
			print("FAIL: %s: %s uses %s" % (os.path.relpath(path, root), fn,
				" ".join(sorted(ops)[:8])))
	if count == 0:
		print("skip: no objects under %s (build the core first)" % root)
		return 0
	for path in all_objects(root):
		if not EXACT.search(path.replace(os.sep, "/")):
			continue
		out = subprocess.run(["objdump", "-d", "--no-show-raw-insn", path],
			capture_output=True, text=True).stdout
		fused = sum(1 for l in out.splitlines()
			if len(l.split("\t")) > 1 and l.split("\t")[1].split() and FMA.match(l.split("\t")[1].split()[0]))
		if fused:
			bad += 1
			print("FAIL: %s: %d fused multiply-adds (the software renderer must draw alike on every tier)"
				% (os.path.relpath(path, root), fused))
	tier_objs = [p for p in all_objects(root) if TIER_MAKE.search(p) or TIER_CMAKE.search(p)]
	if tier_objs:
		have = set()
		for p in tier_objs:
			out = subprocess.run(["nm", "--defined-only", p], capture_output=True, text=True).stdout
			have.update(l.split()[-1] for l in out.splitlines() if l.strip())
		for name in TIERED:
			if name + "_isa_sse4" not in have:
				bad += 1
				print("FAIL: %s is not built per tier (no %s_isa_sse4)" % (name, name))
	if bad:
		print("%d problem(s): see above" % bad)
		return 1
	print("ok: %d objects outside the tiers stay within SSE2" % count)
	return 0


sys.exit(main())
