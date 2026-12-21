#!/bin/bash
# Compila (y con "./cam_build.sh COMx" graba) el firmware de la ESP32-CAM.
# Necesita arduino-cli en el PATH (o en .tools/) y el core esp32:esp32 instalado.
cd "$(dirname "$0")"
CLI=$(command -v arduino-cli || echo .tools/arduino-cli.exe)
F=esp32:esp32:esp32:PSRAM=enabled,PartitionScheme=huge_app
SK=firmware/esp32cam_server
# Solo el modo WiFi (CAM_UART_MODE 0) necesita credenciales: se generan de secrets.h y se borran al terminar.
if [ -f firmware/esp32_bridge/secrets.h ]; then
  S=$(grep -m1 -oP 'PN_WIFI_SSID\s+"\K[^"]*' firmware/esp32_bridge/secrets.h); P=$(grep -m1 -oP 'PN_WIFI_PASSWORD\s+"\K[^"]*' firmware/esp32_bridge/secrets.h)
  printf '#define WIFI_SSID "%s"\n#define WIFI_PASS "%s"\n' "$S" "$P" > $SK/wifi_secrets.h
  trap 'rm -f $SK/wifi_secrets.h' EXIT
fi
"$CLI" compile --fqbn $F --build-path $SK/build --build-property compiler.optimization_flags=-O2 $SK 2>&1 | tail -${TAILN:-6}
if [ -n "$1" ]; then "$CLI" upload -p "$1" --fqbn $F --input-dir $SK/build $SK 2>&1 | tail -6; fi
