"""Carcasa tipo Pokedex para: placa LCDWiki ES3C28P (ESP32-S3, 86x50 mm) + ESP32-CAM + bateria LiPo.

Genera dos piezas STL listas para imprimir (case/pokedex_front.stl y case/pokedex_back.stl).
Todas las medidas estan en milimetros y se pueden cambiar en el bloque PARAMETROS.

Sistema de coordenadas del diseno (vista frontal, mirando la pantalla):
  u = hacia la derecha, y = hacia arriba, d = profundidad (0 = cara frontal, crece hacia atras).
La placa va con el USB-C a la DERECHA (asi la interfaz del Pokedex sale derecha sin cambiar el firmware).
"""
import sys
import numpy as np
import shapely.geometry as sg
import trimesh
from trimesh.creation import extrude_polygon, cylinder

# ----------------------------- PARAMETROS -----------------------------
t = 2.0            # grosor de pared
tf = 1.6           # grosor de la tapa frontal (la que tiene la ventana)
tb = 2.4           # grosor de la tapa trasera
Wi = 56.0          # ancho interior (alto en vista frontal)
E = 46.0           # zona izquierda: camara (ancho interior)
PCB_L, PCB_W = 86.0, 50.0
clr = 0.4          # holgura de la placa en cada extremo
GLASS_T = 4.3      # grosor del cristal LCD sobre la cara frontal de la placa (2.3+1.0+0.5+0.5)
PCB_T = 1.6
COMP_H = 4.7       # altura maxima de componentes de la cara trasera de la placa
# ventana (area activa 57.6x43.2, margen izquierdo respecto al extremo del microfono 11.12)
AA_W, AA_H, AA_OFF = 57.6, 43.2, 11.12
WIN_MARGIN = 0.6
# agujeros de montaje de la placa: a 4 mm de cada borde (78 x 42 entre centros), d=3.2
HOLE_DX, HOLE_DY = 78.0, 42.0
# ESP32-CAM
CAM_W, CAM_L, CAM_T = 27.0, 40.5, 13.0   # ancho, largo, grosor total (con el modulo de camara)
CAM_LENS_FROM_END = 9.2                  # centro de la lente respecto al extremo corto del pin 5V
CAM_CLR = 0.4
LENS_HOLE_D = 16.0
# bateria LiPo (CAMBIA ESTOS VALORES por los de la tuya)
BAT_L, BAT_W, BAT_T = 50.0, 30.0, 9.0
# resto
SPLIT_D = 8.0      # plano de union entre las dos piezas
TONGUE = 2.0       # altura de la lengueta de union
R_OUT, R_IN = 6.0, 3.9
# -----------------------------------------------------------------------

Li = E + clr + PCB_L + clr
L = Li + 2 * t
W = Wi + 2 * t
D_PF = tf + GLASS_T + 0.2          # cara frontal de la placa
D_PB = D_PF + PCB_T                # cara trasera de la placa
D_BI = D_PB + COMP_H + 0.5 + BAT_T + 1.3  # pared trasera (interior)
Dtot = D_BI + tb
u0 = E + clr                       # inicio de la placa en coordenadas interiores


def rrect(x0, y0, x1, y1, r):
    return sg.box(x0 + r, y0 + r, x1 - r, y1 - r).buffer(r, resolution=24)


def slab(poly, d0, d1):
    m = extrude_polygon(poly, d1 - d0)
    m.apply_translation([0, 0, d0])
    return m


def box(u0_, u1_, y0_, y1_, d0, d1):
    return slab(sg.box(u0_, y0_, u1_, y1_), d0, d1)


def cyl(u, y, d0, d1, r, sections=40):
    m = cylinder(radius=r, height=d1 - d0, sections=sections)
    m.apply_translation([u, y, (d0 + d1) / 2.0])
    return m


def union(ms):
    ms = [m for m in ms if m is not None]
    return trimesh.boolean.union(ms, engine="manifold") if len(ms) > 1 else ms[0]


def diff(a, ms):
    return trimesh.boolean.difference([a] + [m for m in ms if m is not None], engine="manifold")


def I(x):  # coordenada interior -> exterior
    return x + t


outer = rrect(0, 0, L, W, R_OUT)
inner = rrect(t, t, t + Li, t + Wi, R_IN)

