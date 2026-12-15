#!/usr/bin/env python3
from pathlib import Path
import subprocess,json,re,struct,hashlib
import argparse,tempfile
parser=argparse.ArgumentParser(description='Rebuild both verified early Japanese R5900 FPS images; requires mipsel-linux-gnu tools.')
parser.add_argument('--build-dir',type=Path,required=True)
args=parser.parse_args()
p=Path(__file__).resolve().parent;w=args.build_dir.resolve();w.mkdir(parents=True,exist_ok=True);manifest=json.loads((p/'retail_manifest.json').read_text());cc='mipsel-linux-gnu-gcc';flags=['-march=r5900','-mabi=32','-mhard-float','-msingle-float','-mno-abicalls','-fno-pic','-G0']
def run(a):return subprocess.check_output(a,stderr=subprocess.STDOUT,text=True)
for rev in ('120','200'):
 d=w/('early-jp-production-guest-'+rev);d.mkdir(exist_ok=True);defs=['-DTTT_EARLY_REV200'] if rev=='200' else []
 run([cc,*flags,*defs,'-std=gnu89','-Os','-ffreestanding','-fno-builtin','-fno-tree-loop-distribute-patterns','-fno-asynchronous-unwind-tables','-ffp-contract=off','-fno-strict-aliasing','-fstack-usage','-Werror=declaration-after-statement','-S',str(p/'guest.c'),'-o',str(d/'guest.s')]);s=(d/'guest.s').read_text()
 def cv(m):return '\t.word 0x%08x'%((17<<26)|(16<<21)|(int(m[3])<<16)|(int(m[2])<<11)|(0x34 if m[1]=='lt' else 0x36))
 s=re.sub(r'(?m)^\s*c\.(lt|le)\.s\s+\$f(\d+),\$f(\d+)[ \t]*$',cv,s);(d/'guest.s').write_text(s);run([cc,*flags,'-c',str(d/'guest.s'),'-o',str(d/'guest.o')]);run([cc,*flags,*defs,'-c',str(p/'entry.S'),'-o',str(d/'entry.o')]);run(['mipsel-linux-gnu-ld','-T',str(p/'guest.ld'),str(d/'entry.o'),str(d/'guest.o'),'-o',str(d/'guest.elf')]);assert not run(['mipsel-linux-gnu-nm','-u',str(d/'guest.elf')]).strip();syms={a[2]:int(a[0],16) for l in run(['mipsel-linux-gnu-nm','-n',str(d/'guest.elf')]).splitlines() if len(a:=l.split())==3};assert syms['__code_end']==0xe4000 and syms['__end']<=0xe70e0
 (d/'symbols.json').write_text(json.dumps(syms,indent=2));run(['mipsel-linux-gnu-objcopy','-O','binary','--only-section=.text','--only-section=.rodata','--only-section=.data',str(d/'guest.elf'),str(d/'guest.bin')]);(d/'disasm.txt').write_text(run(['mipsel-linux-gnu-objdump','-d',str(d/'guest.elf')]))
 for l in (d/'guest.su').read_text().splitlines():assert int(l.split('\t')[1])<=4096,l
 assert sum(int(l.split('\t')[1]) for l in (d/'guest.su').read_text().splitlines())+192<=4096
 b=(d/'guest.bin').read_bytes();(d/'payload.h').write_text('static const unsigned char early_payload[]={'+','.join(str(x) for x in b)+'};');print(rev,len(b),{k:hex(syms[k]) for k in ('early_frame','early_begin','early_logic','__code_end','__end','early')})

# Resolve guarded retail sites from this build's actual symbol addresses.
for rev,x in manifest.items():
 d=w/('early-jp-production-guest-'+rev);z=json.loads((d/'symbols.json').read_text());h=[]
 for item in x['hooks']:
  v=dict(item)
  if 'symbol' in v:v['new']=v.pop('opcode')|(z[v.pop('symbol')]>>2)
  h.append(v)
 (d/'hooks.json').write_text(json.dumps(h,indent=2))
