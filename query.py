import json,struct,sys
def get(table,i):
 with open('sd/'+table+'.idx','rb') as index,open('sd/'+table+'.bin','rb') as data:
  index.seek(i*4)
  a,b=struct.unpack('<II',index.read(8))
  data.seek(a)
  r=data.read(b-a)
  return r if table=='learn' else json.loads(r)
if __name__=='__main__':
 i,v=map(int,sys.argv[1:3])
 print(get('dex',i),get('version_groups',v))
 for game,m,k,l,o,e in struct.iter_unpack('<HHBBHH',get('learn',i)):
  if game==v:print(get('moves',m)[0],get('pokemon_move_methods',k),l if k==1 else '')
