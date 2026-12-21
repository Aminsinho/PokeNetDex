#!/usr/bin/env bash
# PokeNetDex - instalador para Linux y macOS.
# Graba el firmware ya compilado (firmware/bin) en la placa de pantalla y en la ESP32-CAM.
# Uso:  ./instalar.sh            (menu)
#       ./instalar.sh --check    (comprueba archivos y herramientas, no graba nada)
set -u
cd "$(dirname "$0")"
BIN=firmware/bin
VENV=.venv-flash
S3_BIN=pokenet_s3_ES3C28P.bin
CAM_BIN=pokenet_esp32cam.bin

say()  { printf '\n\033[1m%s\033[0m\n' "$*"; }
fail() { printf '\n\033[31mERROR: %s\033[0m\n' "$*" >&2; exit 1; }

# 1) Python
PYBIN=$(command -v python3 || command -v python) || fail "Falta Python 3. Instalalo desde https://www.python.org/downloads/ (en Linux: sudo apt install python3 python3-venv)."
"$PYBIN" -c 'import sys; sys.exit(0 if sys.version_info >= (3,8) else 1)' || fail "Hace falta Python 3.8 o superior."

# 2) esptool en un entorno propio (no toca tu Python)
if [ -x "$VENV/bin/python" ]; then
  PY="$VENV/bin/python"
elif [ -x "$VENV/Scripts/python.exe" ]; then
  PY="$VENV/Scripts/python.exe"   # Git Bash en Windows
else
  say "Preparando herramientas (solo la primera vez, necesita internet)..."
  "$PYBIN" -m venv "$VENV" || fail "No pude crear el entorno. En Debian/Ubuntu: sudo apt install python3-venv"
  if [ -x "$VENV/bin/python" ]; then PY="$VENV/bin/python"; else PY="$VENV/Scripts/python.exe"; fi
fi
if ! "$PY" -c 'import esptool' 2>/dev/null; then
  "$PY" -m pip install --quiet --upgrade pip esptool || fail "No pude instalar esptool (comprueba tu conexion a internet)."
fi

# 3) integridad de los binarios
sha() { if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }
verify() {
  [ -f "$BIN/$1" ] || fail "Falta $BIN/$1 (descarga el repositorio completo)."
  want=$(grep -F "$1" "$BIN/SHA256SUMS.txt" | cut -d' ' -f1)
  [ "$(sha "$BIN/$1")" = "$want" ] || fail "$1 esta corrupto (la suma SHA-256 no coincide). Vuelve a descargarlo."
}
verify "$S3_BIN"; verify "$CAM_BIN"

ports() {
  say "Puertos serie detectados:"
  "$PY" -m serial.tools.list_ports 2>/dev/null || true
  ls /dev/ttyUSB* /dev/ttyACM* /dev/cu.usbserial* /dev/cu.usbmodem* 2>/dev/null || true
}

if [ "${1:-}" = "--check" ]; then
  say "Todo correcto: Python, esptool y los binarios estan listos."
  ports; exit 0
fi

flash() {  # $1=chip $2=archivo $3=baudios
  ports
  printf '\nEscribe el puerto (por ejemplo /dev/ttyACM0 o /dev/cu.usbmodem101): '
  read -r PORT; [ -n "$PORT" ] || { echo "Cancelado."; return; }
  say "Grabando $2 en $PORT ..."
  if "$PY" -m esptool --chip "$1" --port "$PORT" --baud "$3" write_flash 0x0 "$BIN/$2"; then
    say "Listo."
  else
    echo
    echo "No se pudo grabar. Pruebas habituales:"
    echo " - Manten pulsado BOOT, pulsa RESET, suelta BOOT y vuelve a intentarlo."
    echo " - En Linux: sudo usermod -aG dialout \$USER  (y reinicia la sesion) o ejecuta con sudo."
    echo " - Cambia el cable USB por uno de datos."
  fi
}

while true; do
  say "PokeNetDex - instalador"
  echo " 1) Grabar la placa de la PANTALLA (ESP32-S3)"
  echo " 2) Grabar la ESP32-CAM (ponla sobre su base USB 'MB')"
  echo " 3) Ver puertos serie"
  echo " 4) Que hago despues (WiFi y cableado)"
  echo " 0) Salir"
  printf 'Elige: '; read -r OP || exit 0
  case "$OP" in
    1) flash esp32s3 "$S3_BIN" 921600 ;;
    2) flash esp32   "$CAM_BIN" 460800 ;;
    3) ports ;;
    4) cat <<'T'

 WiFi (opcional, para la hora de la mascota):
   1. Enciende la placa de la pantalla.
   2. Conecta el movil al WiFi  PokeNet-ESP32  (clave PokeNet123).
   3. Abre  http://192.168.4.1/wifi , escribe tu red y tu zona horaria y guarda.
 Cableado (la camara va por cable, sin WiFi): ver docs/INSTALACION.md paso 5 y docs/esquema_conexion.png
   S3 IO14 -> CAM IO13 | S3 IO21 <- CAM IO14 | GND-GND | 5V-5V
T
       ;;
    0) exit 0 ;;
    *) echo "Opcion no valida." ;;
  esac
done
