#!/usr/bin/env python3
"""Finite Japan2 original sprite + assembled UI instruction test.

Only allocator, original final dispatcher and filter tail are host adapters.
No GS driver/raster execution, timing, 128-bit GPR or runtime neutrality claim.
All compiler/linker products use memfd; this script emits stdout only.
"""
import argparse, hashlib, json, os, signal, struct, subprocess
from pathlib import Path
M=(1<<64)-1

def s16(x):return (x&32767)-(x&32768)
def s32(x):return (x&0x7fffffff)-(x&0x80000000)
def elf_text(b):
 off=struct.unpack_from('<I',b,32)[0];esz,n,si=struct.unpack_from('<HHH',b,46)
 sh=[struct.unpack_from('<10I',b,off+i*esz) for i in range(n)]
 names=b[sh[si][4]:sh[si][4]+sh[si][5]]
 return sh,names

def assembled(source):
 fds=[]
 try:
  obj=os.memfd_create('jp-vs-object');fds.append(obj)
  elf=os.memfd_create('jp-vs-elf');fds.append(elf)
  for args in [['mipsel-linux-gnu-as','-march=r5900','-o',f'/proc/self/fd/{obj}',str(source)],['mipsel-linux-gnu-ld','-e','_start','-Ttext=0xf0000','-o',f'/proc/self/fd/{elf}',f'/proc/self/fd/{obj}']]:
   p=subprocess.run(args,pass_fds=tuple(fds),capture_output=True,timeout=5)
   assert p.returncode==0 and not p.stderr,(args,p.stderr)
  size=os.fstat(elf).st_size;assert 0<size<=1048576
  os.lseek(elf,0,0);b=os.read(elf,size);assert len(b)==size
  sh,names=elf_text(b);t=next(x for x in sh if names[x[0]:].split(b'\0')[0]==b'.text')
  image=b[t[4]:t[4]+t[5]];assert len(image)<=0x800
  return image+bytes(0x800-len(image))
 finally:
  for fd in fds:os.close(fd)

