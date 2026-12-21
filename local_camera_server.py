"""Small offline HTTP camera bridge for the PC webcam.

It exposes the most recent JPEG as /snapshot.jpg and an MJPEG stream as
/stream.mjpg. It is intended for a local ESP32/LAN only; it has no cloud
dependency or external service.
"""
from __future__ import annotations

import json
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


import numpy as _np

# Matriz de Bayer 4x4 repetida: tramado ordenado para pasar a 8 bits sin bandas.
_DITHER = (_np.tile(_np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], _np.float32) / 16 - 0.5, (26, 40))[:101, :160])[:, :, None]


class _Handler(BaseHTTPRequestHandler):
    server_version = "PokeNetCamera/1.1"
    protocol_version = "HTTP/1.1"  # conexiones persistentes: el ESP32 no repite el handshake TCP
    disable_nagle_algorithm = True

    def log_message(self, *_args):
        return

    @property
    def bridge(self):
        return self.server.bridge  # type: ignore[attr-defined]

    def do_GET(self):  # noqa: N802
        if self.path == "/" or self.path == "/index.html":
            body = (
                "<!doctype html><meta charset='utf-8'><title>PokéNet cámara</title>"
                "<h2>PokéNet · cámara PC</h2><img src='/stream.mjpg' "
                "style='max-width:100%;height:auto'>"
            ).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/status":
            body = json.dumps(self.bridge.status(), ensure_ascii=False).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/resume":
            # The ESP32 can start a fresh live session without relying on the
            # desktop button. This clears a previous frozen capture.
            self.bridge.resume_live()
            body = b'{"live":true}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/start":
            self.bridge.request_start()
            body = b'{"starting":true}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/snapshot.jpg":
            frame = self.bridge.get_frame()
            if frame is None:
                self.send_error(503, "La cámara aún no tiene un fotograma")
                return
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(frame)))
            self.end_headers()
            self.wfile.write(frame)
            return
        if self.path == "/snapshot.rgb":
            rgb = self.bridge.get_rgb80()
            if rgb is None:
                self.send_error(503, "La camara aun no tiene un fotograma")
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(rgb)))
            self.end_headers()
            self.wfile.write(rgb)
            return
        if self.path == "/capture64.chw":
            # Entrada del clasificador: recorte cuadrado central de la webcam
            # reducido a 64x64 (INTER_AREA), RGB en planos (CHW), 12288 bytes.
            cap = self.bridge.get_cap64()
            if cap is None:
                self.send_error(503, "La camara aun no tiene un fotograma")
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(cap)))
            self.end_headers()
            self.wfile.write(cap)
            return
        if self.path == "/live.rgb332":
            # 160x101 RGB332 con tramado (16 KB), ya calculado al publicar el
            # fotograma. El ESP32 lo expande a RGB565 con una tabla y lo amplia x2.
            live = self.bridge.get_live()
            if live is None:
                self.send_error(503, "La camara aun no tiene un fotograma")
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(live)))
            self.end_headers()
            self.wfile.write(live)
            return
        if self.path == "/capture.jpg":
            frame = self.bridge.get_capture()
            if frame is None:
                self.send_error(404, "No hay captura pendiente")
                return
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(frame)))
            self.end_headers()
            self.wfile.write(frame)
            self.bridge.clear_capture()
            return
        if self.path == "/stream.mjpg":
            self.send_response(200)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "close")
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.end_headers()
            last_sequence = -1
            try:
                while self.bridge.running:
                    sequence, frame = self.bridge.wait_frame(last_sequence, timeout=2.0)
                    if frame is None:
                        continue
                    last_sequence = sequence
                    self.wfile.write(b"--frame\r\nContent-Type: image/jpeg\r\n")
                    self.wfile.write(f"Content-Length: {len(frame)}\r\n\r\n".encode())
                    self.wfile.write(frame)
                    self.wfile.write(b"\r\n")
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, TimeoutError):
                pass
            return
        self.send_error(404)


