# Cuts RenderRuns' run loop (from saving the config to the last restore)
# out of a GSRendererHW.cpp, for runs.cpp to compile against a fake device.
import sys, re
src = open(sys.argv[1]).read()
a = src.index('\tmemcpy(&m_runs_conf, &m_conf, sizeof(m_runs_conf));', src.index('void GSRendererHW::RenderRuns()'))
b = src.index('\tg_gs_device->Recycle(own_copy);', a)
sys.stdout.write(src[a:b])