class CPU:
 def __init__(self,image,helper,seed,failmask=0):
  self.mem={};self.writes=[];self.packet=0x6e0000;self.cursor=self.packet;self.engine=0x89a700
  self.r=[((0x12340000+seed+i)<<32)|(0xabcd0000+seed+i) for i in range(32)]
  self.r[0]=0;self.r[29]=0x7f0000;self.r[31]=0x4815a4;self.saved=self.r[:]
  self.pc=0xf0740;self.lo=0;self.hi=0;self.before=[];self.after=[];self.allocs=0;self.failmask=failmask;self.packet_indices=[]
  self.load(0xf0000,image);self.load(0x4995c0,helper)
  self.load(0x456b18,struct.pack('<2I',0x0803c1f0,0x00802825))
  self.load(0xfde88,struct.pack('<I',4));self.load(self.engine+0x48,struct.pack('<I',self.cursor))
  self.load(self.packet,bytes([0xcc])*256)
 def load(self,a,b):
  for i,v in enumerate(b):self.mem[a+i]=v
 def bytes(self,a,n):return bytes(self.mem.get(a+i,0) for i in range(n))
 def read(self,a,n):return int.from_bytes(self.bytes(a&0x1fffffff,n),'little')
 def write(self,a,v,n):
  a&=0x1fffffff
  assert (0x7eff70<=a and a+n<=0x7f0000) or (self.packet<=a and a+n<=self.packet+192),(hex(a),n)
  self.load(a,(v&((1<<(8*n))-1)).to_bytes(n,'little'));self.writes.append((a,n))
 def step(self,w):
  r=self.r;op=w>>26;rs=w>>21&31;rt=w>>16&31;rd=w>>11&31;sa=w>>6&31;fn=w&63;a=(r[rs]+s16(w))&0xffffffff
  if w==0:pass
  elif op==0:
   if fn==0:r[rd]=s32((r[rt]<<sa)&0xffffffff)&M
   elif fn==2:r[rd]=(r[rt]&0xffffffff)>>sa
   elif fn==3:r[rd]=(s32(r[rt]&0xffffffff)>>sa)&M
   elif fn==6:r[rd]=(r[rt]&0xffffffff)>>(r[rs]&31)
   elif fn==10:
    if r[rt]==0:r[rd]=r[rs]
   elif fn==16:r[rd]=self.hi
   elif fn==17:self.hi=r[rs]
   elif fn==18:r[rd]=self.lo
   elif fn==25:self.lo=(r[rs]&0xffffffff)*(r[rt]&0xffffffff)
   elif fn==33:r[rd]=s32((r[rs]+r[rt])&0xffffffff)&M
   elif fn==35:r[rd]=s32((r[rs]-r[rt])&0xffffffff)&M
   elif fn==36:r[rd]=r[rs]&r[rt]
   elif fn==37:r[rd]=r[rs]|r[rt]
   elif fn==43:r[rd]=int(r[rs]<r[rt])
   elif fn==45:r[rd]=(r[rs]+r[rt])&M
   elif fn==56:r[rd]=(r[rt]<<sa)&M
   elif fn==58:r[rd]=r[rt]>>sa
   elif fn==60:r[rd]=(r[rt]<<(sa+32))&M
   elif fn==62:r[rd]=r[rt]>>(sa+32)
   else:raise AssertionError(('special',hex(self.pc),hex(w)))
  elif op==9:r[rt]=s32(a)&M
  elif op==11:r[rt]=int(r[rs]<(s16(w)&M))
  elif op==12:r[rt]=r[rs]&(w&65535)
  elif op==13:r[rt]=r[rs]|(w&65535)
  elif op==15:r[rt]=s32((w&65535)<<16)&M
  elif op==25:r[rt]=(r[rs]+s16(w))&M
  elif op==35:r[rt]=s32(self.read(a,4))&M
  elif op in [36,37,55]:r[rt]=self.read(a,{36:1,37:2,55:8}[op])
  elif op in [40,41,43,63]:self.write(a,r[rt],{40:1,41:2,43:4,63:8}[op])
  else:raise AssertionError(('opcode',hex(self.pc),hex(w)))
  r[0]=0
 def run(self):
  for count in range(20000):
   if self.pc==0x456a30:
    self.allocs+=1;self.r[2]=0 if self.failmask&(1<<(self.allocs-1)) else self.cursor;self.pc=self.r[31];continue
   if self.pc==0x456b18:
    end=self.r[4];assert end==self.cursor+96
    self.before.append(self.bytes(self.cursor,96));self.packet_indices.append(self.allocs-1)
   if self.pc==0x456b20:
    assert self.r[4]==self.r[5]==self.cursor+96
    assert self.r[29]==0x7f0000-16-64
    self.after.append(self.bytes(self.cursor,96));self.cursor+=96
    self.load(self.engine+0x48,struct.pack('<I',self.cursor))
    self.r[29]+=64;self.pc=self.r[31];continue
   if self.pc==0x48ab80:
    assert self.r[4:6]==[1,1] and self.allocs==2
    assert self.r[29]==self.saved[29] and self.r[31]==self.saved[31]
    assert all(self.r[i]==self.saved[i] for i in list(range(16,24))+[26,27,28,30])
    return count
   assert (0xf0000<=self.pc<0xf0800) or (0x4995c0<=self.pc<0x499764) or self.pc in [0x456b18,0x456b1c],('unmodeled instruction fetch',hex(self.pc))
   w=self.read(self.pc,4);op=w>>26;rs=w>>21&31;rt=w>>16&31
   if op in [2,3,4,5] or (op==0 and w&63==8):
    if op==0:target=self.r[rs]
    elif op in [2,3]:target=(w&0x3ffffff)*4
    else:target=self.pc+4+s16(w)*4 if (self.r[rs]==self.r[rt])==(op==4) else self.pc+8
    if op==3:self.r[31]=self.pc+8
    self.step(self.read(self.pc+4,4));self.pc=target
   else:self.step(w);self.pc+=4
  raise AssertionError('step bound')

