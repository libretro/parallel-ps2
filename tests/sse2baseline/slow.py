"""The core outside its multi-ISA tiers is built for SSE2, where a few
gs_vector.h helpers are a loop or six or more instructions instead of one
(GS_VEC_SLOW_ON_SSE2 there). This compiles every shared C source of the
core that reaches gs_vector.h as the shared build does, for SSE2 and with
GS_VEC_SLOW_CHECK, which turns each of those helpers into a deprecated
function, and fails on any use.

usage: python3 slow.py <repo root>"""
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

root = sys.argv[1]
INCDIRS = [".", "pcsx2", "pcsx2/x86", "common", "common/include", "libretro",
	"libretro/libretro-common/include", "3rdparty", "3rdparty/include",
	"3rdparty/glad/include", "3rdparty/vulkan-headers/include",
	"pcsx2/GS/parallel-gs/Granite/util", "pcsx2/GS/parallel-gs/Granite/vulkan",
	"pcsx2/GS/parallel-gs/Granite/application/global", "pcsx2/GS/parallel-gs/gs"]
DEFS = ["-D__LIBRETRO__", "-DMULTI_ISA_SHARED_COMPILATION", "-DGS_VEC_SLOW_CHECK",
	"-DHAVE_HW", "-DHAVE_OPENGL", "-DENABLE_OPENGL", "-DHAVE_VULKAN", "-DENABLE_VULKAN",
	"-DHAVE_PARALLEL_GS", "-DHAVE_THREADS", "-D_GNU_SOURCE"]


def read(path):
	with open(path, errors="replace") as f:
		return f.read()


def make_list(name):
	text = read(os.path.join(root, "Makefile"))
	m = re.search(name + r"\s*:=\s*\\\n((?:[^\n]*\\\n)*[^\n]*)", text)
	return {p.replace("$(LRPS2_DIR)", "pcsx2") for p in re.findall(r"\S+\.c", m.group(1))}


INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
cache = {}


def includes(path):
	if path not in cache:
		out = []
		for inc in INCLUDE.findall(read(path)):
			for base in [os.path.dirname(path)] + [os.path.join(root, d) for d in INCDIRS]:
				cand = os.path.normpath(os.path.join(base, inc))
				if os.path.isfile(cand):
					out.append(cand)
					break
		cache[path] = out
	return cache[path]


def reaches(path, target, seen):
	if path in seen:
		return False
	seen.add(path)
	for inc in includes(path):
		if inc == target or reaches(inc, target, seen):
			return True
	return False


def main():
	target = os.path.normpath(os.path.join(root, "pcsx2/GS/gs_vector.h"))
	shared = sorted(set(re.findall(r"\$\(LRPS2_DIR\)/([\w/.-]+\.c)",
		read(os.path.join(root, "Makefile.common")))))
	tiers = make_list("MULTI_ISA_UNSHARED_SRC_C")
	files = []
	for rel in shared:
		rel = "pcsx2/" + rel
		path = os.path.join(root, rel)
		if rel in tiers or not os.path.isfile(path):
			continue
		if reaches(path, target, set()):
			files.append(rel)
	cmd = [os.environ.get("CC", "cc"), "-std=gnu99", "-fsyntax-only", "-msse", "-msse2",
		"-mno-sse3", "-Werror=deprecated-declarations"]
	cmd += DEFS + ["-I" + os.path.join(root, d) for d in INCDIRS]

	def run(rel):
		p = subprocess.run(cmd + [os.path.join(root, rel)], capture_output=True, text=True)
		return rel, p.returncode, p.stderr

	failed = 0
	with ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as ex:
		for rel, rc, err in ex.map(run, files):
			if rc:
				failed += 1
				lines = [l for l in err.splitlines() if "error" in l][:4]
				print("FAIL: %s\n  %s" % (rel, "\n  ".join(lines)))
	if failed:
		print("%d shared source(s) use a helper that is slow on SSE2" % failed)
		return 1
	print("ok: %d shared sources reach gs_vector.h and keep its slow-on-SSE2 helpers out" % len(files))
	return 0


sys.exit(main())