# posiciones
pcb_u0 = I(u0)                       # u del extremo izquierdo (microfono) de la placa
pcb_y0 = I(Wi / 2 - PCB_W / 2)       # y del borde inferior de la placa
holes = [(pcb_u0 + 4 + i * HOLE_DX, pcb_y0 + 4 + j * HOLE_DY) for i in (0, 1) for j in (0, 1)]
aa_u0 = pcb_u0 + AA_OFF
aa_yc = I(Wi / 2)
cam_uc, cam_yc = I(E / 2), I(Wi / 2)
lens_u, lens_y = cam_uc, cam_yc + CAM_L / 2 - CAM_LENS_FROM_END
posts = [(I(3.8), I(3.8)), (I(3.8), I(Wi - 3.8)), (I(E - 3.0), I(3.8)), (I(E - 3.0), I(Wi - 3.8))]
bat_uc, bat_yc = pcb_u0 + 43, I(Wi / 2)
usb_end = pcb_u0 + PCB_L

# ============================== PIEZA FRONTAL ==============================
front = slab(outer, 0, SPLIT_D)
tongue = slab(inner.buffer(1.0, resolution=24).difference(inner), SPLIT_D - 0.01, SPLIT_D + TONGUE)
front = union([front, tongue])
cav = slab(inner, tf, SPLIT_D + TONGUE + 1)
adds = []
# columnas de la placa
for (u, y) in holes:
    adds.append(cyl(u, y, tf - 0.01, D_PF, 3.5))
# columnas de cierre (izquierda)
for (u, y) in posts:
    adds.append(cyl(u, y, tf - 0.01, D_BI, 3.2))
# soporte de la camara: 4 tacos bajo las esquinas + paredes en L
cu0, cu1 = cam_uc - CAM_W / 2 - CAM_CLR, cam_uc + CAM_W / 2 + CAM_CLR
cy0, cy1 = cam_yc - CAM_L / 2 - CAM_CLR, cam_yc + CAM_L / 2 + CAM_CLR
cam_bot = D_BI - 0.3 - CAM_T
for (ux, uy, sx, sy) in [(cu0, cy0, 1, 1), (cu1, cy0, -1, 1), (cu0, cy1, 1, -1), (cu1, cy1, -1, -1)]:
    # taco bajo la esquina de la placa de la camara (solo bajo la placa: 5x5)
    adds.append(box(min(ux, ux + sx * 5), max(ux, ux + sx * 5), min(uy, uy + sy * 5), max(uy, uy + sy * 5), tf - 0.01, cam_bot))
    # paredes en L por fuera
    adds.append(box(min(ux, ux - sx * 1.2), max(ux, ux - sx * 1.2), min(uy, uy + sy * 8), max(uy, uy + sy * 8), tf - 0.01, cam_bot + 4))
    adds.append(box(min(ux - sx * 1.2, ux + sx * 8), max(ux - sx * 1.2, ux + sx * 8), min(uy, uy - sy * 1.2), max(uy, uy - sy * 1.2), tf - 0.01, cam_bot + 4))
cuts = [cav,
        # ventana de la pantalla
        box(aa_u0 - WIN_MARGIN, aa_u0 + AA_W + WIN_MARGIN, aa_yc - AA_H / 2 - WIN_MARGIN, aa_yc + AA_H / 2 + WIN_MARGIN, -0.1, tf + 0.1)]
front = diff(union([front] + adds), cuts)
pilot = []
for (u, y) in holes:
    pilot.append(cyl(u, y, 1.0, D_PF + 0.1, 1.3, 24))
for (u, y) in posts:
    pilot.append(cyl(u, y, D_BI - 10, D_BI + 0.1, 1.3, 24))
front = diff(front, pilot)

# ============================== PIEZA TRASERA ==============================
back = slab(outer, SPLIT_D, Dtot)
rab = slab(inner.buffer(1.2, resolution=24), SPLIT_D - 0.01, SPLIT_D + TONGUE)
cav2 = slab(inner, SPLIT_D + TONGUE - 0.01, Dtot - tb)
back = diff(back, [rab, cav2])
adds = []
# tubos de cierre sobre los agujeros de la placa
for (u, y) in holes:
    adds.append(cyl(u, y, D_PB, D_PB + COMP_H + 0.01, 2.7))      # punta fina: solo apoya en el aro de cobre de la placa
    adds.append(cyl(u, y, D_PB + COMP_H, D_BI + 0.01, 3.6))      # tubo grueso por encima de los componentes
