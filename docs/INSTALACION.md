# Guía de instalación

Tiempo aproximado: 1-2 horas (sin contar la impresión).

## Opción rápida: firmware ya compilado (recomendada)
No necesitas compilar nada. En `firmware/bin/` están los dos binarios listos (con sus sumas SHA-256 en `SHA256SUMS.txt`).

**Con un solo clic**: ejecuta `instalar.bat` (Windows, doble clic) o `./instalar.sh` (Linux/macOS). Instalan solos las herramientas, comprueban los archivos y te guían placa por placa con un menú. Solo necesitas Python 3 (https://www.python.org/downloads/; en Windows, marca *Add python.exe to PATH*). Con `instalar.bat /check` o `./instalar.sh --check` comprueban que todo está listo sin grabar nada.

Si prefieres hacerlo a mano:
1. Instala esptool: `pip install esptool` (necesita Python 3).
2. **Placa de la pantalla (ES3C28P)**: conéctala por USB-C y busca su puerto (`COM4`, `/dev/ttyACM0`...):
   ```bash
   esptool --chip esp32s3 --port COM4 --baud 921600 write-flash 0x0 firmware/bin/pokenet_s3_ES3C28P.bin
   ```
   (en versiones antiguas de esptool el comando es `esptool.py ... write_flash`).
3. **ESP32-CAM** (sobre su base USB "MB"):
   ```bash
   esptool --chip esp32 --port COM3 --baud 460800 write-flash 0x0 firmware/bin/pokenet_esp32cam.bin
   ```
4. Sigue con el [paso 2 (WiFi)](#2-wifi-opcional-se-configura-después-de-grabar), el [paso 5 (cableado)](#5-cablear-las-dos-placas) y el [paso 6 (prueba)](#6-primera-prueba). Si el chip no entra en modo de carga, mantén pulsado **BOOT**, pulsa **RESET** y suelta BOOT.

Los binarios se generaron con las instrucciones de abajo, con el WiFi sin configurar, la pantalla con el USB-C a la derecha (`PN_FLIP 0`) y la cámara en modo cable. Si quieres cambiar algo, compila tú (pasos 1, 3 y 4).

---

**Compilar tú mismo** (pasos 1, 3 y 4; los pasos 2, 5, 6 y 7 son para todos):

## 1. Herramientas de compilación
1. Instala [arduino-cli](https://arduino.github.io/arduino-cli/) (o usa el IDE de Arduino con las mismas placas y librerías).
2. Añade el índice de placas de Espressif e instala el core:
   ```bash
   arduino-cli config init
   arduino-cli config add board_manager.additional_urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
   arduino-cli core update-index
   arduino-cli core install esp32:esp32@4.0.0
   arduino-cli lib install "Adafruit GFX Library" "Adafruit ILI9341" "Adafruit BusIO"
   ```

## 2. WiFi (opcional, se configura después de grabar)
No hace falta tocar el código ni recompilar. El WiFi sirve para la **hora real** (la mascota la necesita para crecer) y las rutas de depuración; la cámara va por cable.
1. Con la placa encendida, conecta el móvil a la red **PokeNet-ESP32** (clave `PokeNet123`).
2. Abre `http://192.168.4.1/wifi`, escribe tu red, tu clave y tu zona horaria, y pulsa *Guardar y reiniciar*. Queda guardado en la memoria de la placa.
3. Si prefieres fijarlo al compilar: copia `firmware/esp32_bridge/secrets.example.h` a `secrets.h` y edítalo (`secrets.h` está en `.gitignore`; no lo subas).

> La clave del punto de acceso es pública. Úsalo solo para configurar y, si te preocupa, cambia `softAP(...)` en el sketch.

## 3. Grabar la placa de la pantalla (ES3C28P)
Conéctala por USB-C y mira qué puerto usa (por ejemplo `COM4` o `/dev/ttyACM0`).
```bash
arduino-cli compile --fqbn "esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom" \
  --build-property compiler.optimization_flags=-O2 --build-path firmware/esp32_bridge/build firmware/esp32_bridge
arduino-cli upload -p COM4 --fqbn "esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom" \
  --input-dir firmware/esp32_bridge/build firmware/esp32_bridge
```
- Si no entra en modo de carga: mantén pulsado **BOOT** (IO0), pulsa **RESET** y suelta BOOT.
- `PartitionScheme=custom` usa el `partitions.csv` de la carpeta del sketch (7 MB para la aplicación: los 493 sprites no caben en los 3 MB del esquema habitual).
- El `-O2` importa: la opción por defecto (`-Os`) hace la inferencia más lenta.
- Orientación: desde la propia placa, en **OPCIONES → Voltear 180** (se guarda). El valor inicial lo da `#define PN_FLIP` al inicio de `esp32_bridge.ino` (`0` = USB-C a la derecha).

## 4. Grabar la ESP32-CAM
1. Pon la ESP32-CAM **sobre su base USB (MB)** y conéctala al PC.
2. Compila y graba (en Windows usa Git Bash, o ejecuta los comandos de `cam_build.sh` a mano):
   ```bash
   ./cam_build.sh COM3
   ```
3. En este modo la cámara **no tiene WiFi**: si quieres volver a grabarla, tendrás que volver a ponerla en la base.

## 5. Cablear las dos placas
Desmonta la ESP32-CAM de su base y suelda los cables. Esquema: [`docs/esquema_conexion.png`](esquema_conexion.png).

| Placa S3 | ESP32-CAM | Color en el esquema |
|---|---|---|
| IO14 (TX) | IO13 (RX) | azul |
| IO21 (RX) | IO14 (TX) | verde |
| GND | GND | negro |
| 5V (enchufe UART) | 5V | rojo |

IO14 e IO21 están en el conector de expansión de la ES3C28P; el 5V y el GND se toman del conector UART de la misma placa (sus pines TXD/RXD no se usan). Los conectores son de 1,25 mm.

![Esquema](esquema_conexion.png)

## 6. Primera prueba
1. Alimenta la placa S3: la pantalla debe mostrar la interfaz de la Pokédex.
2. La cámara parpadea su LED 3 veces al arrancar.
3. Entra en la vista en vivo: debe verse la imagen. Pulsa **Capturar** para reconocer.
4. Diagnóstico, con la placa en tu WiFi (mira su IP en la lista de dispositivos de tu router): `http://IP_DE_LA_PLACA/status` muestra `cam_good` y `cam_bad` (paquetes correctos y erróneos); `cam_bad` debe ser 0.

## Sin ESP32-CAM: usar la webcam del PC
Alternativa por WiFi (más lenta y necesita el PC encendido):
1. Compila el firmware con `#define PN_CAM_UART 0` (inicio de `esp32_bridge.ino`) y pon tu red y la IP del PC en `secrets.h` (`PN_PC_IP`).
2. Con el PC en la misma red, ejecuta `python pc_camera_bridge.py` (sirve la cámara en el puerto 8765; necesita `opencv-python`).

## Problemas frecuentes
| Síntoma | Causa probable |
|---|---|
| "Sin imagen" en la pantalla | Cables TX/RX cruzados mal, GND sin conectar, o la cámara sin alimentación (5V). |
| Imagen muy ampliada (zoom) | El sensor recorta en tamaños pequeños. El firmware pide el tamaño `PN_CAM_SIZE 10` cada 3 s; comprueba que los cables llegan. |
| Imagen con columnas de ruido | Reinicia la cámara; si vuelve, prueba XCLK 10 MHz con `/debug/cmd`. |
| La interfaz sale del revés | Cambia `PN_FLIP` (paso 3). |
| `cam_bad` crece | Cable demasiado largo o mal soldado. Se probó a 3 Mbaud con cables cortos. |
