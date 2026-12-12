#!/usr/bin/env python3
"""Rebuild the exact early Japanese RSPU2DRV relocation/import profile from its IRX."""
import argparse
import hashlib
import mmap
from pathlib import Path
import struct
EXPECTED_SHAS={'120':'79736c96bce8e732a692e10085c074e0fbc2cd82ed39a3bef3b345f94c355266','200':'2d8c30d0226eca2b67f035bd168ccbd0800d698a6f327c53eb6ccd800313363f'}
def generate(path,version):
 with open(path,'rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as b:
  assert hashlib.sha256(b).hexdigest()==EXPECTED_SHAS[version],'Unsupported early Japanese driver image'
  off=struct.unpack_from('<I',b,32)[0];esz,n,si=struct.unpack_from('<HHH',b,46);sh=[struct.unpack_from('<10I',b,off+i*esz) for i in range(n)];st=b[sh[si][4]:sh[si][4]+sh[si][5]];sec={st[q[0]:].split(b'\0')[0].decode():q for q in sh};image=bytearray(max(q[3]+q[5] for q in sh if q[2]&2));arrays={k:[] for k in ['hi','lo','j26','r32','imports','stubs']};pending={}
  for q in sh:
   if q[2]&2 and q[1]!=8:image[q[3]:q[3]+q[5]]=b[q[4]:q[4]+q[5]]
  for q in sh:
   if q[1]!=9:continue
   target=sh[q[7]]
   if not target[2]&2:continue
   for a,info in struct.iter_unpack('<II',b[q[4]:q[4]+q[5]]):
    t=info&255;sym=info>>8
    if t==5:pending.setdefault(sym,[]).append(a)
    elif t==6:
     for high in pending.pop(sym,[]):arrays['hi'].append((high<<16)|a)
     arrays['lo'].append(a)
    elif t==4:arrays['j26'].append(a)
    elif t==2:
     if a<sec['.data'][3]:arrays['r32'].append(a)
    elif t not in [0]:raise Exception((t,hex(a)))
  assert not any(pending.values())
  for a in range(0,sec['.text'][5],4):
   if struct.unpack_from('<I',image,a)[0]!=0x41e00000:continue
   arrays['imports'].append(a);p=a+20
   while struct.unpack_from('<II',image,p)!=(0,0):
    assert struct.unpack_from('<I',image,p)[0]==0x03e00008,hex(p);arrays['stubs'].append(p);p+=8
  for v in arrays.values():v[:]=sorted(set(v))
  size=sec['.rodata'][3]+sec['.rodata'][5]
  canon=bytearray(image[:size])
  for a in arrays['imports']:struct.pack_into('<I',canon,a+4,0);struct.pack_into('<I',canon,a+8,struct.unpack_from('<I',canon,a+8)[0]&65535)
  h=14695981039346656037
  for (x,) in struct.iter_unpack('<I',canon):h=((h^x)*1099511628211)&((1<<64)-1)
  ih=14695981039346656037
  for i in range(len(b)):ih=((ih^b[i])*1099511628211)&((1<<64)-1)
  return dict(size=size,hash=h,image_hash=ih,arrays=arrays)

if __name__=='__main__':
 parser=argparse.ArgumentParser(description=__doc__)
 parser.add_argument('--irx',required=True,type=Path)
 parser.add_argument('--version',required=True,choices=('120','200'))
 parser.add_argument('--check',action='store_true')
 args=parser.parse_args();k=generate(args.irx,args.version);tag='jp'+args.version
 text_size=0xbb80 if args.version=='120' else 0xbb90
 out='/* Audited early Japanese RSPU2DRV relocation/import profile. */\n#ifndef TTT_FASTIO_'+tag.upper()+'_H\n#define TTT_FASTIO_'+tag.upper()+'_H\n#include "fast_io.h"\n'
 for name,values in k['arrays'].items():
  out+='static const '+('uint32_t' if name=='hi' else 'uint16_t')+' ttt_'+tag+'_fastio_'+name+'[]={\n'
  for i in range(0,len(values),8):out+=' '+','.join('0x%xu'%v for v in values[i:i+8])+',\n'
  out+='};\n'
 out+='static const TttFastIOProfile ttt_'+tag+'_fastio_profile={0x%xu,0x%xu,0x%xu,0x%xULL,\n'%(k['size'],k['arrays']['imports'][0],text_size,k['hash'])
 out+=',\n'.join(' ttt_%s_fastio_%s,sizeof(ttt_%s_fastio_%s)/sizeof(ttt_%s_fastio_%s[0])'%(tag,name,tag,name,tag,name) for name in k['arrays'])+'};\n#endif\n'
 path=Path(__file__).with_name('fast_io_'+tag+'_profile.h')
 if args.check:assert path.read_text()==out,'Stale early Japanese Fast I/O profile'
 else:path.write_text(out)
 print('Early Japanese '+args.version+' driver profile: exact image, relocation/import tables and hash verified')
