# Entrenar y exportar tu propio modelo (opcional)

El repositorio ya trae el modelo entrenado dentro del firmware (`firmware/esp32_bridge/model_v2.h`) y sus pesos en `runs_v2/A_24_48_96_128/`. Solo necesitas esto si quieres cambiarlo.

## Datos que hay que descargar (no se incluyen por derechos)
- Tablas de [PokeAPI](https://github.com/PokeAPI/pokeapi) en `csv/`.
- Sprites de [PokeAPI/sprites](https://github.com/PokeAPI/sprites) en `images/<id_especie>/*.png` (`extract.py` puede leerlos de un ZIP del repositorio).
- Opcional: tus propias fotos de objetos reales en `plush/` (`1.webp` … `151.webp`) como conjunto de **prueba**. Nunca se usan para entrenar.

## Pasos
```bash
pip install -r requirements.txt
python train_v2.py --name A --ch 24,48,96,128        # GPU; escribe runs_v2/A/
python export_v2.py --run runs_v2/A                   # int8 + firmware/esp32_bridge/model_v2.h

# Segundo modelo (especies 152-493; Kanto y 5.ª-9.ª generación son su clase "desconocido"):
POKENET_RANGE=152-493 python train_v2.py --name B_johto_hoenn_sinnoh --ch 24,48,96,128 --epochs 60 --holdout home
POKENET_RANGE=152-493 python export_v2.py --run runs_v2/B_johto_hoenn_sinnoh --prefix PV3_ --out firmware/esp32_bridge/model_v2b.h
# (en Windows PowerShell: $env:POKENET_RANGE="152-493" antes de cada comando)
python export_pokedex_header.py                       # nombres y tipos de los 493
python generate_pokedex_assets.py                     # fichas, ataques, evoluciones y sprites de los 493 (descarga sprites; necesita csv/)
```
Después recompila y graba el firmware ([INSTALACION.md](INSTALACION.md), paso 3).

## Cómo se entrena
Escenas sintéticas generadas por `sim.py`: sprites sobre fondos procedurales y papel, con perspectiva y efectos de cámara. La clase "desconocido" usa arte de otras generaciones y escenas vacías. La exportación hace la cuantización por canal (INT8), pliega las capas BatchNorm y simula la aritmética entera exacta de la placa, por lo que el resultado de PC y de la placa coincide (0/50 diferencias en pruebas).

## Otras herramientas
- `python app.py`: app de escritorio (Tk) para probar con archivos o webcam. Requiere `csv/`, `images/` y un modelo entrenado con `train_gpu.py`.
- `python local_camera_server.py`: sirve la webcam del PC para la placa S3 (modo `PN_CAM_UART 0`, por WiFi).
- `python query.py 25 6`: consulta Pikachu (25) en Esmeralda (grupo de versiones 6) usando `sd/`.
- `python build.py`: reconstruye `sd/` desde `csv/`.
