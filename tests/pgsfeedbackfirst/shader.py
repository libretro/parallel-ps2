from pathlib import Path
import sys, struct
if sys.argv[1] == "--check":
 data=Path(sys.argv[2]).read_bytes(); words=struct.unpack("<%dI"%(len(data)//4),data)
 assert words[0]==0x07230203
 i=5
 while i<len(words):
  size=words[i]>>16; opcode=words[i]&65535
  assert size and i+size<=len(words)
  if opcode==229: raise SystemExit("pgsfeedbackfirst: redundant flag atomic exchange returned")
  i+=size
 print("pgsfeedbackfirst: allocator has no atomic exchange")
 raise SystemExit(0)
s=Path(sys.argv[1]).read_text()
a=s.index('layout(buffer_reference, buffer_reference_align = 16, std430) buffer IndirectDispatch')
b=s.index('const uint ENABLED_BIT',a)
refs=s[a:b]
a=s.index('void allocate_block(');b=s.index('spirv_instruction(',a);function=s[a:b]
Path(sys.argv[2]).write_text("""#version 450
#extension GL_EXT_buffer_reference : require
"""+refs+"""
struct Context { IndirectDispatch dispatch_va; WorkGroupBuffer workgroup_va; BitMaskBuffer bitmask_va; uint stride; uint layers; };
layout(set=0,binding=0,std430) readonly buffer Contexts { Context data[]; } contexts;
layout(set=0,binding=1,std430) readonly buffer Requests { uint blocks[]; } requests;
layout(local_size_x=256) in;
"""+function+"""
void main() {
 uint c=gl_WorkGroupID.x/8u;
 uint index=(gl_WorkGroupID.x%8u)*256u+gl_LocalInvocationIndex;
 uint block=requests.blocks[c*2048u+index];
 Context t=contexts.data[c];
 if (block!=0xffffffffu) allocate_block(t.dispatch_va,t.workgroup_va,t.bitmask_va,uvec2(block%32u,block/32u),t.stride,t.layers);
}
""")
