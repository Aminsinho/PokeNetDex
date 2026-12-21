"""Train/evaluate the offline Kanto classifier without touching original artefacts.

Usage: .venv\\Scripts\\python.exe train_gpu.py --epochs 30
Results are written to a new runs/<timestamp>/ directory.
"""
from __future__ import annotations

import argparse
import json
import random
from datetime import datetime
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn
from PIL import Image


class Net(nn.Module):
    def __init__(self) -> None:
        super().__init__()
        layers = []
        channels = 3
        for out_channels in (16, 32, 64, 96):
            layers += [nn.Conv2d(channels, out_channels, 3, 2, 1, bias=False),
                       nn.BatchNorm2d(out_channels), nn.ReLU()]
            channels = out_channels
        self.features = nn.Sequential(*layers)
        self.classifier = nn.Sequential(nn.Flatten(), nn.Linear(864, 151))

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return self.classifier(self.features(x))


def load_image(path: Path) -> torch.Tensor:
    with Image.open(path) as source:
        im = source.convert("RGBA")
        bbox = im.getbbox()
        if bbox:
            im = im.crop(bbox)
        im.thumbnail((44, 44))
        bg = Image.new("RGB", (48, 48), "white")
        bg.paste(im, ((48 - im.width) // 2, (48 - im.height) // 2), im)
        return torch.from_numpy(np.array(bg, copy=True)).permute(2, 0, 1).float() / 127.5 - 1


def dataset(paths: list[Path], device: torch.device) -> tuple[torch.Tensor, torch.Tensor]:
    x = torch.stack([load_image(p) for p in paths]).to(device)
    y = torch.tensor([int(p.parent.name if p.parent.name.isdigit() else p.stem) - 1 for p in paths], device=device)
    return x, y


def score(net: nn.Module, x: torch.Tensor, y: torch.Tensor) -> dict[str, float | int]:
    net.eval()
    with torch.inference_mode():
        top = net(x).topk(3, dim=1).indices
    return {"samples": int(y.numel()),
            "top1": int((top[:, 0] == y).sum()),
            "top3": int((top == y[:, None]).any(1).sum()),
            "top1_pct": round(float((top[:, 0] == y).float().mean() * 100), 4),
            "top3_pct": round(float((top == y[:, None]).any(1).float().mean() * 100), 4)}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--epochs", type=int, default=30)
    ap.add_argument("--batch-size", type=int, default=64)
    args = ap.parse_args()
    if not torch.cuda.is_available():
        raise RuntimeError("CUDA no disponible: se detiene el entrenamiento; revisar torch.version.cuda y el driver.")
    device = torch.device("cuda")
    torch.manual_seed(42)
    np.random.seed(42)
    random.seed(42)
    torch.backends.cudnn.benchmark = True

    sprite_paths = sorted(
        p for p in Path("images").glob("*/*.png")
        if p.parent.name.isdigit() and 1 <= int(p.parent.name) <= 151
    )
    plush_paths = sorted(Path("plush").glob("*.webp"), key=lambda p: int(p.stem))
    if len(plush_paths) != 151 or len({int(p.stem) for p in plush_paths}) != 151:
        raise RuntimeError(f"Se esperaban 151 peluches, encontrados {len(plush_paths)}")
    if len({int(p.parent.name) for p in sprite_paths}) != 151:
        raise RuntimeError("El conjunto de sprites no contiene las 151 clases de Kanto")

    out = Path("runs") / datetime.now().strftime("%Y%m%d_%H%M%S")
    out.mkdir(parents=True, exist_ok=False)
    (out / "config.json").write_text(json.dumps({"epochs": args.epochs, "batch_size": args.batch_size,
        "device": torch.cuda.get_device_name(0), "torch": torch.__version__,
        "torch_cuda": torch.version.cuda, "train_samples": len(sprite_paths),
        "eval_samples": len(plush_paths), "seed": 42}, indent=2), encoding="utf-8")

    x_train, y_train = dataset(sprite_paths, device)
    x_plush, y_plush = dataset(plush_paths, device)
    net = Net().to(device)
    opt = torch.optim.AdamW(net.parameters(), lr=0.003)
    log = []
    for epoch in range(args.epochs):
        net.train()
        order = torch.randperm(len(y_train), device=device)
        last_loss = None
        for idx in order.split(args.batch_size):
            x = x_train[idx]
            if torch.rand((), device=device) < 0.5:
                x = x.flip(3)
            shift = torch.randint(-2, 3, (2,), device=device).tolist()
            x = x.roll(tuple(shift), (2, 3)) + torch.randn_like(x) * 0.04
            loss = nn.functional.cross_entropy(net(x), y_train[idx])
            opt.zero_grad(set_to_none=True)
            loss.backward()
            opt.step()
            last_loss = float(loss.detach())
        if (epoch + 1) % 5 == 0 or epoch == args.epochs - 1:
            print(f"epoch {epoch + 1}/{args.epochs} loss {last_loss:.6f}", flush=True)
            log.append({"epoch": epoch + 1, "loss": last_loss})

    # Keep evaluation isolated: plush images never enter the optimizer.
    metrics = {"sprites_train": score(net, x_train, y_train), "plush_reserved_eval": score(net, x_plush, y_plush)}
    by_type = {}
    for kind, paths, x, y in [("plush", plush_paths, x_plush, y_plush)]:
        by_type[kind] = metrics["plush_reserved_eval"]
    for stem in sorted({p.stem for p in sprite_paths}):
        selected = [i for i, p in enumerate(sprite_paths) if p.stem == stem]
        by_type[f"sprite:{stem}"] = score(net, x_train[selected], y_train[selected])
    metrics["by_image_type"] = by_type
    torch.save(net.state_dict(), out / "kanto_gpu.pt")
    (out / "training_log.json").write_text(json.dumps(log, indent=2), encoding="utf-8")
    (out / "metrics.json").write_text(json.dumps(metrics, indent=2), encoding="utf-8")
    print(json.dumps(metrics, indent=2))
    print(f"run_dir={out}")


if __name__ == "__main__":
    main()