# tacos de cierre izquierdos: tubo corto para que el tornillo no flote
# guias de la bateria
bu0, bu1 = bat_uc - BAT_L / 2 - 1, bat_uc + BAT_L / 2 + 1
by0, by1 = bat_yc - BAT_W / 2 - 1, bat_yc + BAT_W / 2 + 1
bd0 = D_BI - BAT_T - 0.8
for (ux, uy, sx, sy) in [(bu0, by0, 1, 1), (bu1, by0, -1, 1), (bu0, by1, 1, -1), (bu1, by1, -1, -1)]:
    adds.append(box(min(ux, ux - sx * 1.2), max(ux, ux - sx * 1.2), min(uy - sy * 1.2, uy + sy * 8), max(uy - sy * 1.2, uy + sy * 8), bd0, D_BI + 0.01))
    adds.append(box(min(ux, ux + sx * 8), max(ux, ux + sx * 8), min(uy, uy - sy * 1.2), max(uy, uy - sy * 1.2), bd0, D_BI + 0.01))
back = union([back] + adds)
cuts = []
# tornillos (agujero pasante + cabeza avellanada)
for (u, y) in holes + posts:
    cuts.append(cyl(u, y, SPLIT_D - 1.0 if (u, y) in holes else D_BI - 1.0, Dtot + 0.1, 1.7, 24))
    cuts.append(cyl(u, y, Dtot - (3.6 if (u, y) in holes else 1.6), Dtot + 0.1, 3.1, 30))  # cabeza del tornillo
# lente de la camara
cuts.append(cyl(lens_u, lens_y, D_BI - 0.1, Dtot + 0.1, LENS_HOLE_D / 2, 48))
cuts.append(cyl(lens_u, lens_y, Dtot - 1.0, Dtot + 0.1, LENS_HOLE_D / 2 + 3, 48))
# acceso RESET / BOOT (agujeros para un clip)
rst = (usb_end - 4.3, I(Wi / 2) + PCB_W / 2 - 12.3)
boo = (usb_end - 2.0, I(Wi / 2) + PCB_W / 2 - 34.0)
for (u, y) in (rst, boo):
    cuts.append(cyl(u, y, D_BI - 0.1, Dtot + 0.1, 1.8, 24))
back = diff(back, cuts)


# aberturas comunes (atraviesan el plano de union)
def side_cuts(m):
    usb = box(L - t - 1, L + 1, I(Wi / 2) - 6, I(Wi / 2) + 6, D_PB + 1.6 - 3.25, D_PB + 1.6 + 3.25)      # USB-C
    sd = box(pcb_u0 + PCB_L - 49 - 8.5, pcb_u0 + PCB_L - 49 + 8.5, -1, t + 1, D_PB - 0.5, D_PB + 4.0)  # tarjeta SD
    return diff(m, [usb, sd])


front = side_cuts(front)
back = side_cuts(back)


def export(mesh, name, matrix):
    m = mesh.copy()
    m.apply_transform(matrix)
    m.merge_vertices()
    m.export(name)
    return m


# frontal: cara frontal sobre la cama -> (u, W-y, d)
Mf = np.array([[1, 0, 0, 0], [0, -1, 0, W], [0, 0, 1, 0], [0, 0, 0, 1]], float)
# trasera: pared trasera sobre la cama -> (u, y, Dtot-d)
Mb = np.array([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, -1, Dtot], [0, 0, 0, 1]], float)
out = sys.argv[1] if len(sys.argv) > 1 else "."
fm = export(front, f"{out}/pokedex_front.stl", Mf)
bm = export(back, f"{out}/pokedex_back.stl", Mb)
np.save(f"{out}/_front_design.npy", np.array([0]))  # marcador
print(f"Exterior: {L:.1f} x {W:.1f} x {Dtot:.1f} mm")
print(f"Frontal: volumen {fm.volume/1000:.1f} cm3, estanca={fm.is_watertight}, caja {fm.bounds[1]-fm.bounds[0]}")
print(f"Trasera: volumen {bm.volume/1000:.1f} cm3, estanca={bm.is_watertight}, caja {bm.bounds[1]-bm.bounds[0]}")
# para la vista previa: guarda el diseno en coordenadas de ensamblado
front.export(f"{out}/_front_asm.stl")
back.export(f"{out}/_back_asm.stl")
