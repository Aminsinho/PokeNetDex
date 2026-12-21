# PokeNetDex

Una **Pokédex de bolsillo que funciona sin internet**: apuntas la cámara a un peluche o una figura de la primera generación (Kanto, 151 especies) y una red neuronal pequeña, cuantizada a INT8 y ejecutada en un **ESP32-S3**, dice cuál es. Después puedes consultar su ficha, sus movimientos y su evolución con una interfaz inspirada en la Pokédex de HeartGold/SoulSilver. Incluye también un modo mascota tipo Tamagotchi.

> Prototipo de aficionado. Funciona en hardware real, pero el reconocimiento no es perfecto (ver [Rendimiento](#rendimiento)).

## Qué hace
- **Reconoce** los 151 Pokémon de Kanto (más una clase "desconocido") a partir de la cámara, todo en el propio chip (~200 ms por inferencia).
- **Pokédex offline de 493 Pokémon (Kanto a Sinnoh, hasta Diamante/Perla)**: ficha, tipos, ataques del juego de origen de cada especie (Rojo/Azul, Oro/Plata, Rubí/Zafiro o Diamante/Perla) y cadena de evolución, con navegación táctil. Toca el título de una ficha para saltar a la siguiente generación.
- **Reconocimiento por cámara**: sigue siendo de los **151 de Kanto**. Ampliarlo a 493 exigiría reentrenar y probarlo con fotos reales de esas generaciones, que no tengo.
- **Mascota**: adopta un Pokémon tocando dos veces su sprite; tiene necesidades, ensucia, sube de nivel con las horas y evoluciona (estado guardado en la memoria flash).
- **Pestaña OPCIONES** en el menú principal, con el interruptor **Voltear 180** (pantalla y táctil; se guarda y sobrevive a los reinicios).
- **Modo suspensión**: tras 5 minutos sin tocar la pantalla se apaga la retroiluminación y baja la CPU; un toque la despierta (ese primer toque no pulsa nada) y la mascota sigue viva mientras tanto.
- **Vista en vivo** de la cámara en la pantalla (~2,5 fotogramas/s en el modo de campo completo).
- **Herramientas de PC**: entrenamiento con simulador de cámara, exportación a INT8 con simulación entera exacta y app de pruebas.

## Hardware (resumen)
| Pieza | Para qué |
|---|---|
| Pantalla ESP32-S3 2,8" táctil: [Freenove (Amazon.es)](https://www.amazon.es/dp/B0FSQF6FKN) o LCDWiki **ES3C28P** | Cerebro, pantalla y táctil |
| [ESP32-CAM (Amazon.es)](https://www.amazon.es/dp/B0FX4LFTG2) | Cámara |
| 4 cables, soldados | Enlace por UART entre las dos placas |
| Batería LiPo 3,7 V (opcional) | Uso portátil |
| Cable USB-C | Programar y alimentar |

Lista completa con medidas y alternativas: **[docs/PIEZAS.md](docs/PIEZAS.md)**.

## Empezar rápido
1. Reúne las piezas ([docs/PIEZAS.md](docs/PIEZAS.md)).
2. Ejecuta **`instalar.bat`** (Windows) o **`./instalar.sh`** (Linux/macOS): graban los binarios ya compilados de `firmware/bin/` sin instalar ningún compilador. Después suelda y conecta los cables y configura el WiFi desde el móvil: **[docs/INSTALACION.md](docs/INSTALACION.md)**.
3. Si quieres entrenar tu propio modelo: [docs/ENTRENAMIENTO.md](docs/ENTRENAMIENTO.md).

## Rendimiento
Medido en este proyecto, sin retocar los números:
- Prueba independiente con **151 fotos reales de peluches** (nunca usadas para entrenar): **~48 % de acierto top-1 y ~62 % top-3** con el modelo INT8 (el flotante da 47,7 %).
- Con imágenes sintéticas de otro estilo artístico: 61 % top-1 / 77 % top-3.
- **El rechazo de objetos desconocidos es flojo**: con el umbral exportado se descarta ~33 % de los peluches reales y se detecta solo ~50 % de los objetos ajenos.
- Inferencia en la placa: **200 ms** (núcleo doble, sin SIMD). Medido sobre la placa, no estimado.
- Limitación principal: la diferencia entre los sprites con los que se entrena y los juguetes reales, no la capacidad de la red.

## Estructura
```
firmware/bin/              Firmware ya compilado (S3 y ESP32-CAM) listo para grabar con esptool
firmware/esp32_bridge/     Firmware de la placa S3 (UI, Pokédex, mascota, inferencia INT8)
firmware/esp32cam_server/  Firmware de la ESP32-CAM (modo UART por cable; modo WiFi heredado)
sd/                        Datos de Pokédex en formato compacto (referencia para query.py)
runs_v2/                   Pesos del modelo entrenado y su informe INT8
*.py                       Entrenamiento, exportación, simulador de cámara, app de pruebas
docs/                      Guías: piezas, instalación, entrenamiento, arquitectura
```

## Licencias
Código y documentación: [MIT](LICENSE). Datos y marcas de terceros: ver [NOTICE.md](NOTICE.md). Proyecto de aficionado sin relación con Nintendo, Creatures ni GAME FREAK.
