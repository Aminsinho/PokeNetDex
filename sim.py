"""Simulador de camara para entrenar el clasificador (v2).

Reproduce la cadena real: escena de webcam -> recorte cuadrado central -> 64x64.
Una escena = fondo (texturas, madera, ventana...), opcionalmente una hoja/pantalla
con distractores, el arte del Pokemon con rotacion y perspectiva, sombra, y
efectos de camara (balance de blancos, gamma, reflejos, viñeteado, desenfoque,
ruido, JPEG). Trabaja a 320x240 y recorta 240x240 (equivale al 480x480 de la
webcam de 640x480 reducido a la mitad).
"""
from __future__ import annotations

import random
from pathlib import Path

import cv2
import numpy as np
from PIL import Image

ROOT = Path(__file__).parent
S = 64                      # entrada de la red
H, W = 240, 320             # resolucion de trabajo de la escena
import os
# Rango de especies que reconoce el modelo (variable POKENET_RANGE="152-493"; por defecto Kanto 1-151).
LO, HI = (int(v) for v in os.environ.get("POKENET_RANGE", "1-151").split("-"))
NK = HI - LO + 1             # numero de especies del modelo
UNKNOWN = NK                 # clase "no es una de mis especies"
ALL_TYPES = ["base", "home", "official-artwork", "back", "crystal", "emerald",
             "platinum", "yellow", "firered-leafgreen"]


def load_art(path: Path):
    im = Image.open(path).convert("RGBA")
    box = im.getbbox()
    if box:
        im = im.crop(box)
    a = np.asarray(im)
    return np.ascontiguousarray(a[:, :, [2, 1, 0, 3]])  # BGRA


class Library:
    def __init__(self, holdout_types=(), neg_val_mod=5):
        self.pos: dict[int, list] = {i: [] for i in range(NK)}
        self.pos_val: dict[int, list] = {i: [] for i in range(NK)}
        self.neg_train, self.neg_val = [], []
        img = ROOT / "images"
        for d in sorted(img.iterdir()):
            if not d.name.isdigit():
                continue
            sid = int(d.name)
            for p in sorted(d.glob("*.png")):
                t = p.stem
                if LO <= sid <= HI:
                    (self.pos_val if t in holdout_types else self.pos)[sid - LO].append(load_art(p))
                elif t in ("base", "home", "official-artwork"):
                    (self.neg_val if sid % neg_val_mod == 0 else self.neg_train).append(load_art(p))
        for k in range(NK):  # si una clase se queda sin imagenes de entrenamiento
            if not self.pos[k]:
                self.pos[k] = self.pos_val[k]


YY, XX = np.mgrid[0:H, 0:W].astype(np.float32)
GAUSS_CACHE: dict = {}


# ----------------------------------------------------------------- fondos
def _rgb(rng, lo=0, hi=255):
    return rng.uniform(lo, hi, 3).astype(np.float32)