class LocalCameraServer:
    def __init__(self, host: str = "0.0.0.0", port: int = 8765, on_start=None):
        self.host = host
        self.port = port
        self.running = False
        self._bgr = None
        self._jpeg = None
        self._rgb80 = None
        self._cap64 = None
        self._live = None
        self._sequence = 0
        self._condition = threading.Condition()
        self._server = None
        self._thread = None
        self._capture = None
        self._frozen = False
        self._on_start = on_start

    def request_start(self):
        if self._on_start is not None:
            self._on_start()

    def start(self):
        if self.running:
            return
        server = ThreadingHTTPServer((self.host, self.port), _Handler)
        server.bridge = self  # type: ignore[attr-defined]
        self._server = server
        self.running = True
        self._thread = threading.Thread(target=server.serve_forever, daemon=True)
        self._thread.start()

    def publish(self, bgr_frame):
        import cv2
        import numpy as np

        if self._frozen:
            return
        h, w = bgr_frame.shape[:2]
        # Formato para la IA: toda la imagen reducida a 80x60 RGB.
        rgb80 = cv2.cvtColor(cv2.resize(bgr_frame, (80, 60), interpolation=cv2.INTER_AREA), cv2.COLOR_BGR2RGB).tobytes()
        # Vista en vivo: recorte 4:3 -> 160x120, solo las 101 filas visibles (202 px) del LCD.
        view = bgr_frame
        target = w * 3 // 4
        if target <= h:
            top = (h - target) // 2
            view = bgr_frame[top:top + target]
        else:
            width = h * 4 // 3
            left = (w - width) // 2
            view = bgr_frame[:, left:left + width]
        small = cv2.resize(view, (160, 120), interpolation=cv2.INTER_AREA)[:101]
        f = small.astype(np.float32)
        qb = np.clip(np.floor(f[:, :, 0] / 85.0 + 0.5 + _DITHER[:, :, 0]), 0, 3).astype(np.uint8)
        qg = np.clip(np.floor(f[:, :, 1] / (255 / 7) + 0.5 + _DITHER[:, :, 0]), 0, 7).astype(np.uint8)
        qr = np.clip(np.floor(f[:, :, 2] / (255 / 7) + 0.5 + _DITHER[:, :, 0]), 0, 7).astype(np.uint8)
        live = ((qr << 5) | (qg << 2) | qb).tobytes()
        side = min(h, w)
        y0, x0 = (h - side) // 2, (w - side) // 2
        sq = cv2.resize(bgr_frame[y0:y0 + side, x0:x0 + side], (64, 64), interpolation=cv2.INTER_AREA)
        cap64 = np.ascontiguousarray(cv2.cvtColor(sq, cv2.COLOR_BGR2RGB).transpose(2, 0, 1)).tobytes()
        with self._condition:
            self._cap64 = cap64
            self._bgr = bgr_frame
            self._jpeg = None
            self._rgb80 = rgb80
            self._live = live
            self._sequence += 1
            self._condition.notify_all()

    def get_frame(self):
        """JPEG del ultimo fotograma, codificado solo cuando alguien lo pide."""
        import cv2

        with self._condition:
            if self._jpeg is not None or self._bgr is None:
                return self._jpeg
            bgr, seq = self._bgr, self._sequence
        ok, encoded = cv2.imencode(".jpg", bgr, [cv2.IMWRITE_JPEG_QUALITY, 82])
        if not ok:
            return None
        data = encoded.tobytes()
        with self._condition:
            if self._sequence == seq:
                self._jpeg = data
        return data

    def get_rgb80(self):
        with self._condition:
            return self._rgb80

    def get_cap64(self):
        with self._condition:
            return self._cap64

    def get_live(self):
        with self._condition:
            return self._live

    def capture(self):
        frame = self.get_frame()
        with self._condition:
            self._capture = frame
            self._frozen = True
            self._condition.notify_all()

    def resume_live(self):
        with self._condition:
            self._frozen = False
            self._capture = None

    def get_capture(self):
        with self._condition:
            return self._capture

    def clear_capture(self):
        with self._condition:
            self._capture = None

    def wait_frame(self, previous, timeout):
        with self._condition:
            self._condition.wait_for(lambda: self._sequence != previous or not self.running, timeout)
            sequence = self._sequence
        return sequence, self.get_frame()

    def status(self):
        with self._condition:
            return {"running": self.running, "port": self.port, "frames": self._sequence,
                    "captured": self._capture is not None}

    def stop(self):
        self.running = False
        with self._condition:
            self._condition.notify_all()
        if self._server:
            self._server.shutdown()
            self._server.server_close()
            self._server = None
