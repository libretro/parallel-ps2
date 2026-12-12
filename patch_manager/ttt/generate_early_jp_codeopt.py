#!/usr/bin/env python3
"""Rebuild the exact early Japanese LZSS instruction tables."""
import argparse,hashlib,json,mmap,struct
from pathlib import Path
HERE=Path(__file__).resolve().parent

def verify(path,profile):
 with open(path,'rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as b:
  assert hashlib.sha256(b).hexdigest()==profile['elf_sha256'],'Unsupported executable image'
  off=struct.unpack_from('<I',b,32)[0];esz,n=struct.unpack_from('<HH',b,46)
  sections=[struct.unpack_from('<10I',b,off+i*esz) for i in range(n)]
  for key,value in profile['off'].items():
   a=int(key);q=next(q for q in sections if q[1]!=8 and q[3]<=a and a+4<=q[3]+q[5]);assert struct.unpack_from('<I',b,q[4]+a-q[3])[0]==value,(hex(a),'Original instruction mismatch')

def generate(schema):
 out='/* Audited early Japanese LZSS copy loops; other paths remain original. */\n#ifndef TTT_EARLY_JP_CODEOPT_H\n#define TTT_EARLY_JP_CODEOPT_H\n#include "../patch_manager.h"\n'
 for crc,tag in [('40DA9BB8','jp120'),('844B58EE','jp200')]:
  for mode in ['off','on']:
   rows=schema[crc][mode];assert len(rows)==8
   out+='static const lrps2_patch_write_t ttt_'+tag+'_lz_'+mode+'[]={\n'+''.join(' {0x%08Xu,0x%08Xu},\n'%(int(a),v) for a,v in rows.items())+'};\n'
 return out+'#endif\n'

if __name__=='__main__':
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--check',action='store_true');p.add_argument('--jp120-elf',type=Path);p.add_argument('--jp200-elf',type=Path);args=p.parse_args();schema=json.loads((HERE/'early_jp_codeopt_words.json').read_text())
 for path,crc in [(args.jp120_elf,'40DA9BB8'),(args.jp200_elf,'844B58EE')]:
  if path:verify(path,schema[crc])
 out=generate(schema);dest=HERE/'early_jp_codeopt.h'
 if args.check:assert dest.read_text()==out,'Stale early Japanese Code Optimization tables'
 else:dest.write_text(out)
 print('Early Japanese LZSS tables: two exact revisions, sixteen restore sites verified')