def bg_noise(rng):
    out = np.zeros((H, W, 3), np.float32)
    for sc in (4, 8, 16, 32, 64):
        n = rng.random((max(2, H // sc), max(2, W // sc), 3)).astype(np.float32)
        out += cv2.resize(n, (W, H), interpolation=cv2.INTER_CUBIC) * rng.uniform(.2, 1.0)
    out /= out.max() + 1e-6
    return out * _rgb(rng, 60, 255) * rng.uniform(.5, 1.1) + _rgb(rng, 0, 60)


def bg_wood(rng):
    base = _rgb(rng, 60, 180) * np.array([.6, .8, 1.0], np.float32)
    rows = np.linspace(0, rng.uniform(10, 90), H)[:, None] + rng.normal(0, 1, (1, W)).cumsum(1) * .02
    t = (np.sin(rows) * .5 + .5)[:, :, None].astype(np.float32)
    return base * (.65 + .35 * t) + rng.normal(0, 5, (H, W, 1)).astype(np.float32)


def bg_gradient(rng):
    a, b = _rgb(rng), _rgb(rng)
    ang = rng.uniform(0, 2 * np.pi)
    t = ((XX - W / 2) * np.cos(ang) + (YY - H / 2) * np.sin(ang)) / (W * .6) * .5 + .5
    t = np.clip(t, 0, 1)[:, :, None]
    return a * (1 - t) + b * t


def bg_window(rng):
    out = np.full((H, W, 3), rng.uniform(20, 90), np.float32) * rng.uniform(.8, 1.2, 3).astype(np.float32)
    for _ in range(rng.integers(1, 4)):
        x0, y0 = int(rng.integers(0, W - 40)), int(rng.integers(0, H - 40))
        x1, y1 = x0 + int(rng.integers(30, W // 2)), y0 + int(rng.integers(30, H // 2))
        cv2.rectangle(out, (x0, y0), (min(x1, W), min(y1, H)), tuple(float(v) for v in _rgb(rng, 150, 255)), -1)
    for _ in range(rng.integers(0, 4)):
        x = int(rng.integers(0, W))
        cv2.line(out, (x, 0), (x, H), tuple(float(v) for v in _rgb(rng, 10, 80)), int(rng.integers(2, 8)))
    return cv2.GaussianBlur(out, (0, 0), rng.uniform(.5, 6))


def bg_tiles(rng):
    out = np.empty((H, W, 3), np.float32)
    out[:] = _rgb(rng, 80, 240)
    step = int(rng.integers(16, 70))
    col = tuple(float(v) for v in _rgb(rng, 30, 200))
    for x in range(0, W, step):
        cv2.line(out, (x, 0), (x, H), col, 1)
    for y in range(0, H, step):
        cv2.line(out, (0, y), (W, y), col, 1)
    return out


def bg_clutter(rng):
    out = bg_gradient(rng)
    for _ in range(int(rng.integers(4, 18))):
        c = tuple(float(v) for v in _rgb(rng))
        p = (int(rng.integers(0, W)), int(rng.integers(0, H)))
        if rng.random() < .5:
            cv2.circle(out, p, int(rng.integers(6, 50)), c, -1)
        else:
            cv2.rectangle(out, p, (p[0] + int(rng.integers(8, 90)), p[1] + int(rng.integers(8, 70))), c, -1)
    return cv2.GaussianBlur(out, (0, 0), rng.uniform(.6, 4))


BGS = (bg_noise, bg_wood, bg_gradient, bg_window, bg_tiles, bg_clutter)


# ------------------------------------------------------------ objeto/escena
def _paper(rng, art_bgr, art_a, pw, ph):
    pal = [(250, 250, 250), (240, 244, 248), (240, 252, 255), (230, 230, 225), (28, 28, 32), (66, 62, 56), (255, 255, 255)]
    base = np.array(pal[int(rng.integers(len(pal)))], np.float32) + rng.normal(0, 3, 3).astype(np.float32)
    canvas = np.empty((ph, pw, 3), np.float32)
    canvas[:] = base
    if rng.random() < .45:  # texto/lineas de interfaz alrededor
        dark = base.mean() > 128
        for _ in range(int(rng.integers(2, 9))):
            c = tuple(float(v) for v in (rng.uniform(70, 160, 3) if dark else rng.uniform(150, 230, 3)))
            y = int(rng.integers(0, ph))
            x = int(rng.integers(0, max(1, pw // 2)))
            cv2.rectangle(canvas, (x, y), (x + int(rng.integers(10, pw // 2 + 11)), y + int(rng.integers(2, 7))), c, -1)
    ah, aw = art_a.shape
    ox = (pw - aw) // 2 + int(rng.integers(-max(1, pw // 14), max(2, pw // 14)))
    oy = (ph - ah) // 2 + int(rng.integers(-max(1, ph // 14), max(2, ph // 14)))
    x0, y0 = max(0, ox), max(0, oy)
    x1, y1 = min(pw, ox + aw), min(ph, oy + ah)
    if x1 > x0 and y1 > y0:
        sub_a = art_a[y0 - oy:y1 - oy, x0 - ox:x1 - ox][:, :, None]
        sub_c = art_bgr[y0 - oy:y1 - oy, x0 - ox:x1 - ox]
        canvas[y0:y1, x0:x1] = canvas[y0:y1, x0:x1] * (1 - sub_a) + sub_c * sub_a
    return canvas


def _color_jitter(rng, bgr_u8):
    hsv = cv2.cvtColor(bgr_u8, cv2.COLOR_BGR2HSV).astype(np.int16)
    if rng.random() < .5:
        hsv[:, :, 0] = (hsv[:, :, 0] + int(rng.integers(-12, 13))) % 180
    hsv[:, :, 1] = np.clip(hsv[:, :, 1] * rng.uniform(.6, 1.3), 0, 255)
    hsv[:, :, 2] = np.clip(hsv[:, :, 2] * rng.uniform(.8, 1.15), 0, 255)
    return cv2.cvtColor(hsv.astype(np.uint8), cv2.COLOR_HSV2BGR)


def render(art, rng) -> np.ndarray:
    """Devuelve la escena BGR uint8 de HxW. art=None -> escena sin Pokemon."""
    bg = BGS[int(rng.integers(len(BGS)))](rng).astype(np.float32)
    use_paper = rng.random() < .55
    if art is None and rng.random() < .6:
        use_paper = True
    layer_rgb = layer_a = None
    if art is not None or use_paper:
        if art is not None:
            a = art[:, ::-1] if rng.random() < .3 else art
            target = rng.uniform(.30, .98) * H
            sc = target / max(a.shape[:2])
            a = cv2.resize(np.ascontiguousarray(a), (max(4, int(a.shape[1] * sc)), max(4, int(a.shape[0] * sc))),
                           interpolation=cv2.INTER_AREA if sc < 1 else cv2.INTER_CUBIC)
            bgr = a[:, :, :3]
            if rng.random() < .35:
                bgr = _color_jitter(rng, bgr)
            if rng.random() < .08:
                g = cv2.cvtColor(bgr, cv2.COLOR_BGR2GRAY)
                bgr = cv2.merge([g, g, g])
            al = a[:, :, 3].astype(np.float32) / 255.0
            bgr = bgr.astype(np.float32)
            ah, aw = al.shape
        else:
            ah = aw = int(rng.uniform(.3, .9) * H)
            bgr = np.zeros((ah, aw, 3), np.float32)
            al = np.zeros((ah, aw), np.float32)
        if use_paper:
            m = rng.uniform(1.05, 1.7)
            pw, ph = int(aw * m) + 4, int(ah * m * rng.uniform(.95, 1.15)) + 4
            layer_rgb = _paper(rng, bgr, al, pw, ph)
            layer_a = np.ones((ph, pw), np.float32)
        else:
            layer_rgb, layer_a = bgr, al
        oh, ow = layer_a.shape
        cx = W / 2 + rng.normal(0, .05 * W)
        cy = H / 2 + rng.normal(0, .05 * H)
        ang = np.deg2rad(np.clip(rng.normal(0, 9), -30, 30))
        jit = rng.uniform(0, .12) * max(ow, oh)
        src = np.array([[0, 0], [ow, 0], [ow, oh], [0, oh]], np.float32)
        c = src - [ow / 2, oh / 2]
        rot = np.array([[np.cos(ang), -np.sin(ang)], [np.sin(ang), np.cos(ang)]], np.float32)
        dst = c @ rot.T + [cx, cy] + rng.uniform(-jit, jit, (4, 2)).astype(np.float32)
        M = cv2.getPerspectiveTransform(src, dst.astype(np.float32))
        wr = cv2.warpPerspective(layer_rgb, M, (W, H), flags=cv2.INTER_LINEAR, borderValue=0)
        wa = cv2.warpPerspective(layer_a, M, (W, H), flags=cv2.INTER_LINEAR, borderValue=0)[:, :, None]
        if rng.random() < .4:  # sombra proyectada
            sh = cv2.GaussianBlur(np.roll(wa, (int(rng.integers(3, 12)), int(rng.integers(-8, 9))), (0, 1)),
                                  (0, 0), rng.uniform(2, 7))
            if sh.ndim == 2:
                sh = sh[:, :, None]
            bg = bg * (1 - rng.uniform(.2, .5) * sh)
        bg = bg * (1 - wa) + wr * wa
    img = np.clip(bg, 0, 255).astype(np.uint8)
    # curva de tonos por canal (balance de blancos + gamma + contraste + brillo) con una sola LUT
    x = np.arange(256, dtype=np.float32) / 255.0
    gains = rng.uniform(.82, 1.18, 3).astype(np.float32)
    gamma = rng.uniform(.7, 1.5)
    contrast, bright = rng.uniform(.65, 1.3), rng.uniform(-.12, .12)
    lut = np.empty((256, 1, 3), np.uint8)
    for c in range(3):
        y = np.clip(x * gains[c], 0, 1) ** gamma
        lut[:, 0, c] = (np.clip((y - .5) * contrast + .5 + bright, 0, 1) * 255).astype(np.uint8)
    img = cv2.LUT(img, lut)
    if rng.random() < .3:  # reflejo
        gx, gy, gs = rng.uniform(0, W), rng.uniform(0, H), rng.uniform(25, 110)
        g = (np.exp(-((XX - gx) ** 2 + (YY - gy) ** 2) / (2 * gs * gs)) * rng.uniform(.1, .5) * 255).astype(np.uint8)
        img = cv2.add(img, cv2.merge([g, g, g]))
    if rng.random() < .3:  # viñeteado
        r2 = ((XX - W / 2) / (W / 2)) ** 2 + ((YY - H / 2) / (H / 2)) ** 2
        v = (1 - rng.uniform(.1, .45) * r2).astype(np.float32)
        img = (img * v[:, :, None]).astype(np.uint8)
    if rng.random() < .75:
        img = cv2.GaussianBlur(img, (0, 0), rng.uniform(.3, 2.0))
    elif rng.random() < .5:
        k = int(rng.integers(3, 9))
        kern = np.zeros((k, k), np.float32)
        kern[k // 2, :] = 1.0 / k
        M2 = cv2.getRotationMatrix2D((k / 2 - .5, k / 2 - .5), rng.uniform(0, 180), 1)
        kern = cv2.warpAffine(kern, M2, (k, k))
        img = cv2.filter2D(img, -1, kern / max(kern.sum(), 1e-6))
    if rng.random() < .6:
        ok, enc = cv2.imencode(".jpg", img, [cv2.IMWRITE_JPEG_QUALITY, int(rng.integers(35, 95))])
        if ok:
            img = cv2.imdecode(enc, cv2.IMREAD_COLOR)
    return img


def to_input(frame_bgr: np.ndarray) -> np.ndarray:
    """Recorte cuadrado central -> 64x64 RGB uint8 (HxWx3). Igual que el PC al servir la captura."""
    h, w = frame_bgr.shape[:2]
    side = min(h, w)
    x0, y0 = (w - side) // 2, (h - side) // 2
    sq = frame_bgr[y0:y0 + side, x0:x0 + side]
    small = cv2.resize(sq, (S, S), interpolation=cv2.INTER_AREA)
    return cv2.cvtColor(small, cv2.COLOR_BGR2RGB)


def add_noise(img_rgb: np.ndarray, rng, max_sigma=2.2) -> np.ndarray:
    """Ruido de sensor ya reducido (el ruido a resolucion completa se promedia al bajar a 64 px)."""
    s = rng.uniform(0, max_sigma)
    if s < .15:
        return img_rgb
    n = rng.standard_normal(img_rgb.shape, dtype=np.float32) * s
    return np.clip(img_rgb.astype(np.float32) + n, 0, 255).astype(np.uint8)


def sample(lib: Library, rng, unknown_p=.14, pos_only=False, source=None):
    """(imagen 64x64x3 uint8 RGB, clase 0..151). source='val' usa los tipos reservados."""
    pos = lib.pos_val if source == "val" else lib.pos
    neg = lib.neg_val if source == "val" else lib.neg_train
    if not pos_only and rng.random() < unknown_p:
        if rng.random() < .2 or not neg:
            return add_noise(to_input(render(None, rng)), rng), UNKNOWN
        return add_noise(to_input(render(neg[int(rng.integers(len(neg)))], rng)), rng), UNKNOWN
    k = int(rng.integers(NK))
    arts = pos[k] or lib.pos[k]
    return add_noise(to_input(render(arts[int(rng.integers(len(arts)))], rng)), rng), k


def plush_inputs():
    """Fotos reales de peluches (reservadas): cuadrado central -> 64x64."""
    out, ys = [], []
    for p in sorted((ROOT / "plush").glob("*.webp"), key=lambda q: int(q.stem)):
        im = cv2.cvtColor(np.asarray(Image.open(p).convert("RGB")), cv2.COLOR_RGB2BGR)
        out.append(to_input(im))
        ys.append(int(p.stem) - 1)
    return np.stack(out), np.array(ys)
