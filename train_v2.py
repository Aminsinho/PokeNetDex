"""Entrenamiento v2 del clasificador para ESP32-S3.

Entrada 64x64 (recorte central de la webcam), 151 especies + clase 'desconocido'.
Los datos se generan al vuelo con sim.py (camara simulada). Se evalua con:
  - peluches reales (reservados, nunca se entrenan)
  - escenas simuladas con tipos de arte reservados (home, crystal por defecto)
  - desconocidos (otras generaciones + escenas vacias)
Uso:  .venv\\Scripts\\python.exe train_v2.py --name a --ch 24,48,96,128 --epochs 40
"""
from __future__ import annotations

import argparse
import copy
import json
import time
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

import sim

ROOT = Path(__file__).parent
NCLS = sim.NK + 1


class Net2(nn.Module):
    def __init__(self, ch=(24, 48, 96, 128), gap=False):
        super().__init__()
        layers, c = [], 3
        for o in ch:
            layers += [nn.Conv2d(c, o, 3, 2, 1, bias=False), nn.BatchNorm2d(o), nn.ReLU()]
            c = o
        self.features = nn.Sequential(*layers)
        self.ch, self.gap = tuple(ch), gap
        side = sim.S // (2 ** len(ch))
        self.head = nn.Linear(c if gap else c * side * side, NCLS)

    def forward(self, x):
        f = self.features(x)
        f = f.mean((2, 3)) if self.gap else f.flatten(1)
        return self.head(f)


def macs(ch, gap=False):
    total, c, s = 0, 3, sim.S
    for o in ch:
        s //= 2
        total += o * s * s * c * 9
        c = o
    return total + NCLS * (c if gap else c * s * s)


