import sys
from pathlib import Path
p=Path(sys.argv[1]);b=p.read_bytes();header=b.split(b"\n",3)
assert header[:3]==[b"P6",b"720 480",b"255"],header[:3]
pixels=header[3];assert len(pixels)==720*480*3
colours=[bytes((255,0,0)),bytes((0,255,0)),bytes((0,0,255)),bytes((255,255,255))]
for y in range(8,472):
 for x in range(8,712):
  if abs(x-360)<8 or abs(y-240)<8:continue
  off=(y*720+x)*3
  assert pixels[off:off+3]==colours[(y>=240)*2+(x>=360)],(x,y,pixels[off:off+3])
print("component 480p: full 720x480 raster and four quadrants preserved")