out=[];meta=[]
out += ['/* Generated verified early Japanese FPS guest images and retail guards. */','#ifndef TTT_EARLY_FPS_GENERATED_H','#define TTT_EARLY_FPS_GENERATED_H','#include <stdint.h>','#include <stddef.h>','typedef struct early_fps_word {uint32_t address, original, patched;} early_fps_word;','typedef struct early_fps_profile {uint32_t crc,magic,state,code_end,state_end,movie_field,restores,counts;const uint32_t*image;size_t image_words;const early_fps_word*hooks;size_t hook_count;const early_fps_word*owners;size_t owner_count;} early_fps_profile;']
for rev,crc,magic,mov in [('120',0x40da9bb8,0x454a503a,0x45b74c),('200',0x844b58ee,0x454a503b,0x45bb0c)]:
 d=w/('early-jp-production-guest-'+rev);z=json.loads((d/'symbols.json').read_text());h=json.loads((d/'hooks.json').read_text());b=(d/'guest.bin').read_bytes();b+=bytes(z['__code_end']-0xe1000-len(b));words=struct.unpack('<%dI'%(len(b)//4),b);assert not len(b)%4
 owners=manifest[rev]['owners']
 out.append(f'static const uint32_t early_{rev}_image[] = {{')
 for i in range(0,len(words),6):out.append(' '+','.join('0x%08Xu'%v for v in words[i:i+6])+',')
 out.append('};')
 for name,rows in [('hooks',h),('owners',owners)]:
  out.append(f'static const early_fps_word early_{rev}_{name}[] = {{')
  for v in rows:out.append(' {0x%08Xu,0x%08Xu,0x%08Xu},'%(v['address'],v.get('old',v.get('original')),v.get('new',v.get('patched'))))
  out.append('};')
 meta.append({'revision':rev,'crc':crc,'magic':magic,'movie_field':mov,'restores':z['ttt_pose_restores'],'counts':z['ttt_pose_counts'],'code_begin':0xe1000,'code_end':z['__code_end'],'state_begin':z['early'],'state_end':z['__end'],'payload_sha256':hashlib.sha256(b).hexdigest(),'payload_words':len(words),'hooks':h,'owner_guards':owners,'source':str(p)})
out.append('static const early_fps_profile early_fps_profiles[] = {')
for x in meta:
 rev=x['revision'];numeric=','.join('0x%08Xu'%x[k] for k in ('crc','magic','state_begin','code_end','state_end','movie_field','restores','counts'));out.append(' {'+numeric+f',early_{rev}_image,sizeof(early_{rev}_image)/sizeof(uint32_t),early_{rev}_hooks,sizeof(early_{rev}_hooks)/sizeof(early_fps_word),early_{rev}_owners,sizeof(early_{rev}_owners)/sizeof(early_fps_word)'+'},')
out+=['};','#endif'];(p/'generated.h').write_text('\n'.join(out)+'\n');(w/'early-jp-fps-production-layout.json').write_text(json.dumps({'profiles':meta,'arena_ranges':[[0xa1000,0xe7170],[0xfff00,0xfff40]],'source_parent':'2a557bb71f6e8a0d66408571842480c7fc9b9867'},indent=2));print(p/'generated.h')


# Keep the boot's exact retail hook proof in step with the typed image.
f=p.parent/'fps_boot_fingerprints.h';text=f.read_text()
for rev,x in manifest.items():
 block='static const elf_word_fingerprint ttt_early'+rev+'_fps_boot_words[]={\n'+''.join(' {0x%08Xu,0x%08Xu},\n'%(v['address'],v['old']) for v in x['hooks'])+'};'
 text,n=re.subn(r'static const elf_word_fingerprint ttt_early'+rev+r'_fps_boot_words\[\]=\{.*?\};',lambda m:block,text,flags=re.S)
 assert n==1
f.write_text(text)

# Preserve the legacy code and BSS addresses. The extension is separately owned.
extra_lines = ["/* Generated Practice redraw code, linked above the original BSS. */"]
for rev,target,site in [("120",0x456d80,0x43a490),("200",0x457140,0x439c78)]:
    d = w / ("early-jp-production-guest-"+rev)
    z = json.loads((d/"symbols.json").read_text())
    hooks = json.loads((d/"hooks.json").read_text())
    assert z["__end"] == 0xe5880 and z["damage_call"] == 0xe1554
    assert hooks[-1]["address"] == site
    assert struct.unpack_from("<I",(d/"guest.bin").read_bytes(),0x554)[0] == 0x0c000000 | (target >> 2)
    run(["mipsel-linux-gnu-objcopy","-O","binary","--only-section=.damage",str(d/"guest.elf"),str(d/"extra.bin")])
    raw = (d/"extra.bin").read_bytes()
    assert len(raw)%4 == 0 and 0 < len(raw) <= 0x8c0
    for symbol in ("damage_clear","ttt_early_damage_capture","early_damage_context"):
        assert 0xe6000 <= z[symbol] < 0xe6000+len(raw)
    extra_lines.append("static const uint32_t damage_%s[] = {" % rev)
    for i in range(0,len(raw),24):
        extra_lines.append(" "+"".join("0x%08Xu,"%x for x, in struct.iter_unpack("<I",raw[i:i+24])))
    extra_lines.append("};")
    extra_lines.append("#define DAMAGE_CALL_%s 0x%08Xu"%(rev,0x0c000000|(z["damage_clear"]>>2)))
(p/"damage_generated.h").write_text("\n".join(extra_lines)+"\n")
