# Arquitectura

**Modelo**: CNN de 4 bloques Conv3×3 + BN + ReLU con canales 24/48/96/128 y una capa lineal, entrada RGB 64×64, 152 salidas (151 especies + desconocido), 8,05 M MACs. Se cuantiza a INT8 por canal con su propio plegado de BN, y `firmware/esp32_bridge/infer2.h` lo ejecuta con una tabla genérica de capas (sin dependencias de Arduino; admite un segundo núcleo).

**Firmware de la pantalla** (`esp32_bridge.ino`): UI de Pokédex (pestañas INFO / ATAQUES / EVOLUCIÓN), modo mascota (necesidades, evolución confirmada, minijuego, estado en NVS), vista en vivo y servidor web de depuración (`/status`, `/debug/*`). Dibuja a 40 MHz de SPI con dos tareas descargando mientras el otro núcleo pinta.

**Cámara por cable**: la ESP32-CAM captura sin parar y responde a órdenes por UART a 3 Mbaud. Trama: `A5 5A tipo len16 datos suma16`. Órdenes: `L` fotograma en vivo (RGB565 160×101), `C` captura 64×64 en planos CHW, `P` ping, `S n` tamaño, `K` ajuste del sensor, `X` XCLK, `N` buffers, `F/f` flash. En la placa S3 el umbral de FIFO de RX debe bajarse (`uart_set_rx_full_threshold(UART_NUM_1, 40)`); con el valor por defecto se pierden bytes a esa velocidad.

**Por qué por cable**: con la cámara activa el WiFi de la ESP32-CAM se degrada (ping de 6 ms a 75-600 ms), así que se descartó esa ruta.

**Datos**: `sd/` guarda tablas compactas (`.bin` + índice `.idx` de offsets uint32); `query.py` es el lector de referencia. El firmware lleva los datos de la Pokédex incrustados en `pokedex_ui_data.h`.
