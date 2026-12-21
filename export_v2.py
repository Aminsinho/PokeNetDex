"""Cuantizacion INT8 y exportacion a C del clasificador v2 (Net2).

Metodo (propio, sin FX): se pliega BatchNorm en cada conv, pesos int8 simetricos
por canal de salida, activaciones uint8 (post-ReLU, zero=0) con escala por capa
calibrada con escenas simuladas. La entrada se usa tal cual (pixel uint8,
zero=128, escala 1/127.5). Despues se simula en Python la misma aritmetica entera
que ejecuta la placa, se mide la precision y se ajusta una temperatura.

Uso:  .venv\\Scripts\\python.exe export_v2.py --run runs_v2/A_24_48_96_128
Salida: firmware/esp32_bridge/model_v2.h, <run>/int8_report.json
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F

import sim
import train_v2 as T

ROOT = Path(__file__).parent
IN_SCALE, IN_ZERO = 1.0 / 127.5, 128


def fold(model: T.Net2):
    layers = []
    seq = list(model.features)
    for i in range(0, len(seq), 3):
        conv, bn = seq[i], seq[i + 1]
        g = bn.weight / torch.sqrt(bn.running_var + bn.eps)
        w = conv.weight * g[:, None, None, None]
        b = bn.bias - bn.running_mean * g
        layers.append((w.detach().double().cpu(), b.detach().float().cpu()))
    return layers, model.head.weight.detach().double().cpu(), model.head.bias.detach().float().cpu()


def float_forward(layers, fcw, fcb, x, gap, collect=None):
    """x en [-1,1] (N,3,64,64), plegado y sin cuantizar."""
    for k, (w, b) in enumerate(layers):
        x = F.relu(F.conv2d(x.double(), w, b.double(), stride=2, padding=1))
        if collect is not None:
            collect[k].append(x.flatten().float())
    f = x.mean((2, 3)) if gap else x.flatten(1)
    return f @ fcw.T + fcb.double()


def quantize(layers, fcw, fcb, act_scales, gap):
    q = []
    s_in, z_in = IN_SCALE, IN_ZERO
    for k, (w, b) in enumerate(layers):
        ws = (w.abs().amax((1, 2, 3)) / 127.0).clamp_min(1e-9)
        wq = torch.round(w / ws[:, None, None, None]).clamp(-127, 127).to(torch.int8)
        q.append(dict(wq=wq, ws=ws.float(), b=b, wsum=wq.to(torch.int32).sum((1, 2, 3)), os=float(act_scales[k]), oz=0,
                      is_=float(s_in), iz=int(z_in)))
        s_in, z_in = float(act_scales[k]), 0
    fws = (fcw.abs().amax(1) / 127.0).clamp_min(1e-9)
    fq = torch.round(fcw / fws[:, None]).clamp(-127, 127).to(torch.int8)
    return q, dict(wq=fq, ws=fws.float(), b=fcb, scale=float(s_in), gap=gap)


@torch.inference_mode()
def int_forward(q, fc, x_u8, side_after):
    """Aritmetica entera identica a la de infer.h. x_u8: (N,64,64,3) uint8 RGB. Devuelve scores float32 (N,152)."""
    x = torch.from_numpy(x_u8).permute(0, 3, 1, 2).double()          # pixel crudo
    act = x
    for L in q:
        a = act - L["iz"]                                            # en el dominio (q - zero): el relleno es 0
        acc = F.conv2d(a, L["wq"].double(), stride=2, padding=1)      # exacto en float64
        real = acc.float() * torch.tensor(L["is_"], dtype=torch.float32) * L["ws"][None, :, None, None] + L["b"][None, :, None, None]
        real = torch.clamp(real, min=0)
        qv = torch.floor(real / torch.tensor(L["os"], dtype=torch.float32) + 0.5) + L["oz"]
        act = qv.clamp(0, 255).double()
    if fc["gap"]:
        n = act.shape[2] * act.shape[3]
        acc = act.sum((2, 3)) @ fc["wq"].double().T
        real = acc.float() * torch.tensor(fc["scale"] / n, dtype=torch.float32) * fc["ws"][None, :] + fc["b"][None, :]
    else:
        acc = act.flatten(1) @ fc["wq"].double().T
        real = acc.float() * torch.tensor(fc["scale"], dtype=torch.float32) * fc["ws"][None, :] + fc["b"][None, :]
    return real


def arr(name, a, ctype, per_line=24):
    flat = a.reshape(-1).tolist()
    if ctype == "float":
        body = ",".join(f"{float(v):.9g}f" for v in flat)
    else:
        body = ",".join(str(int(v)) for v in flat)
    return f"static const {ctype} {name}[{len(flat)}] PROGMEM = {{{body}}};"


def fit_temperature(scores, y):
    s = scores.clone().requires_grad_(True)
    logT = torch.zeros(1, requires_grad=True)
    opt = torch.optim.LBFGS([logT], lr=.1, max_iter=60)

    def closure():
        opt.zero_grad()
        loss = F.cross_entropy(s.detach() / torch.exp(logT), y)
        loss.backward()
        return loss
    opt.step(closure)
    return float(torch.exp(logT))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", required=True)
    ap.add_argument("--calib", type=int, default=3000)
    ap.add_argument("--prefix", default="PV2_", help="prefijo de simbolos C (un segundo modelo usa PV3_ y no repite PnLayer)")
    ap.add_argument("--out", default=str(ROOT / "firmware" / "esp32_bridge" / "model_v2.h"))
    a = ap.parse_args()
    run = ROOT / a.run
    cfg = json.loads((run / "metrics.json").read_text())["config"]
    ch = tuple(int(c) for c in cfg["ch"].split(","))
    gap = bool(cfg["gap"])
    holdout = tuple(h for h in cfg["holdout"].split(",") if h)
    model = T.Net2(ch, gap)
    model.load_state_dict(torch.load(run / "model.pt", map_location="cpu", weights_only=True))
    model.eval()
    layers, fcw, fcb = fold(model)

    # calibracion con escenas simuladas (conjunto de entrenamiento, semilla distinta a la de validacion)
    lib = sim.Library(holdout_types=holdout)
    rng = np.random.default_rng(4242)
    xc = np.stack([sim.sample(lib, rng)[0] for _ in range(a.calib)])
    col = [[] for _ in layers]
    with torch.inference_mode():
        for i in range(0, len(xc), 500):
            xb = torch.from_numpy(xc[i:i + 500]).permute(0, 3, 1, 2).float() / 127.5 - 1.0  # igual que el entrenamiento
            float_forward(layers, fcw, fcb, xb, gap, col)
    scales = []
    for c in col:
        v = torch.cat(c)
        scales.append(max(float(torch.quantile(v[::7][:4_000_000], .9999)), 1e-3) / 255.0)
    q, fc = quantize(layers, fcw, fcb, scales, gap)

    xv, yv = T.val_sets(holdout)
    xp, yp = sim.plush_inputs()
    if sim.LO != 1:  # los peluches son de Kanto: con otro rango deben salir como "desconocido"
        yp = np.full_like(yp, sim.UNKNOWN)
    ypt, yvt = torch.from_numpy(yp), torch.from_numpy(yv)
    rep = {}
    with torch.inference_mode():
        for name, x, y in (("plush", xp, ypt), ("val", xv, yvt)):
            xf = torch.from_numpy(x).permute(0, 3, 1, 2).float() / 127.5 - 1.0
            lf = float_forward(layers, fcw, fcb, xf, gap).float()
            li = int_forward(q, fc, x, None)
            known = y < sim.NK
            if not known.any():
                rep[name] = dict(pred_unknown=int((li.argmax(1) == sim.UNKNOWN).sum()), n=len(li))
                continue
            t1f = (lf[known][:, :sim.NK].argmax(1) == y[known]).float().mean().item()
            t1i = (li[known][:, :sim.NK].argmax(1) == y[known]).float().mean().item()
            t3i = (li[known][:, :sim.NK].topk(3, 1).indices == y[known][:, None]).any(1).float().mean().item()
            rep[name] = dict(float_top1=round(t1f * 100, 2), int8_top1=round(t1i * 100, 2), int8_top3=round(t3i * 100, 2),
                             agree=round((lf.argmax(1) == li.argmax(1)).float().mean().item() * 100, 2))
            if name == "val":
                lv_int, yv_t = li, y
    temp = fit_temperature(lv_int, yv_t)
    pu = F.softmax(lv_int / temp, 1)[:, sim.UNKNOWN]
    known = yv_t < sim.NK
    best = None
    for thr in np.linspace(.1, .95, 18):
        rec = float((pu[~known] >= thr).float().mean()); fp = float((pu[known] >= thr).float().mean())
        score = rec - 2 * fp
        if best is None or score > best[0]:
            best = (score, float(thr), rec, fp)
    with torch.inference_mode():
        lp_int = int_forward(q, fc, xp, None)
    pup = F.softmax(lp_int / temp, 1)[:, sim.UNKNOWN]
    keep = pup < best[1]
    p1 = lp_int[:, :sim.NK].argmax(1) == ypt  # (en rangos sin peluches propios siempre falso)
    rep["plush_at_threshold"] = dict(rejected=int((~keep).sum()), accepted=int(keep.sum()),
                                     accepted_top1=int((p1 & keep).sum()), accepted_correct_pct=round(float(p1[keep].float().mean()) * 100, 1) if keep.any() else 0)
    rep.update(temperature=round(temp, 3), unknown_threshold=round(best[1], 2), unk_recall=round(best[2] * 100, 1),
               known_false_unknown=round(best[3] * 100, 1), act_scales=[round(s, 5) for s in scales],
               macs=T.macs(ch, gap), config=cfg)
    (run / "int8_report.json").write_text(json.dumps(rep, indent=1), encoding="utf-8")
    print(json.dumps(rep, indent=1))

    # ---------------------------------------------------------------- cabecera C
    L = len(q)
    out = ["// Generado por export_v2.py; no editar a mano.", "#pragma once", "#include <stdint.h>", "#include <pgmspace.h>",
           f"#define PV2_IN {sim.S}", f"#define PV2_NL {L}", f"#define PV2_NCLS {T.NCLS}", f"#define PV2_UNKNOWN {sim.UNKNOWN}",
           f"#define PV2_GAP {int(gap)}",
           f"static const float PV2_TEMP = {temp:.6g}f;", f"static const float PV2_UNK_THR = {best[1]:.3f}f;",
           "struct PnLayer { int ic, oc, iw; const int8_t* w; const float* ws; const float* bias; const int32_t* wsum; float os; int oz; float is; int iz; };"]
    cin, s = 3, sim.S
    maxact = maxpad = 0
    descr = []
    for k, Lq in enumerate(q):
        oc = Lq["wq"].shape[0]
        out += [arr(f"PV2_W{k}", Lq["wq"].numpy(), "int8_t"), arr(f"PV2_WS{k}", Lq["ws"].numpy(), "float"),
                arr(f"PV2_B{k}", Lq["b"].numpy(), "float"), arr(f"PV2_WSUM{k}", Lq["wsum"].numpy(), "int32_t")]
        maxpad = max(maxpad, cin * (s + 2) ** 2)
        s //= 2
        maxact = max(maxact, oc * s * s)
        descr.append(f"{{{cin},{oc},{s * 2},PV2_W{k},PV2_WS{k},PV2_B{k},PV2_WSUM{k},{Lq['os']:.9g}f,0,{Lq['is_']:.9g}f,{Lq['iz']}}}")
        cin = oc
    out.append("static const PnLayer PV2_L[PV2_NL] = {" + ",".join(descr) + "};")
    out += [arr("PV2_WF", fc["wq"].numpy(), "int8_t"), arr("PV2_WFS", fc["ws"].numpy(), "float"), arr("PV2_BF", fc["b"].numpy(), "float"),
            f"static const float PV2_FC_SCALE = {fc['scale']:.9g}f;", f"#define PV2_FEAT {cin * (1 if gap else s * s)}",
            f"#define PV2_FEAT_C {cin}", f"#define PV2_FEAT_HW {s * s}", f"#define PV2_MAXACT {maxact}", f"#define PV2_MAXPAD {maxpad}"]
    text = "\n".join(out) + "\n"
    if a.prefix != "PV2_":
        text = "\n".join(l for l in text.split("\n") if not l.startswith("struct PnLayer")).replace("PV2_", a.prefix)
    Path(a.out).write_text(text, encoding="utf-8")
    # vectores de prueba para verificar infer2.h en el PC (imagenes CHW + puntuaciones de la simulacion entera)
    xs = np.concatenate([xp[:25], xv[:25]])
    sc = int_forward(q, fc, xs, None).numpy().astype(np.float32)
    with open(run / "test_vectors.bin", "wb") as f:
        f.write(np.ascontiguousarray(xs.transpose(0, 3, 1, 2)).tobytes())
        f.write(sc.tobytes())
    print("escrito", a.out, f"({Path(a.out).stat().st_size / 1024:.0f} KB)")


if __name__ == "__main__":
    main()
