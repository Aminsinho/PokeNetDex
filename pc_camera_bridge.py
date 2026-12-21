"""Sirve la webcam del PC a la placa S3 sin abrir la app de pruebas (modo PN_CAM_UART 0, por WiFi).

Uso:  python pc_camera_bridge.py [indice_camara]      (Ctrl+C para parar)
Escucha en el puerto 8765; la placa pide /live.rgb332 y /capture64.chw.
"""
import sys
import time

import cv2

from local_camera_server import LocalCameraServer

index = int(sys.argv[1]) if len(sys.argv) > 1 else 0
camera = cv2.VideoCapture(index, cv2.CAP_DSHOW)
if not camera.isOpened():
    sys.exit(f"No se pudo abrir la camara {index}. Prueba con otro indice o cierra otras apps que la usen.")
camera.set(cv2.CAP_PROP_FOURCC, cv2.VideoWriter_fourcc(*"MJPG"))
camera.set(cv2.CAP_PROP_FRAME_WIDTH, 640)
camera.set(cv2.CAP_PROP_FRAME_HEIGHT, 480)
camera.set(cv2.CAP_PROP_FPS, 30)
camera.set(cv2.CAP_PROP_BUFFERSIZE, 1)

server = LocalCameraServer()
server.start()
print(f"Camara {index} servida en http://0.0.0.0:8765  (Ctrl+C para parar)", flush=True)
try:
    while True:
        ok, frame = camera.read()
        if not ok:
            time.sleep(0.01)
            continue
        server.publish(frame)
except KeyboardInterrupt:
    pass
finally:
    server.stop()
    camera.release()
