@echo off
rem PokeNetDex - instalador para Windows.
rem Graba el firmware ya compilado (firmware\bin) en la placa de pantalla y en la ESP32-CAM.
rem Uso: doble clic, o  instalar.bat /check  (comprueba archivos y herramientas, no graba nada)
setlocal EnableDelayedExpansion
cd /d "%~dp0"
title PokeNetDex - instalador
set "BIN=firmware\bin"
set "VENV=.venv-flash"
set "S3_BIN=pokenet_s3_ES3C28P.bin"
set "CAM_BIN=pokenet_esp32cam.bin"

rem 1) Python
set "PYBIN="
where py >nul 2>nul && set "PYBIN=py -3"
if not defined PYBIN where python >nul 2>nul && set "PYBIN=python"
if not defined PYBIN (
  echo.
  echo ERROR: falta Python 3. Instalalo desde https://www.python.org/downloads/ y marca "Add python.exe to PATH".
  pause & exit /b 1
)

rem 2) esptool en un entorno propio
if not exist "%VENV%\Scripts\python.exe" (
  echo.
  echo Preparando herramientas ^(solo la primera vez, necesita internet^)...
  %PYBIN% -m venv "%VENV%"
  if errorlevel 1 ( echo ERROR: no pude crear el entorno de Python. & pause & exit /b 1 )
)
set "PY=%VENV%\Scripts\python.exe"
"%PY%" -c "import esptool" >nul 2>nul
if errorlevel 1 (
  "%PY%" -m pip install --quiet --upgrade pip esptool
  if errorlevel 1 ( echo ERROR: no pude instalar esptool. Comprueba tu conexion a internet. & pause & exit /b 1 )
)

rem 3) integridad de los binarios
call :verify "%S3_BIN%" || ( pause & exit /b 1 )
call :verify "%CAM_BIN%" || ( pause & exit /b 1 )

if /i "%~1"=="/check" (
  echo.
  echo Todo correcto: Python, esptool y los binarios estan listos.
  call :ports
  exit /b 0
)

:menu
echo.
echo ==== PokeNetDex - instalador ====
echo  1^) Grabar la placa de la PANTALLA ^(ESP32-S3^)
echo  2^) Grabar la ESP32-CAM ^(ponla sobre su base USB "MB"^)
echo  3^) Ver puertos serie
echo  4^) Que hago despues ^(WiFi y cableado^)
echo  0^) Salir
set "OP="
set /p "OP=Elige: "
if "%OP%"=="1" call :flash esp32s3 "%S3_BIN%" 921600
if "%OP%"=="2" call :flash esp32 "%CAM_BIN%" 460800
if "%OP%"=="3" call :ports
if "%OP%"=="4" call :after
if "%OP%"=="0" exit /b 0
goto menu

:ports
echo.
echo Puertos serie detectados:
"%PY%" -m serial.tools.list_ports
exit /b 0

:flash
call :ports
echo.
set "PORT="
set /p "PORT=Escribe el puerto (por ejemplo COM4): "
if not defined PORT ( echo Cancelado. & exit /b 0 )
echo.
echo Grabando %~2 en %PORT% ...
"%PY%" -m esptool --chip %~1 --port %PORT% --baud %~3 write_flash 0x0 "%BIN%\%~2"
if errorlevel 1 (
  echo.
  echo No se pudo grabar. Pruebas habituales:
  echo  - Manten pulsado BOOT, pulsa RESET, suelta BOOT y vuelve a intentarlo.
  echo  - Cambia el cable USB por uno de datos.
  echo  - Comprueba que el puerto es el correcto ^(opcion 3^).
) else (
  echo.
  echo Listo.
)
exit /b 0

:after
echo.
echo  WiFi ^(opcional, para la hora de la mascota^):
echo    1. Enciende la placa de la pantalla.
echo    2. Conecta el movil al WiFi  PokeNet-ESP32  ^(clave PokeNet123^).
echo    3. Abre  http://192.168.4.1/wifi , escribe tu red y tu zona horaria y guarda.
echo  Cableado ^(la camara va por cable, sin WiFi^): docs\INSTALACION.md paso 5 y docs\esquema_conexion.png
echo    S3 IO14 -^> CAM IO13 ^| S3 IO21 ^<- CAM IO14 ^| GND-GND ^| 5V-5V
exit /b 0

:verify
if not exist "%BIN%\%~1" ( echo ERROR: falta %BIN%\%~1 ^(descarga el repositorio completo^). & exit /b 1 )
set "WANT="
for /f "tokens=1" %%h in ('findstr /i /c:"%~1" "%BIN%\SHA256SUMS.txt"') do set "WANT=%%h"
set "GOT="
for /f "skip=1 tokens=*" %%h in ('certutil -hashfile "%BIN%\%~1" SHA256') do if not defined GOT set "GOT=%%h"
set "GOT=!GOT: =!"
if /i not "!GOT!"=="!WANT!" ( echo ERROR: %~1 esta corrupto ^(la suma SHA-256 no coincide^). Vuelve a descargarlo. & exit /b 1 )
exit /b 0
