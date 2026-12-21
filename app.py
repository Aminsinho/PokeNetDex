"""Local PokéNet test application.

No training is performed here. The app only loads existing checkpoints, evaluates
the reserved plush set, and performs interactive inference from files/webcam.
"""
from __future__ import annotations

import argparse
import csv
import json
import socket
import threading
import time
from pathlib import Path
import tkinter as tk
from tkinter import filedialog, messagebox, ttk
from tkinter.scrolledtext import ScrolledText

import cv2
import numpy as np
import torch
from PIL import Image, ImageTk
from torch.ao.quantization import get_default_qconfig_mapping
from torch.ao.quantization.quantize_fx import convert_fx, prepare_fx
from torchvision.models import ResNet18_Weights, resnet18

from train_gpu import Net, load_image
from local_camera_server import LocalCameraServer


ROOT = Path(__file__).resolve().parent
RUN = ROOT / "runs" / "20261220_130355"
DEVICE = torch.device("cuda" if torch.cuda.is_available() else "cpu")
CONFIDENCE_THRESHOLD = 0.35


def names_kanto() -> list[str]:
    result = [f"#{i:03d}" for i in range(1, 152)]
    with (ROOT / "csv" / "pokemon_species_names.csv").open(encoding="utf-8-sig", newline="") as f:
        for row in csv.DictReader(f):
            if row["local_language_id"] == "9" and 1 <= int(row["pokemon_species_id"]) <= 151:
                result[int(row["pokemon_species_id"]) - 1] = row["name"]
    return result


NAMES = names_kanto()


def original_net() -> torch.nn.Module:
    layers = []
    channels = 3
    for out_channels in (16, 32, 64, 96):
        layers += [torch.nn.Conv2d(channels, out_channels, 3, 2, 1, bias=False),
                   torch.nn.BatchNorm2d(out_channels), torch.nn.ReLU()]
        channels = out_channels
    return torch.nn.Sequential(*layers, torch.nn.Flatten(), torch.nn.Linear(864, 151))


