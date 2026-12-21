import sys,zipfile,io,hashlib
from pathlib import Path
from PIL import Image
z=zipfile.ZipFile(sys.argv[1])
root='sprites-master/sprites/pokemon/'
seen=set()
with open('images.csv','w') as log:
 for group in ['','other/official-artwork/','other/home/','versions/generation-iii/emerald/','versions/generation-iv/platinum/','versions/generation-ii/crystal/','versions/generation-i/yellow/','versions/generation-v/black-white/','versions/generation-vi/x-y/','versions/generation-vii/ultra-sun-ultra-moon/','back/','versions/generation-iii/firered-leafgreen/','other/dream-world/']:
  for i in range(1,1026 if group in ('','other/official-artwork/','other/home/') else 152):
   name=root+group+str(i)+'.png'
   try: im=Image.open(io.BytesIO(z.read(name))).convert('RGBA')
   except KeyError:continue
   im=im.crop(im.getbbox()); im.thumbnail((128,128))
   key=hashlib.sha256(im.tobytes()).hexdigest()
   if key in seen:continue
   seen.add(key)
   dest=Path('images',str(i),(group.strip('/').split('/')[-1] or 'base')+'.png')
   dest.parent.mkdir(exist_ok=True,parents=True)
   im.save(dest)
   print(dest,name,key,sep=',',file=log)
