# Lista de piezas

## Electrónica
| Cant. | Pieza | Notas |
|---|---|---|
| 1 | **Pantalla ESP32-S3 de 2,8" con táctil** | [Freenove ESP32-S3 Display 2,8" 240×320 (Amazon.es)](https://www.amazon.es/dp/B0FSQF6FKN) o la LCDWiki **ES3C28P**, con la que se desarrolló el proyecto. ESP32-S3 N16R8 (16 MB flash, 8 MB PSRAM octal), ILI9341 320×240, táctil capacitivo FT6336, ranura microSD, USB-C. Los pines de la Freenove FNK0104B coinciden con los que usa el firmware (LCD 10/46/12/11/13/45, táctil 16/15/18/17, conectores IO14/IO21, UART 43/44), según [su documentación](https://randomnerdtutorials.com/freenove-esp32-s3-display-capacitive-touchscreen-fnk0104b/). Comprueba que tu anuncio sea la versión de **2,8" con ESP32-S3**: las de 3,5" y 4" usan otros pines y no valen. |
| 1 | **ESP32-CAM** | [ESP32-CAM (Amazon.es)](https://www.amazon.es/dp/B0FX4LFTG2). No pude comprobar si el anuncio incluye la **base USB "MB"**: la necesitas (o un programador FTDI) para grabarla. El proyecto se desarrolló con un sensor **GC2145**; con **OV2640** debería funcionar, pero **no se ha probado**. |
| 4 | Cables finos (30 AWG) | Para soldar a la ESP32-CAM: 5 V, GND, IO13, IO14. Con pines y dupont **no cabe** en la carcasa. |
| 1 | Cable USB-C de datos | Programar la placa S3 y alimentarla. |
| 1 | Batería LiPo 3,7 V (opcional) | La carcasa prevé 50 × 30 × 9 mm (medida provisional). **Comprueba la polaridad del conector de tu placa** antes de enchufarla. |
| 1 | Tarjeta microSD (opcional) | El firmware actual **no la usa**: los datos de la Pokédex van dentro de la memoria flash. |

## Carcasa (impresa en 3D)
| Cant. | Pieza |
|---|---|
| 1 | `case/pokedex_front.stl` (tapa frontal) |
| 1 | `case/pokedex_back.stl` (tapa trasera) |
| 4 | Tornillos **M3 × 20** (atraviesan los agujeros de la placa) |
| 4 | Tornillos **M3 × 10** (cierran la zona de la cámara) |

Impresión: PLA o PETG, capa 0,2 mm, 3 paredes, relleno 15-20 %, sin soportes. Detalles en [case/README.md](../case/README.md).

> Los enlaces son directos, sin código de afiliado. Los precios y la disponibilidad cambian; no pude abrir los anuncios para comprobar su ficha técnica, así que verifica el modelo exacto antes de comprar.
>
> **Carcasa**: las medidas de `case/` están hechas para la placa ES3C28P (86 × 50 mm, agujeros a 78 × 42 mm). No he comprobado que la Freenove tenga **exactamente** el mismo tamaño y posición de agujeros: mídela antes de imprimir.

## Herramientas
- Soldador y estaño (para los 4 cables de la cámara).
- Destornillador Phillips pequeño.
- Un PC con **arduino-cli** o el IDE de Arduino.
- Opcional, para entrenar: Python 3.12 y una GPU NVIDIA con CUDA.

## Software y librerías (versiones con las que se probó)
- Core **esp32 de Espressif 4.0.0** (`esp32:esp32`).
- Adafruit GFX Library 1.12.6, Adafruit ILI9341 1.6.3, Adafruit BusIO 1.17.4.
