import csv,struct,json
from pathlib import Path
from collections import defaultdict
def rows(name):
 with open('csv/'+name+'.csv',encoding='utf8',newline='') as f:
  yield from skip(f)
def skip(f):
 r=csv.reader(f)
 next(r)
 yield from r
def names(table):
 return {i:n for i,l,n,*_ in rows(table) if l=='7'}
out=Path('sd')
out.mkdir(exist_ok=True)
def write(name,data):
 with (out/(name+'.bin')).open('wb') as f,(out/(name+'.idx')).open('wb') as idx:
  for i in range(max(map(int,data))+1):
   idx.write(struct.pack('<I',f.tell()))
   if str(i) in data:
    v=data[str(i)]
    f.write(v if isinstance(v,bytearray) else json.dumps(v,ensure_ascii=False,separators=(',',':')).encode())
  idx.write(struct.pack('<I',f.tell()))
moves=names('move_names')
write('moves',{i:[moves.get(i,n),*a[:8]] for i,n,*a in rows('moves')})
for table in ['version_groups','pokemon_move_methods','types']:
 write(table,{i:n for i,n,*_ in rows(table)})
dex=names('pokemon_species_names')
desc={i:' '.join(t.split()) for i,v,l,t in rows('pokemon_species_flavor_text') if l=='7'}
types=defaultdict(list)
stats=defaultdict(dict)
for i,t,s in rows('pokemon_types'):types[i].append(t)
for i,s,b,e in rows('pokemon_stats'):stats[i][s]=b
write('dex',{i:[dex.get(s,n),n,s,h,w,types[i],stats[i],desc.get(s,'')] for i,n,s,h,w,*_ in rows('pokemon')})
learn=defaultdict(bytearray)
for i,v,m,k,l,o,e in rows('pokemon_moves'):
 learn[i]+=struct.pack('<HHBBHH',int(v),int(m),int(k),int(l),int(o or 65535),int(e or 65535))
write('learn',learn)
print(len(dex),len(moves),len(desc),sum(map(len,learn.values()))//10)
