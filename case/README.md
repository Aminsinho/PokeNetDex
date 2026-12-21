# Carcasa

Carcasa de dos piezas para la placa ES3C28P + ESP32-CAM + batería LiPo. Medida exterior: **136,8 × 60 × 25,6 mm**. USB-C a la **derecha** (con `PN_FLIP 0` en el firmware la interfaz sale derecha). La cámara mira hacia atrás.

> Estado: diseño generado y comprobado en 3D (mallas estancas, sin solapes entre piezas), **sin probar todavía sobre las piezas reales**. Varias medidas son estimaciones (ver abajo). Imprime primero la tapa trasera a baja calidad para comprobar cámara y batería.

![Vista](pokedex_render.png)
![Corte](pokedex_preview.png)

## Archivos
- `pokedex_front.stl`: tapa frontal con la ventana de la pantalla. Se imprime con la cara de la pantalla sobre la cama.
- `pokedex_back.stl`: tapa trasera con el agujero de la cámara. Se imprime con la pared trasera sobre la cama.
- `make_case.py`: generador paramétrico. Cambia las medidas del bloque de parámetros y ejecuta `python make_case.py .` (necesita `trimesh`, `shapely`, `manifold3d`; ver `requirements.txt`). `preview.py` y `render.py` generan las imágenes.

## Impresión (sin soportes)
PLA o PETG, boquilla 0,4 mm, capa 0,2 mm, 3 paredes, relleno 15-20 %. Las holguras (0,2-0,4 mm) ya están incluidas.

## Tornillos (M3, cabeza cilíndrica o alomada)
- 4 × **M3 × 20**: cierran la carcasa pasando por los agujeros de la placa hasta las columnas de la tapa frontal. M3×18 sirve; **M3×25 no** (atraviesa la cara frontal).
- 4 × **M3 × 10**: cierran la zona de la cámara.

## Montaje
1. Pon la placa S3 sobre la tapa frontal: el cristal en la ventana y el USB-C a la derecha.
2. Coloca la ESP32-CAM en la zona izquierda con la lente hacia atrás. Los 4 cables deben ir **soldados** directamente (con pines y dupont no cabe).
3. La batería va detrás de la placa, entre las guías.
4. Cierra con la tapa trasera y atornilla.

## Medidas que debes comprobar antes de imprimir (son suposiciones)
- **Batería**: se asume 50 × 30 × 9 mm (`BAT_L`, `BAT_W`, `BAT_T`).
- **ESP32-CAM**: 27 × 40,5 mm y 13 mm de grosor hasta lo alto de la lente; lente a 9,2 mm del extremo corto y centrada en el ancho. El agujero es de 16 mm (admite ±3 mm).
- **Tarjeta SD**: muesca de 17 mm a 49 mm del extremo del USB-C (±8 mm).
- **Botones RESET/BOOT**: los agujeros de 3,6 mm están en la tapa trasera, cerca del extremo del USB-C. En la placa real los botones están a cada lado del USB-C: revísalo antes de imprimir.
- No hay agujeros de altavoz ni de micrófono.

## Licencia
[CC BY-NC 4.0](LICENSE.md): puedes imprimirla y modificarla citando el proyecto, pero no venderla.