class Stream(torch.utils.data.IterableDataset):
    def __init__(self, holdout, n, seed):
        self.holdout, self.n, self.seed = holdout, n, seed

    def __iter__(self):
        info = torch.utils.data.get_worker_info()
        wid, nw = (info.id, info.num_workers) if info else (0, 1)
        lib = sim.Library(holdout_types=self.holdout)
        rng = np.random.default_rng(self.seed * 1000 + wid)
        for _ in range(self.n // nw):
            x, y = sim.sample(lib, rng)
            yield torch.from_numpy(x).permute(2, 0, 1).contiguous(), y


def val_sets(holdout, n=3000):
    cache = ROOT / f"val_syn_{sim.LO}-{sim.HI}_{'_'.join(holdout) or 'none'}.npz"
    if cache.exists():
        d = np.load(cache)
        return d["x"], d["y"]
    lib = sim.Library(holdout_types=holdout)
    rng = np.random.default_rng(777)
    xs, ys = [], []
    for _ in range(n):
        x, y = sim.sample(lib, rng, unknown_p=.25, source="val" if holdout else None)
        xs.append(x); ys.append(y)
    np.savez_compressed(cache, x=np.stack(xs), y=np.array(ys))
    return np.stack(xs), np.array(ys)


def to_t(x, dev):
    return torch.from_numpy(x).permute(0, 3, 1, 2).to(dev).float() / 127.5 - 1


@torch.inference_mode()
def logits_of(model, x, dev, bs=512):
    model.eval()
    return torch.cat([model(to_t(x[i:i + bs], dev)).float().cpu() for i in range(0, len(x), bs)])


def auroc(pos, neg):  # probabilidad de que un 'desconocido' puntue mas alto que un conocido
    s = np.concatenate([pos, neg]); l = np.concatenate([np.ones(len(pos)), np.zeros(len(neg))])
    order = np.argsort(s); ranks = np.empty(len(s)); ranks[order] = np.arange(1, len(s) + 1)
    return float((ranks[l == 1].sum() - len(pos) * (len(pos) + 1) / 2) / (len(pos) * len(neg)))


def evaluate(model, dev, xv, yv, xp, yp):
    out = {}
    lp = logits_of(model, xp, dev)
    top = lp[:, :sim.NK].topk(3, 1).indices
    if sim.LO == 1:
        out["plush_top1"] = int((top[:, 0] == torch.from_numpy(yp)).sum())
        out["plush_top3"] = int((top == torch.from_numpy(yp)[:, None]).any(1).sum())
    # con otro rango, los peluches (todos de Kanto) deben salir como 'desconocido': plush_pred_unknown
    out["plush_pred_unknown"] = int((lp.argmax(1) == sim.UNKNOWN).sum())
    lv = logits_of(model, xv, dev)
    yvt = torch.from_numpy(yv)
    known = yvt < sim.NK
    t3 = lv[known][:, :sim.NK].topk(3, 1).indices
    out["syn_top1"] = round(float((t3[:, 0] == yvt[known]).float().mean()) * 100, 2)
    out["syn_top3"] = round(float((t3 == yvt[known][:, None]).any(1).float().mean()) * 100, 2)
    pu = F.softmax(lv, 1)[:, sim.UNKNOWN].numpy()
    out["unk_auroc"] = round(auroc(pu[~known.numpy()], pu[known.numpy()]), 4)
    out["unk_recall"] = round(float((lv[~known].argmax(1) == sim.UNKNOWN).float().mean()) * 100, 2)
    out["known_false_unk"] = round(float((lv[known].argmax(1) == sim.UNKNOWN).float().mean()) * 100, 2)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", required=True)
    ap.add_argument("--ch", default="24,48,96,128")
    ap.add_argument("--gap", type=int, default=0)
    ap.add_argument("--epochs", type=int, default=40)
    ap.add_argument("--samples", type=int, default=30000)
    ap.add_argument("--holdout", default="home,crystal")
    ap.add_argument("--lr", type=float, default=3e-3)
    ap.add_argument("--workers", type=int, default=11)
    ap.add_argument("--init", default="")
    a = ap.parse_args()
    holdout = tuple(h for h in a.holdout.split(",") if h)
    ch = tuple(int(c) for c in a.ch.split(","))
    dev = torch.device("cuda")
    torch.manual_seed(1)
    torch.backends.cudnn.benchmark = True
    model = Net2(ch, bool(a.gap)).to(dev).to(memory_format=torch.channels_last)
    if a.init:
        model.load_state_dict(torch.load(a.init, map_location=dev, weights_only=True))
    ema = copy.deepcopy(model).eval()
    out = ROOT / "runs_v2" / a.name
    out.mkdir(parents=True, exist_ok=True)
    xv, yv = val_sets(holdout)
    xp, yp = sim.plush_inputs()
    print(f"{a.name}: ch={ch} gap={a.gap} MACs={macs(ch, bool(a.gap)) / 1e6:.2f}M params={sum(p.numel() for p in model.parameters()) / 1e3:.0f}k", flush=True)
    steps = a.epochs * (a.samples // 256)
    opt = torch.optim.AdamW(model.parameters(), lr=a.lr, weight_decay=5e-4)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=a.lr, total_steps=steps, pct_start=.15)
    step, log, t0 = 0, [], time.time()
    per_epoch = a.samples // 256
    dl = torch.utils.data.DataLoader(Stream(holdout, steps * 256 + 4096, 7), batch_size=256, num_workers=a.workers,
                                     drop_last=True, prefetch_factor=6)
    it = iter(dl)
    for epoch in range(a.epochs):
        model.train(); losses = []
        for _ in range(per_epoch):
            x, y = next(it)
            x = (x.to(dev, non_blocking=True).float() / 127.5 - 1).contiguous(memory_format=torch.channels_last)
            y = y.to(dev, non_blocking=True)
            if np.random.rand() < .5:  # borrado aleatorio (oclusiones)
                b = x.shape[0] // 3
                s = np.random.randint(10, 26); px, py = np.random.randint(0, 64 - s, 2)
                x[:b, :, py:py + s, px:px + s] = torch.randn(b, 3, s, s, device=dev) * .3
            loss = F.cross_entropy(model(x), y, label_smoothing=.1)
            opt.zero_grad(set_to_none=True); loss.backward(); opt.step(); sched.step(); step += 1
            d = min(.998, (1 + step) / (10 + step))
            with torch.no_grad():
                for pe, pm in zip(ema.parameters(), model.parameters()):
                    pe.mul_(d).add_(pm.detach(), alpha=1 - d)
                for be, bm in zip(ema.buffers(), model.buffers()):
                    be.copy_(bm)
            losses.append(float(loss.detach()))
        if (epoch + 1) % 5 == 0 or epoch + 1 == a.epochs:
            m = evaluate(ema, dev, xv, yv, xp, yp)
            m.update(epoch=epoch + 1, loss=round(float(np.mean(losses)), 4), min=round((time.time() - t0) / 60, 1))
            log.append(m); print(json.dumps(m), flush=True)
    torch.save(ema.state_dict(), out / "model.pt")
    cfg = dict(vars(a), macs=macs(ch, bool(a.gap)), final=log[-1])
    (out / "metrics.json").write_text(json.dumps({"config": cfg, "log": log}, indent=1), encoding="utf-8")
    print("saved", out)


if __name__ == "__main__":
    main()
