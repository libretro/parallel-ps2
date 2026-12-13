from pathlib import Path
import sys, re
s=Path(sys.argv[1]).read_text()
a=s.index('    if (shared_large_access_count > 1u) {')
b=s.index('    for (uint i = 0; i < shared_large_access_count; i++)',a)
block=s[a:b]
assert 'atomicOr(shared_duplicate_mask' in block
shared='\n'.join(re.findall(r'^shared .*?;',s,re.M))
init=re.search(r'    if \(gl_LocalInvocationIndex < 8u\) shared_duplicate_mask\[gl_LocalInvocationIndex\] = 0u;\s*barrier\(\);',s).group()
guard=re.search(r'        if \(\(shared_duplicate_mask\[i >> 5\].*continue;',s).group()
Path(sys.argv[2]).write_text("""#version 450
layout(local_size_x=256) in;
layout(set=0,binding=0,std430) readonly buffer Input { uint words[]; } inputs;
layout(set=0,binding=1,std430) writeonly buffer Output { uint keep[]; } outputs;
"""+shared+"""
void main() {
 uint lane=gl_LocalInvocationIndex, base=gl_WorkGroupID.x*1281u;
 if (lane==0u) shared_large_access_count=inputs.words[base];
"""+init+"""
 uint at=base+1u+lane*5u;
 shared_tex_index[lane]=inputs.words[at];
 shared_tex_lo[lane]=ivec2(int(inputs.words[at+1u]),int(inputs.words[at+2u]));
 shared_tex_hi[lane]=ivec2(int(inputs.words[at+3u]),int(inputs.words[at+4u]));
 barrier();
"""+block+"""
 outputs.keep[gl_WorkGroupID.x*256u+lane]=0u;
 for (uint i=lane;i<shared_large_access_count;i+=256u) {
"""+guard+"""
  outputs.keep[gl_WorkGroupID.x*256u+lane]=1u;
 }
}
""")
