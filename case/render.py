import numpy as np, trimesh
from PIL import Image
def rot(az,el):
    a,e=np.radians(az),np.radians(el)
    Rz=np.array([[np.cos(a),-np.sin(a),0],[np.sin(a),np.cos(a),0],[0,0,1]])
    Rx=np.array([[1,0,0],[0,np.cos(e),-np.sin(e)],[0,np.sin(e),np.cos(e)]])
    return Rx@Rz
def render(meshes,colors,az,el,size=(900,520),scale=None):
    R=rot(az,el); W,H=size
    allv=np.vstack([m.vertices for m in meshes]); c=allv.mean(0)
    tris=[];cols=[]
    for m,col in zip(meshes,colors):
        v=(m.vertices-c)@R.T
        tris.append(v[m.faces]); n=m.face_normals@R.T
        light=np.clip(0.35+0.65*np.abs(n@np.array([0.35,0.45,0.82])/np.linalg.norm([0.35,0.45,0.82])),0,1)
        cols.append(np.outer(light,col))
    tris=np.vstack(tris);cols=np.vstack(cols)
    s=scale or 0.9*min(W/(np.ptp(tris[:,:,0])),H/(np.ptp(tris[:,:,1])))
    img=np.full((H,W,3),245,np.float32); zb=np.full((H,W),-1e9,np.float32)
    P=np.zeros_like(tris); P[:,:,0]=tris[:,:,0]*s+W/2; P[:,:,1]=H/2-tris[:,:,1]*s; P[:,:,2]=tris[:,:,2]
    for t,col in zip(P,cols):
        x0,x1=int(max(t[:,0].min(),0)),int(min(t[:,0].max()+1,W-1)); y0,y1=int(max(t[:,1].min(),0)),int(min(t[:,1].max()+1,H-1))
        if x1<=x0 or y1<=y0: continue
        xs,ys=np.meshgrid(np.arange(x0,x1+1),np.arange(y0,y1+1))
        d=(t[1,1]-t[2,1])*(t[0,0]-t[2,0])+(t[2,0]-t[1,0])*(t[0,1]-t[2,1])
        if abs(d)<1e-9: continue
        l1=((t[1,1]-t[2,1])*(xs-t[2,0])+(t[2,0]-t[1,0])*(ys-t[2,1]))/d
        l2=((t[2,1]-t[0,1])*(xs-t[2,0])+(t[0,0]-t[2,0])*(ys-t[2,1]))/d
        l3=1-l1-l2; m=(l1>=-1e-4)&(l2>=-1e-4)&(l3>=-1e-4)
        if not m.any(): continue
        z=l1*t[0,2]+l2*t[1,2]+l3*t[2,2]
        sub=zb[y0:y1+1,x0:x1+1]; ok=m&(z>sub)
        sub[ok]=z[ok]; img[y0:y1+1,x0:x1+1][ok]=col*255
    return Image.fromarray(img.astype(np.uint8))
f=trimesh.load('_front_asm.stl'); b=trimesh.load('_back_asm.stl')
red=np.array([0.86,0.12,0.14]); dark=np.array([0.62,0.07,0.1])
# vista del frente: coordenadas de diseno (u derecha, y arriba, d hacia atras). Reflejamos y para tener y hacia arriba en pantalla.
def mk(m):
    m2=m.copy(); v=m2.vertices.copy(); v[:,2]=-v[:,2]; m2.vertices=v; m2.invert(); return m2  # z hacia el observador = -d
F,B=mk(f),mk(b)
# explosionado: separa la trasera 30 mm hacia atras
B2=B.copy(); B2.apply_translation([0,0,-30])
im1=render([F,B2],[red,dark],az=-20,el=-55)   # vista delantera desde arriba-izquierda
F3=F.copy(); B3=B.copy()
im2=render([B3],[dark],az=0,el=180+45)         # trasera mirando por detras (abierta)
im3=render([F3],[red],az=0,el=180+55)         # frontal mirando desde dentro
canvas=Image.new('RGB',(1800,520+520),(245,245,245))
canvas.paste(im1,(0,0)); canvas.paste(render([F,B],[red,dark],az=160,el=-50),(900,0))
canvas.paste(im3,(0,520)); canvas.paste(im2,(900,520))
canvas.save('pokedex_render.png'); print('ok')