def check(cpu,allowmissing=False):
 assert len(cpu.before)==len(cpu.after)==2-cpu.failmask.bit_count()
 assert allowmissing or cpu.failmask==0
 rows=[0]*480
 for i,before,after in zip(cpu.packet_indices,cpu.before,cpu.after):
  assert struct.unpack_from('<Q',before,0)[0]==0x5123400000008001
  assert struct.unpack_from('<Q',before,8)[0]==0x441ee
  # PACKED RGBA at48: original helper must emit opaque black.
  assert struct.unpack_from('<4I',after,48)==(0,0,0,128)
  expected=bytearray(before)
  for off in [68,84]:
   y=struct.unpack_from('<H',before,off)[0]
   struct.pack_into('<H',expected,off,(2*y-32768)&65535)
  assert after==expected,'collateral packet modification'
  x0,y0=struct.unpack_from('<H2xH',after,64);x1,y1=struct.unpack_from('<H2xH',after,80)
  assert (x0-0x6c00,x1-0x6c00)==(0,640*16)
  y0=(y0-0x7100)//16;y1=(y1-0x7100)//16
  assert (y0,y1)==[(0,16),(464,480)][i]
  for y in range(y0,y1):rows[y]+=1
 assert rows==([0 if cpu.failmask&1 else 1]*16+[0]*448+[0 if cpu.failmask&2 else 1]*16)
 assert cpu.bytes(cpu.packet+192,64)==bytes([0xcc])*64

def main():
 ap=argparse.ArgumentParser();ap.add_argument('elf',nargs='?',type=Path);args=ap.parse_args()
 signal.alarm(20);root=Path(__file__).resolve().parents[2]
 spec=next(x for x in json.loads((root/'patch_manager/ttt/early_japan_display_words.json').read_text())['profiles'] if x['crc']=='844B58EE')
 source=root/spec['ui_source'];assert hashlib.sha256(source.read_bytes()).hexdigest()==spec['ui_sha256']
 # CI reconstructs the exact generated UI words and original helper from
 # the guarded schema. An optional retail ELF additionally checks source
 # provenance and independent assembler output without storing either.
 image=bytearray(0x800)
 for a,old,new in spec['words']:
  address=int(a,16)
  if 0xf0000<=address<0xf0800:struct.pack_into('<I',image,address-0xf0000,int(new,16))
 image=bytes(image)
 guards={int(a,16):int(v,16) for a,v in spec['abi_guards']}
 helper=b''.join(struct.pack('<I',guards[a]) for a in range(0x4995c0,0x499764,4))
 assert hashlib.sha256(helper).hexdigest()=='6c88d6d40e5cca9465fc88d6cdcb5b21798d34bfe14197d01b288506afde66a6'
 if args.elf:
  b=args.elf.read_bytes();assert hashlib.sha256(b).hexdigest()==spec['elf_sha256']
  sh,_=elf_text(b)
  def read(a,n):
   q=next(x for x in sh if x[1]!=8 and x[3]<=a and a+n<=x[3]+x[5]);return b[q[4]+a-q[3]:q[4]+a-q[3]+n]
  for a,v in guards.items():assert struct.unpack('<I',read(a,4))[0]==v,hex(a)
  assert helper==read(0x4995c0,0x1a4) and image==assembled(source)
 steps=[]
 for seed in range(16):
  cpu=CPU(image,helper,seed);steps.append(cpu.run());check(cpu)
 for mask in [1,2,3]:
  cpu=CPU(image,helper,1,mask);cpu.run();check(cpu,True)
 rejected=[]
 for name,offset,word in [('top gap',0x74c,0x2405fff9),('height gap',0x754,0x24070007),('wrong helper',0x75c,0x0c12650e),('wrong tail',0x78c,0x08122ab4),('wrong alpha',0x760,0x24090081),('lost save',0x744,0)]:
  bad=bytearray(image);struct.pack_into('<I',bad,offset,word)
  try:
   cpu=CPU(bytes(bad),helper,1);cpu.run();check(cpu)
  except AssertionError:rejected.append(name)
  else:raise AssertionError('surviving instruction corruption: '+name)
 print(json.dumps({'result':'PASS','original_sprite_and_UI_cases':16,'allocator_failure_cases':3,'max_steps':max(steps),'instruction_corruption_controls_rejected':rejected,'compiled_mutants':False,'source_sha256':spec['ui_sha256'],'image_sha256':hashlib.sha256(image).hexdigest(),'helper_sha256':hashlib.sha256(helper).hexdigest(),'persistent_outputs':'none','adapters':['packet allocator','final context dispatcher','filter tail'],'limits':'No GS raster/driver, SCISSOR state, runtime, timing, or upper128-bit ABI proof.'},indent=2))
if __name__=='__main__':main()
