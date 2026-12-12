#!/usr/bin/env python3
"""Verify native Korean progressive restore words against the exact ELF."""
import argparse,hashlib,mmap,struct
EXPECTED_SHA='1a22641fb8eeb603b3015dbe4eee77898e3f0476f54581cf7fcdd09610747ed8'
WORDS={3780840: 604307457, 3780844: 604372994, 3781260: 604438752, 3781312: 604438752, 3781336: 604438752, 3783108: 604176524, 3799500: 604438752, 3800552: 143616, 3800624: 149760, 3800672: 21106721, 3800676: 604176408, 3801024: 278921219, 3803228: 3697410048, 3803232: 136058, 3803744: 273743869, 4172116: 346292265, 4172140: 637667839, 4172240: 642056217, 4172280: 1692598908}
if __name__=='__main__':
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--elf',required=True);a=p.parse_args()
 with open(a.elf,'rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as b:
  assert hashlib.sha256(b).hexdigest()==EXPECTED_SHA,'Unsupported Korean executable'
  off=struct.unpack_from('<I',b,32)[0];esz,n=struct.unpack_from('<HH',b,46)
  sh=[struct.unpack_from('<10I',b,off+i*esz) for i in range(n)]
  for address,word in WORDS.items():
   q=next(q for q in sh if q[1]!=8 and q[3]<=address and address+4<=q[3]+q[5])
   assert struct.unpack_from('<I',b,q[4]+address-q[3])[0]==word,hex(address)
 print('Korean native progressive: nineteen exact restore words verified')