def preprocess_image(image: Image.Image) -> torch.Tensor:
    im = image.convert("RGBA")
    bbox = im.getbbox()
    if bbox:
        im = im.crop(bbox)
    im.thumbnail((44, 44))
    bg = Image.new("RGB", (48, 48), "white")
    bg.paste(im, ((48 - im.width) // 2, (48 - im.height) // 2), im)
    array = np.array(bg, copy=True)
    return torch.from_numpy(array).permute(2, 0, 1).float() / 127.5 - 1


class Predictor:
    def __init__(self) -> None:
        self.models: dict[str, tuple[torch.nn.Module, torch.device]] = {}
        self.screen_matcher = ScreenMatcher()
        self._load_float("Último entrenamiento", RUN / "kanto_gpu.pt", DEVICE)
        if (ROOT / "kanto.pt").exists():
            self._load_original(ROOT / "kanto.pt", DEVICE)
        int8_path = RUN / "kanto_int8_reference.pt"
        if int8_path.exists():
            try:
                self._load_int8(int8_path)
            except Exception as exc:
                print(f"INT8 no cargable: {exc}")

    def available_names(self) -> list[str]:
        return ["Cámara/pantalla"] + list(self.models)

    def _load_float(self, name: str, path: Path, device: torch.device) -> None:
        model = Net().to(device).eval()
        model.load_state_dict(torch.load(path, map_location=device, weights_only=True))
        self.models[name] = (model, device)

    def _load_original(self, path: Path, device: torch.device) -> None:
        model = original_net().to(device).eval()
        model.load_state_dict(torch.load(path, map_location=device, weights_only=True))
        self.models["Modelo original"] = (model, device)

    def _load_int8(self, path: Path) -> None:
        model = Net().cpu().eval()
        example = torch.zeros(1, 3, 48, 48)
        prepared = prepare_fx(model, get_default_qconfig_mapping("x86"), (example,))
        calibration_path = RUN / "espdl_calibration" / "representative_input.pt"
        if calibration_path.exists():
            calibration = torch.load(calibration_path, map_location="cpu", weights_only=True)
            with torch.inference_mode():
                for batch in calibration.split(64):
                    prepared(batch)
        quantized = convert_fx(prepared)
        quantized.load_state_dict(torch.load(path, map_location="cpu", weights_only=True))
        self.models["INT8 cuantizado"] = (quantized.eval(), torch.device("cpu"))

    def predict(self, image: Image.Image, model_name: str) -> tuple[list[tuple[int, float]], float]:
        if model_name == "Cámara/pantalla":
            return self.screen_matcher.predict(image)
        model, device = self.models[model_name]
        x = preprocess_image(image).unsqueeze(0).to(device)
        if device.type == "cuda":
            torch.cuda.synchronize()
        start = time.perf_counter()
        with torch.inference_mode():
            probabilities = torch.softmax(model(x), dim=1)[0]
        if device.type == "cuda":
            torch.cuda.synchronize()
        elapsed = (time.perf_counter() - start) * 1000
        values, indices = probabilities.topk(3)
        return [(int(i) + 1, float(v) * 100) for v, i in zip(values.cpu(), indices.cpu())], elapsed


class ScreenMatcher:
    """Photo/screen retrieval model using local official-artwork templates."""
    def __init__(self) -> None:
        self.device = DEVICE
        weights = ResNet18_Weights.DEFAULT
        model = resnet18(weights=weights)
        model.fc = torch.nn.Identity()
        self.model = model.to(self.device).eval()
        self.transform = weights.transforms()
        templates, ids = [], []
        for dex in range(1, 152):
            path = ROOT / "images" / str(dex) / "official-artwork.png"
            if path.exists():
                templates.append(self.transform(Image.open(path).convert("RGB")))
                ids.append(dex)
        with torch.inference_mode():
            features = self.model(torch.stack(templates).to(self.device))
            self.features = torch.nn.functional.normalize(features, dim=1)
        self.ids = ids

    def predict(self, image: Image.Image) -> tuple[list[tuple[int, float]], float]:
        started = time.perf_counter()
        candidates = [image.convert("RGB")]
        w, h = image.size
        if w > 20 and h > 20:
            candidates.append(image.crop((int(w * .08), int(h * .06), int(w * .92), int(h * .94))).convert("RGB"))
            side = int(min(w, h) * .86)
            candidates.append(image.crop(((w - side) // 2, (h - side) // 2,
                                          (w + side) // 2, (h + side) // 2)).convert("RGB"))
        with torch.inference_mode():
            batch = torch.stack([self.transform(c) for c in candidates]).to(self.device)
            query = torch.nn.functional.normalize(self.model(batch), dim=1)
            # Max over crops keeps the best screen/object framing.
            similarity = (query @ self.features.T).max(dim=0).values
            values, indices = similarity.topk(3)
        # Similarity is deliberately shown as a match score, not a calibrated probability.
        result = [(self.ids[int(i)], float(max(0.0, min(100.0, (v.item() - .55) * 250))))
                  for v, i in zip(values.cpu(), indices.cpu())]
        if self.device.type == "cuda":
            torch.cuda.synchronize()
        return result, (time.perf_counter() - started) * 1000


def evaluate_and_report() -> tuple[dict, np.ndarray]:
    """Evaluate the latest float checkpoint on plush images and write a full matrix."""
    model = Net().to(DEVICE).eval()
    model.load_state_dict(torch.load(RUN / "kanto_gpu.pt", map_location=DEVICE, weights_only=True))
    paths = sorted((ROOT / "plush").glob("*.webp"), key=lambda p: int(p.stem))
    x = torch.stack([load_image(p) for p in paths]).to(DEVICE)
    y = torch.tensor([int(p.stem) - 1 for p in paths], device=DEVICE)
    with torch.inference_mode():
        logits = model(x)
        probabilities = torch.softmax(logits, dim=1)
        predictions = logits.argmax(1)
        loss = torch.nn.functional.cross_entropy(logits, y).item()
    matrix = np.zeros((151, 151), dtype=np.int64)
    for truth, prediction in zip(y.cpu().numpy(), predictions.cpu().numpy()):
        matrix[truth, prediction] += 1
    csv_path = RUN / "confusion_matrix_plush.csv"
    with csv_path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(["true\\pred", *range(1, 152)])
        for row_id, row in enumerate(matrix, 1):
            writer.writerow([row_id, *row.tolist()])
    top_confusions = []
    for truth in range(151):
        for prediction in range(151):
            if truth != prediction and matrix[truth, prediction]:
                top_confusions.append((int(matrix[truth, prediction]), truth + 1, prediction + 1))
    top_confusions.sort(reverse=True)
    metrics = json.loads((RUN / "metrics.json").read_text(encoding="utf-8"))
    config = json.loads((RUN / "config.json").read_text(encoding="utf-8"))
    training_log = json.loads((RUN / "training_log.json").read_text(encoding="utf-8"))
    report = {
        "training": {"epochs": config["epochs"], "final_logged_loss": training_log[-1]["loss"],
                      "model_size_bytes": (RUN / "kanto_gpu.pt").stat().st_size},
        "reserved_plush_evaluation": metrics["plush_reserved_eval"],
        "measured_plush_cross_entropy": loss,
        "confusion_matrix": str(csv_path),
        "largest_confusions": [{"count": count, "true": truth, "predicted": prediction}
                               for count, truth, prediction in top_confusions[:15]],
        "device": str(DEVICE),
    }
    (RUN / "evaluation_report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    return report, matrix


class App:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        self.root.title("PokéNet · pruebas locales")
        self.root.geometry("1280x820")
        self.predictor = Predictor()
        self.report, self.matrix = evaluate_and_report()
        self.camera = None
        self._capture_thread = None
        self._latest_frame = None
        self._frame_lock = threading.Lock()
        self.camera_running = False
        self.local_camera_server = LocalCameraServer(on_start=self.request_camera_start)
        # Keep the local control endpoint alive even before the webcam is
        # opened, so the ESP32 can start a session from its own touchscreen.
        try:
            self.local_camera_server.start()
        except OSError:
            pass
        self.current_image = None
        self.preview = None
        self.camera_input = False
        self.camera_paused = False
        self.model_name = tk.StringVar(value="Último entrenamiento")
        self.threshold = tk.DoubleVar(value=CONFIDENCE_THRESHOLD)
        self.status = tk.StringVar(value=f"Listo · dispositivo: {DEVICE}")
        self._build()

    def request_camera_start(self) -> None:
        """Schedule webcam access on Tk's main thread from an HTTP worker."""
        self.root.after(0, self.start_camera)

    def _build(self) -> None:
        header = ttk.Frame(self.root, padding=10)
        header.pack(fill="x")
        ttk.Label(header, text="PokéNet", font=("Segoe UI", 22, "bold")).pack(side="left")
        ttk.Label(header, text="Clasificador offline · sin reentrenar", foreground="#555").pack(side="left", padx=15)
        ttk.Label(header, textvariable=self.status).pack(side="right")

        controls = ttk.LabelFrame(self.root, text="Entrada y modelo", padding=8)
        controls.pack(fill="x", padx=10, pady=(0, 8))
        ttk.Button(controls, text="Cargar imagen…", command=self.load_file).pack(side="left")
        ttk.Button(controls, text="Scan - camara PC", command=self.start_camera).pack(side="left", padx=5)
        ttk.Button(controls, text="Capturar y analizar", command=self.capture_camera).pack(side="left", padx=5)
        ttk.Button(controls, text="Abrir servidor local", command=self.open_camera_server).pack(side="left", padx=5)
        ttk.Button(controls, text="Detener webcam", command=self.stop_camera).pack(side="left")
        ttk.Label(controls, text="Modelo:").pack(side="left", padx=(25, 4))
        ttk.Combobox(controls, textvariable=self.model_name, values=self.predictor.available_names(), state="readonly", width=24).pack(side="left")
        ttk.Label(controls, text="Umbral no identificado:").pack(side="left", padx=(25, 4))
        ttk.Scale(controls, from_=0.05, to=0.95, variable=self.threshold, orient="horizontal", length=130).pack(side="left")
        ttk.Button(controls, text="Comparar original vs INT8", command=self.compare_models).pack(side="right", padx=5)

        body = ttk.PanedWindow(self.root, orient="horizontal")
        body.pack(fill="both", expand=True, padx=10, pady=(0, 10))
        left = ttk.Frame(body, padding=6)
        right = ttk.Frame(body, padding=6)
        body.add(left, weight=1)
        body.add(right, weight=1)
        self.image_label = ttk.Label(left, text="Carga una imagen o pulsa Scan - camara PC", anchor="center")
        self.image_label.pack(fill="both", expand=True)
        self.result_box = ttk.LabelFrame(left, text="Top-3", padding=8)
        self.result_box.pack(fill="x", pady=(8, 0))
        self.result_labels = []
        for _ in range(3):
            label = ttk.Label(self.result_box, text="—", font=("Segoe UI", 12))
            label.pack(anchor="w", pady=2)
            self.result_labels.append(label)
        self.latency_label = ttk.Label(self.result_box, text="Inferencia: —")
        self.latency_label.pack(anchor="w", pady=(5, 0))
        self.compare_label = ttk.Label(self.result_box, text="Comparación: carga una imagen para activar", wraplength=600)
        self.compare_label.pack(anchor="w", pady=(5, 0))

        ttk.Label(right, text="Informe del último entrenamiento", font=("Segoe UI", 13, "bold")).pack(anchor="w")
        self.report_text = ScrolledText(right, height=28, width=70, wrap="word", font=("Consolas", 9))
        self.report_text.pack(fill="both", expand=True, pady=5)
        self.report_text.insert("1.0", self.report_text_content())
        self.report_text.configure(state="disabled")
        ttk.Button(right, text="Abrir matriz completa CSV", command=self.open_matrix).pack(anchor="e")

    def report_text_content(self) -> str:
        training = self.report["training"]
        evaluation = self.report["reserved_plush_evaluation"]
        lines = [
            f"Épocas: {training['epochs']}",
            f"Pérdida final registrada: {training['final_logged_loss']:.8f}",
            f"Tamaño del modelo float: {training['model_size_bytes']:,} bytes",
            "",
            "EVALUACIÓN RESERVADA: PELUCHES (151 imágenes)",
            f"Top-1: {evaluation['top1']}/151 ({evaluation['top1_pct']:.2f} %)",
            f"Top-3: {evaluation['top3']}/151 ({evaluation['top3_pct']:.2f} %)",
            f"Cross-entropy medida: {self.report['measured_plush_cross_entropy']:.6f}",
            "",
            "MATRIZ DE CONFUSIÓN",
            "Filas = clase real; columnas = predicción.",
            f"CSV completo: {self.report['confusion_matrix']}",
            "Errores más frecuentes:",
        ]
        for item in self.report["largest_confusions"][:10]:
            lines.append(f"  #{item['true']:03d} {NAMES[item['true']-1]} → #{item['predicted']:03d} {NAMES[item['predicted']-1]}: {item['count']}")
        lines += ["", "Comparación disponible: Último entrenamiento, Modelo original e INT8 cuantizado.", "El rendimiento ESP32-S3 no está medido en placa."]
        return "\n".join(lines)

    def load_file(self) -> None:
        path = filedialog.askopenfilename(filetypes=[("Imágenes", "*.png *.jpg *.jpeg *.webp *.bmp"), ("Todos", "*.*")])
        if path:
            with Image.open(path) as image:
                # Transparent PNG sprites match the training domain. JPEGs,
                # screenshots and opaque photos get the stricter OOD guard.
                sprite_like = False
                if image.mode in ("RGBA", "LA"):
                    alpha = image.getchannel("A")
                    sprite_like = alpha.getextrema()[0] < 255
                if not sprite_like:
                    self.model_name.set("Cámara/pantalla")
                self.show_prediction(image.copy(), sprite_like=sprite_like)

    def show_prediction(self, image: Image.Image, sprite_like: bool = False, keep_camera: bool = False) -> None:
        if not keep_camera:
            self.stop_camera()
        self.camera_input = not sprite_like
        self.current_image = image.copy()
        display = image.copy()
        display.thumbnail((620, 480))
        self.preview = ImageTk.PhotoImage(display)
        self.image_label.configure(image=self.preview, text="")
        predictions, elapsed = self.predictor.predict(image, self.model_name.get())
        threshold = self.threshold.get() * 100
        if predictions[0][1] < threshold:
            reason = "coincidencia insuficiente" if self.model_name.get() == "Cámara/pantalla" else ("foto/webcam fuera del dominio" if self.camera_input else "confianza insuficiente")
            self.result_labels[0].configure(text=f"Pokémon no identificado · {reason} ({predictions[0][1]:.2f} %)", foreground="#b00020")
        else:
            self.result_labels[0].configure(text=self.format_prediction(1, predictions[0]), foreground="black")
        for index in (1, 2):
            self.result_labels[index].configure(text=self.format_prediction(index + 1, predictions[index]), foreground="black")
        self.latency_label.configure(text=f"Inferencia: {elapsed:.2f} ms · {self.model_name.get()}")
        self.status.set("Predicción completada · las fotos/webcam requieren validación de dominio")

    def format_prediction(self, rank: int, prediction: tuple[int, float]) -> str:
        dex, confidence = prediction
        return f"{rank}. #{dex:03d} {NAMES[dex - 1]} · {confidence:.2f} %"

    def compare_models(self) -> None:
        if self.current_image is None:
            messagebox.showinfo("Comparación", "Carga primero una imagen o toma un fotograma de la webcam.")
            return
        lines = []
        for name in ("Modelo original", "INT8 cuantizado"):
            if name not in self.predictor.models:
                lines.append(f"{name}: no disponible")
                continue
            predictions, elapsed = self.predictor.predict(self.current_image, name)
            lines.append(f"{name}: #{predictions[0][0]:03d} {NAMES[predictions[0][0]-1]} ({predictions[0][1]:.2f} %) · {elapsed:.2f} ms")
        self.compare_label.configure(text="Comparación:\n" + "\n".join(lines))

    def start_camera(self) -> None:
        if self.camera_running:
            return
        self.camera = cv2.VideoCapture(0, cv2.CAP_DSHOW)
        if self.camera.isOpened():
            # 640x480 a 30 fps; MJPG evita el limite de ancho de banda USB de YUY2.
            self.camera.set(cv2.CAP_PROP_FOURCC, cv2.VideoWriter_fourcc(*"MJPG"))
            self.camera.set(cv2.CAP_PROP_FRAME_WIDTH, 640)
            self.camera.set(cv2.CAP_PROP_FRAME_HEIGHT, 480)
            self.camera.set(cv2.CAP_PROP_FPS, 30)
            self.camera.set(cv2.CAP_PROP_BUFFERSIZE, 1)
        if not self.camera.isOpened():
            messagebox.showerror("Webcam", "No se pudo abrir la webcam.")
            self.camera.release()
            self.camera = None
            return
        self.camera_running = True
        self.camera_paused = False
        self.local_camera_server.resume_live()
        try:
            self.local_camera_server.start()
        except OSError as exc:
            self.camera.release()
            self.camera = None
            self.camera_running = False
            messagebox.showerror("Servidor local", f"No se pudo abrir el puerto 8765:\n{exc}")
            return
        if "Cámara/pantalla" in self.predictor.available_names():
            self.model_name.set("Cámara/pantalla")
        self.status.set("Scan activo - camara del PC en tiempo real")
        self.camera_loop()

    def _capture_worker(self) -> None:
        """Lee la webcam a su ritmo y publica cada fotograma para el ESP32."""
        camera = self.camera
        while self.camera_running and camera is not None:
            ok, frame = camera.read()
            if not ok:
                time.sleep(0.01)
                continue
            self.local_camera_server.publish(frame)
            with self._frame_lock:
                self._latest_frame = frame

    def camera_loop(self) -> None:
        """Refresco de la ventana: solo muestra el ultimo fotograma (mas lento que la captura)."""
        if not self.camera_running or self.camera is None:
            return
        if self._capture_thread is None:
            self._capture_thread = threading.Thread(target=self._capture_worker, daemon=True)
            self._capture_thread.start()
        with self._frame_lock:
            frame = self._latest_frame
        if frame is not None and not self.camera_paused:
            self.show_camera_frame(Image.fromarray(cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)))
        self.root.after(120, self.camera_loop)

    def show_camera_frame(self, image: Image.Image) -> None:
        self.camera_input = True
        self.current_image = image.copy()
        display = image.copy()
        display.thumbnail((620, 430))
        self.preview = ImageTk.PhotoImage(display)
        self.image_label.configure(image=self.preview, text="")
        self.status.set("Cámara en directo · pulsa Capturar y analizar")

    def capture_camera(self) -> None:
        if not self.camera_running or self.current_image is None:
            messagebox.showinfo("Cámara", "Pulsa primero Scan - camara PC.")
            return
        captured = self.current_image.copy()
        self.local_camera_server.capture()
        self.camera_paused = True
        self.show_prediction(captured, sprite_like=False, keep_camera=True)
        self.status.set("Captura procesada · pulsa Scan para volver al directo")
        threshold = self.threshold.get() * 100
        if predictions[0][1] < threshold:
            self.result_labels[0].configure(text=f"Pokémon no identificado · coincidencia insuficiente ({predictions[0][1]:.2f} %)", foreground="#b00020")
        else:
            self.result_labels[0].configure(text=self.format_prediction(1, predictions[0]), foreground="black")
        for index in (1, 2):
            self.result_labels[index].configure(text=self.format_prediction(index + 1, predictions[index]), foreground="black")
        self.latency_label.configure(text=f"Inferencia: {elapsed:.2f} ms · {self.model_name.get()}")

    def stop_camera(self) -> None:
        self.camera_running = False
        self.camera_paused = False
        if self._capture_thread is not None:
            self._capture_thread.join(timeout=1.5)
            self._capture_thread = None
        if self.camera is not None:
            self.camera.release()
            self.camera = None
        self._latest_frame = None
        self.local_camera_server.resume_live()

    def open_camera_server(self) -> None:
        if not self.local_camera_server.running:
            messagebox.showinfo("Servidor local", "Pulsa primero Scan - camara PC para publicar la cámara.")
            return
        try:
            # Resolve the interface used for the LAN, avoiding loopback and
            # virtual adapters such as Tailscale when the ESP32 is on Wi-Fi.
            probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            probe.connect(("8.8.8.8", 80))
            local_ip = probe.getsockname()[0]
            probe.close()
        except OSError:
            local_ip = socket.gethostbyname(socket.gethostname())
        messagebox.showinfo(
            "Servidor local de cámara",
            "Cámara PC publicada en:\n"
            "http://127.0.0.1:8765/\n"
            f"http://{local_ip}:8765/\n\n"
            "Para el ESP32 usa la segunda dirección si está en la misma red Wi-Fi.\n"
            "Fotograma: /snapshot.jpg\nVídeo MJPEG: /stream.mjpg",
        )

    def open_matrix(self) -> None:
        window = tk.Toplevel(self.root)
        window.title("Matriz de confusión · peluches reservados")
        text = ScrolledText(window, width=110, height=35, font=("Consolas", 8))
        text.pack(fill="both", expand=True)
        text.insert("1.0", "Filas=real, columnas=predicción; diagonal = aciertos\n\n")
        text.insert("end", "     " + " ".join(f"{i:3d}" for i in range(1, 152)) + "\n")
        for i, row in enumerate(self.matrix, 1):
            text.insert("end", f"{i:3d}:" + " ".join(f"{value:3d}" for value in row) + "\n")
        text.configure(state="disabled")

    def close(self) -> None:
        self.stop_camera()
        self.root.destroy()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--report-only", action="store_true")
    args = parser.parse_args()
    report, _ = evaluate_and_report()
    if args.report_only:
        print(json.dumps(report, indent=2))
        return
    root = tk.Tk()
    app = App(root)
    root.protocol("WM_DELETE_WINDOW", app.close)
    root.mainloop()


if __name__ == "__main__":
    main()
