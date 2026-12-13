# Synthetic material packet only; no game assets or disc images required.
# UV sampling may extend a clamped crop while the physical CLAMP stays intact.
from pathlib import Path
import struct,importlib.util,copy,sys
ROOT=Path(__file__).resolve().parents[2]
path=Path(sys.argv[1]) if len(sys.argv)>1 else ROOT/'tools/ttt_texture_detail.py'
spec=importlib.util.spec_from_file_location('detail',path);g=importlib.util.module_from_spec(spec);spec.loader.exec_module(g)
def tex(bp,tw,th):return bp|(2<<14)|(20<<20)|(tw<<26)|(th<<30)|(1<<34)|(0x400<<37)|(1<<61)
def clamp(x,y,mx=2,my=2):
    def fields(r,mode):return (r[1]-r[0]-1,r[0]) if mode==3 else (r[0],r[1]-1)
    a,b=fields(x,mx);c,d=fields(y,my);return mx|(my<<2)|(a<<4)|(b<<14)|(c<<24)|(d<<34)
old=tex(0,6,6);authored=tex(0x100,7,7);old_clamp=clamp((0,16),(16,32));target_clamp=clamp((64,128),(0,64))
data=bytearray(256);struct.pack_into('<Q',data,48,old_clamp);struct.pack_into('<Q',data,64,old)
struct.pack_into('<I',data,96,0x6E04C000);data[100:116]=bytes([128]*16)
struct.pack_into('<I',data,116,0x6404C000)
for i,(u,v) in enumerate([(0,.25),(.25,.25),(0,.5),(.25,.5)]):struct.pack_into('<2f',data,120+i*8,u,v)
struct.pack_into('<I',data,152,0x01000404)
recipe=dict(original_tex0=hex(old),original_clamp=hex(old_clamp),authored_tex0=hex(authored),authored_clamp=hex(target_clamp),desired_tex0=hex(authored),original_rectangle=[0,16,16,32],target_rectangle=[64,0,128,64],uv_rectangle=[60,10,132,54],tint_rgb=None)
def edits(rec,oc=old_clamp):return g.recipe_edits(bytes(data),[(0,old,oc),(200,authored,target_clamp)],rec)
actual=edits(recipe)
for i,(u,v) in enumerate([(60/128,10/128),(132/128,10/128),(60/128,54/128),(132/128,54/128)]):
    for k,want in enumerate((u,v)):assert struct.unpack('<f',struct.pack('<I',actual[120+i*8+k*4][2]))[0]==want
assert actual[48][2]==target_clamp&0xffffffff and actual[52][2]==target_clamp>>32
checks=1
for bad in ([],[1,2,3],[0,0,0,64],[-1,0,64,64],[0,0,1025,64],[True,0,64,64],[0.,0,64,64]):
    rec=copy.deepcopy(recipe);rec['uv_rectangle']=bad
    try:edits(rec);raise AssertionError(bad)
    except ValueError:checks+=1
for axis in (0,1):
    oc=clamp((0,16),(16,32),3 if axis==0 else 2,3 if axis==1 else 2)
    rec=copy.deepcopy(recipe);rec['original_clamp']=hex(oc)
    try:edits(rec,oc);raise AssertionError('changed repeat accepted')
    except ValueError:checks+=1
    rec['uv_rectangle']=rec['target_rectangle'].copy()
    edits(rec,oc);checks+=1
print('clamped UV rectangle: %d checks passed' % checks)
