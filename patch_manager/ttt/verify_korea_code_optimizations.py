#!/usr/bin/env python3
"""Verify Korean LZSS restore words and shared VU1 microcode against exact ELF."""
import argparse
import hashlib
import mmap
import struct
EXPECTED_SHA='1a22641fb8eeb603b3015dbe4eee77898e3f0476f54581cf7fcdd09610747ed8'
WORDS={3558652: 281018377, 3558672: 623443969, 3558676: 19271722, 3558680: 2695036928, 3558684: 339804154, 3558688: 614793217}
if __name__=='__main__':
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--elf',required=True);a=p.parse_args()
 with open(a.elf,'rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as b:
  assert hashlib.sha256(b).hexdigest()==EXPECTED_SHA,'Unsupported Korean executable'
  off=struct.unpack_from('<I',b,32)[0];esz,n,si=struct.unpack_from('<HHH',b,46)
  sh=[struct.unpack_from('<10I',b,off+i*esz) for i in range(n)]
  st=b[sh[si][4]:sh[si][4]+sh[si][5]]
  for address,word in WORDS.items():
   q=next(q for q in sh if q[1]!=8 and q[3]<=address and address+4<=q[3]+q[5])
   assert struct.unpack_from('<I',b,q[4]+address-q[3])[0]==word,hex(address)
  q=next(q for q in sh if st[q[0]:].split(b'\0')[0]==b'.vudata')
  assert q[5]==0x5910 and hashlib.sha256(b[q[4]:q[4]+q[5]]).hexdigest()=='cbd9fdcd3e23aed494ad8c7a8afc6f3c2d7bdb3dc8079b51281d3ff6b322ac36'
 print('Korean Code Optimizations: six exact restore words and shared VU1 microcode verified')
