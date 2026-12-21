import numpy as np, trimesh, matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import Rectangle
from mpl_toolkits.mplot3d.art3d import Poly3DCollection
import importlib.util,sys
# parametros del diseno
spec=importlib.util.spec_from_file_location("mc","make_case.py")
src=open("make_case.py",encoding="utf8").read().split("# ============================== PIEZA FRONTAL")[0]
ns={}; exec(src,ns)
f=trimesh.load("_front_asm.stl"); b=trimesh.load("_back_asm.stl")
fig=plt.figure(figsize=(16,11))
# 3D: vista frontal (isometrica) y trasera
def draw(ax,meshes,colors,elev,azim,title):
    for m,c in zip(meshes,colors):
        tri=m.vertices[m.faces]
        n=m.face_normals; light=np.clip(0.55+0.45*(n@np.array([0.3,0.5,-0.8])/1.0),0.15,1)
        fc=[(c[0]*l,c[1]*l,c[2]*l,1) for l in light]
        pc=Poly3DCollection(tri,facecolors=fc,edgecolors='none'); ax.add_collection3d(pc)
    allv=np.vstack([m.vertices for m in meshes]); mn,mx=allv.min(0),allv.max(0)
    ax.set_xlim(mn[0],mx[0]); ax.set_ylim(mn[1],mx[1]); ax.set_zlim(mn[2],mx[2])
    ax.set_box_aspect(mx-mn); ax.view_init(elev,azim); ax.set_title(title); ax.axis('off')
# en coordenadas de diseno d crece hacia atras; para ver la cara frontal miramos desde -d
ax=fig.add_subplot(2,2,1,projection='3d'); draw(ax,[f,b],[(0.85,0.12,0.12),(0.7,0.08,0.08)],-35,-70,"Vista frontal (ventana de la pantalla)")
ax=fig.add_subplot(2,2,2,projection='3d'); draw(ax,[f,b],[(0.85,0.12,0.12),(0.7,0.08,0.08)],35,70,"Vista trasera (agujero de la camara)")
# corte longitudinal a y = centro
Wc=ns['W']; yc=Wc/2
ax=fig.add_subplot(2,1,2)
for m,c in ((f,'#c33'),(b,'#933')):
    sec=m.section(plane_origin=[0,yc,0],plane_normal=[0,1,0])
    if sec is None: continue
    p2,T=sec.to_2D(to_2D=np.array([[1,0,0,0],[0,0,1,0],[0,1,0,0],[0,0,0,1]],float)) if False else (None,None)
    for ent in sec.discrete:
        ax.plot(ent[:,0],ent[:,2],color=c,lw=1.6)
# componentes
t=ns['t'];E=ns['E'];clr=ns['clr'];PCB_L=ns['PCB_L'];D_PF=ns['D_PF'];D_PB=ns['D_PB'];D_BI=ns['D_BI']
u0=t+E+clr
ax.add_patch(Rectangle((u0,D_PF),PCB_L,ns['PCB_T'],fc='#2a7',alpha=.7,label='placa S3 (PCB)'))
ax.add_patch(Rectangle((u0+ns['AA_OFF']-5.5,ns['tf']),69.2,ns['GLASS_T'],fc='#59f',alpha=.6,label='cristal LCD'))
ax.add_patch(Rectangle((u0+10,D_PB),PCB_L-20,ns['COMP_H'],fc='#aaa',alpha=.6,label='componentes'))
bu=u0+43-ns['BAT_L']/2
ax.add_patch(Rectangle((bu,D_BI-ns['BAT_T']-0.8),ns['BAT_L'],ns['BAT_T'],fc='#fb3',alpha=.8,label='bateria'))
cu=t+E/2-ns['CAM_W']/2; cb=D_BI-0.3-ns['CAM_T']
ax.add_patch(Rectangle((cu,cb),ns['CAM_W'],ns['CAM_T'],fc='#37c',alpha=.7,label='ESP32-CAM'))
ax.set_aspect('equal'); ax.invert_yaxis(); ax.legend(loc='lower center',ncol=5)
ax.set_xlabel('u (mm, vista frontal →)'); ax.set_ylabel('profundidad d (mm)'); ax.set_title('Corte longitudinal por el centro (frente arriba, parte trasera abajo)')
plt.tight_layout(); plt.savefig('pokedex_preview.png',dpi=90)
print('ok')
