// Servidor de camara para ESP32-CAM (AI-Thinker, OV2640) compatible con local_camera_server.py.
// El ESP32-S3 del Pokedex puede usarlo cambiando solo la IP de PC_*_URL (mismo puerto 8765):
//   /live.rgb332     160x101 RGB332 con tramado ordenado 4x4 (16160 B)   -> visor LCD
//   /capture64.chw   recorte cuadrado central 64x64 RGB en planos (12288 B) -> red neuronal
//   /snapshot.rgb    80x60 RGB (14400 B)                                  -> modelo antiguo
//   /snapshot.jpg    JPEG para depurar el color/encuadre
//   /status /start /resume  /cfg?k=v (ajustes del sensor en caliente)
// WiFi: wifi_secrets.h se genera al compilar a partir del sketch del S3 y se borra despues (no se guarda).
#include <WiFi.h>
#include "esp_camera.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "img_converters.h"

#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"  // define WIFI_SSID y WIFI_PASS (solo modo WiFi, CAM_UART_MODE 0; lo genera cam_build.sh y se borra)
#else
#define WIFI_SSID ""
#define WIFI_PASS ""
#endif

// 1 = sin WiFi: la camara captura sin parar y el ESP32-S3 le pide fotogramas por cable (UART1).
//     Cableado: CAM IO13 (RX) <- S3 IO14 (TX);  CAM IO14 (TX) -> S3 IO21 (RX);  GND-GND;  5V-5V.
// 0 = servidor HTTP por WiFi (el de siempre, con /live).
#define CAM_UART_MODE 1
#define CAM_RX_PIN 13
#define CAM_TX_PIN 14
#define CAM_BAUD 3000000
#define CAM_ROT_DEFAULT 1   // giro de la imagen: 0=ninguno, 1=90 horario, 2=180, 3=90 antihorario (el S3 lo cambia con la orden 'R')
#define CAM_SIZE_DEFAULT 1  // framesize_t: 1=QQVGA 160x120, 6=QVGA, 9=VGA, ... (el S3 puede cambiarlo con la orden 'S')

// --- pines AI-Thinker ESP32-CAM ---
#define PWDN_GPIO_NUM 32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM 0
#define SIOD_GPIO_NUM 26
#define SIOC_GPIO_NUM 27
#define Y9_GPIO_NUM 35
#define Y8_GPIO_NUM 34
#define Y7_GPIO_NUM 39
#define Y6_GPIO_NUM 36
#define Y5_GPIO_NUM 21
#define Y4_GPIO_NUM 19
#define Y3_GPIO_NUM 18
#define Y2_GPIO_NUM 5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM 23
#define PCLK_GPIO_NUM 22
#define FLASH_LED_PIN 4

constexpr int FW = 160, FH = 120;       // QQVGA RGB565 (cabe en DRAM; el visor es 160x101 y la red usa 64x64)
constexpr int LIVE_W = 160, LIVE_H = 101;
constexpr int CAP = 64;

// Buffers grandes en PSRAM (la DRAM estatica del ESP32 no alcanza)
constexpr size_t LIVE_N = LIVE_W * LIVE_H, CAP_N = 3 * CAP * CAP, RGB80_N = 80 * 60 * 3;
constexpr size_t LIVE_SZ = CAM_UART_MODE ? LIVE_N * 2 : LIVE_N;  // UART: RGB565 sin tramado; WiFi: RGB332 con tramado
static uint8_t *liveBuf, *cap64Buf, *rgb80Buf, *tmpA;  // tmpA: area de trabajo/respuesta (LIVE_N+CAP_N+RGB80_N)
static uint8_t* palloc(size_t n) { uint8_t* p = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM); return p ? p : (uint8_t*)malloc(n); }
static SemaphoreHandle_t bufMux;
static volatile uint32_t frames = 0;
static volatile float fps = 0;
static volatile bool camOk = false;
static volatile int settleFrames = 9;   // fotogramas descartados antes de capturar (/cfg?settle=N)
static volatile bool camActive = false;
static SemaphoreHandle_t camMux;
static bool initCamera();
static volatile int streamSize = 6;    // framesize_t del directo (6=QVGA, 9=VGA, 10=SVGA); /cfg?size=N
static volatile bool hiRes = false;
static volatile int streamDram = 0, streamFb = 2;  // pruebas: /cfg?dram=1&fb=1  // true solo durante /stream.mjpg (QVGA en PSRAM)
static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static volatile int camRot = CAM_ROT_DEFAULT;
static uint8_t* rotBuf;  // 160x120 RGB565 ya girado y recortado a 4:3 (campo central del retrato)
// Gira el fotograma 160x120 del sensor. Con 90/270 el resultado es un retrato 120x160; se recorta su centro 120x90 y se
// escala a 160x120 para que la pantalla (apaisada) lo vea derecho.
static void rotateFrame(const uint8_t* f) {
  const int rot = camRot;
  for (int y = 0; y < FH; ++y)
    for (int x = 0; x < FW; ++x) {
      int sr, sc;  // fila/columna en el sensor
      if (rot == 2) { sr = FH - 1 - y; sc = FW - 1 - x; }
      else {
        int u = x * 120 / FW, v = 35 + y * 90 / FH;  // columna/fila en el retrato 120x160
        if (rot == 1) { sr = 119 - u; sc = v; } else { sr = u; sc = 159 - v; }
      }
      const uint8_t* p = f + ((size_t)sr * FW + sc) * 2;
      uint8_t* o = rotBuf + ((size_t)y * FW + x) * 2;
      o[0] = p[0]; o[1] = p[1];
    }
}
static inline void px(const uint8_t* f, int x, int y, int& r, int& g, int& b) {
  const uint8_t* p = f + (y * FW + x) * 2;
  uint16_t v = ((uint16_t)p[0] << 8) | p[1];  // el sensor entrega el byte alto primero
  r = (v >> 11) << 3; g = ((v >> 5) & 63) << 2; b = (v & 31) << 3;
}

// Convierte un fotograma RGB565 320x240 en los tres formatos que sirve el PC.
static void convert(const uint8_t* raw) {
  const uint8_t* f = raw;
  if (camRot) { rotateFrame(raw); f = rotBuf; }
  uint8_t *tl = tmpA, *tc = tmpA + LIVE_SZ, *t8 = tmpA + LIVE_SZ + CAP_N;
  // live: 160x120 -> primeras 101 filas, RGB332 + Bayer 4x4
#if CAM_UART_MODE
  memcpy(tl, f, LIVE_SZ);  // RGB565 tal cual (byte alto primero)
  if (false)
#endif
  for (int y = 0; y < LIVE_H; ++y) {
    for (int x = 0; x < LIVE_W; ++x) {
      int r, g, b;
      px(f, x, y, r, g, b);
      int t = (BAYER[y & 3][x & 3] * 16 + 8) - 128;  // -120..+120
      int r3 = constrain(r + t / 4, 0, 255) >> 5, g3 = constrain(g + t / 4, 0, 255) >> 5, b2 = constrain(b + t / 2, 0, 255) >> 6;
      tl[y * LIVE_W + x] = (r3 << 5) | (g3 << 2) | b2;
    }
  }
  // capture64: cuadrado central 120x120 -> 64x64 (media por celdas), RGB en planos
  const int x0 = (FW - FH) / 2;
  for (int y = 0; y < CAP; ++y) {
    int ya = y * FH / CAP, yb = max((y + 1) * FH / CAP, ya + 1);
    for (int x = 0; x < CAP; ++x) {
      int xa = x * FH / CAP, xb = max((x + 1) * FH / CAP, xa + 1);
      int r = 0, g = 0, b = 0, n = 0, rr, gg, bb;
      for (int yy = ya; yy < yb; ++yy)
        for (int xx = xa; xx < xb; ++xx) {
          int sx = x0 + xx, sy = yy;  // cuadrado central 120x120 del sensor, girado igual que el visor
          if (camRot == 1) { sx = x0 + yy; sy = 119 - xx; }
          else if (camRot == 3) { sx = x0 + 119 - yy; sy = xx; }
          else if (camRot == 2) { sx = x0 + 119 - xx; sy = 119 - yy; }
          px(raw, sx, sy, rr, gg, bb); r += rr; g += gg; b += bb; ++n;
        }
      tc[0 * CAP * CAP + y * CAP + x] = r / n;
      tc[1 * CAP * CAP + y * CAP + x] = g / n;
      tc[2 * CAP * CAP + y * CAP + x] = b / n;
    }
  }
  // rgb80: 160x120 -> 80x60 (media 2x2), RGB entrelazado
  for (int y = 0; y < 60; ++y)
    for (int x = 0; x < 80; ++x) {
      int r = 0, g = 0, b = 0, rr, gg, bb;
      for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) { px(f, 2 * x + i, 2 * y + j, rr, gg, bb); r += rr; g += gg; b += bb; }
      uint8_t* o = t8 + (y * 80 + x) * 3;
      o[0] = r >> 2; o[1] = g >> 2; o[2] = b >> 2;
    }
  xSemaphoreTake(bufMux, portMAX_DELAY);
  memcpy(liveBuf, tl, LIVE_SZ); memcpy(cap64Buf, tc, CAP_N); memcpy(rgb80Buf, t8, RGB80_N);
  xSemaphoreGive(bufMux);
}

static esp_err_t sendBuf(httpd_req_t* r, const uint8_t* b, size_t n, const char* type) {
  httpd_resp_set_type(r, type);
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  return httpd_resp_send(r, (const char*)b, n);
}
// Captura puntual: con la camara encendida el WiFi de esta placa casi no transmite, asi que se
// enciende, se descartan unos fotogramas (exposicion/AWB), se convierte el ultimo y se APAGA antes
// de enviar nada. Dos intentos maximo; nunca bloquea mas de unos segundos.
static bool grabOnce(uint8_t** jpg, size_t* jpgLen) {
  bool ok = false;
  if (!initCamera()) return false;
  int got = 0;
  for (int i = 0; i < settleFrames + 8 && !ok; ++i) {
    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) continue;
    if (++got > settleFrames) {
      if (jpg) ok = fmt2jpg(fb->buf, fb->len, fb->width, fb->height, fb->format, 85, jpg, jpgLen);
      else { convert(fb->buf); ok = true; ++frames; }
    }
    esp_camera_fb_return(fb);
  }
  esp_camera_deinit();
  return ok;
}
static bool grabDirect(uint8_t** jpg = nullptr, size_t* jpgLen = nullptr) {
  xSemaphoreTake(camMux, portMAX_DELAY);
  bool ok = grabOnce(jpg, jpgLen);
  if (!ok) { delay(300); ok = grabOnce(jpg, jpgLen); }
  xSemaphoreGive(camMux);
  return ok;
}
static esp_err_t hLive(httpd_req_t* r) {
  if (!grabDirect()) { httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "camara no disponible"); return ESP_OK; }
  static uint8_t* out = palloc(LIVE_N);
  xSemaphoreTake(bufMux, portMAX_DELAY); memcpy(out, liveBuf, LIVE_N); xSemaphoreGive(bufMux);
  return sendBuf(r, out, LIVE_N, "application/octet-stream");
}
static esp_err_t hCap(httpd_req_t* r) {
  static uint8_t* out = palloc(CAP_N);
  if (!grabDirect()) { httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "La camara no entrega fotogramas"); return ESP_OK; }
  xSemaphoreTake(bufMux, portMAX_DELAY); memcpy(out, cap64Buf, CAP_N); xSemaphoreGive(bufMux);
  return sendBuf(r, out, CAP_N, "application/octet-stream");
}
static esp_err_t hRgb80(httpd_req_t* r) {
  if (!grabDirect()) { httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "camara no disponible"); return ESP_OK; }
  static uint8_t* out = palloc(RGB80_N);
  xSemaphoreTake(bufMux, portMAX_DELAY); memcpy(out, rgb80Buf, RGB80_N); xSemaphoreGive(bufMux);
  return sendBuf(r, out, RGB80_N, "application/octet-stream");
}
static esp_err_t hJpg(httpd_req_t* r) {
  uint8_t* j = nullptr; size_t jl = 0;
  if (!grabDirect(&j, &jl)) { httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "sin fotograma"); return ESP_OK; }
  esp_err_t e = sendBuf(r, j, jl, "image/jpeg");
  free(j);
  return e;
}
// Directo: /live es una pagina con el stream; /stream.mjpg es multipart MJPEG (QVGA) hasta que se cierra.
static esp_err_t hLivePage(httpd_req_t* r) {
  const char* html = "<!doctype html><meta name=viewport content='width=device-width'><title>ESP32-CAM</title>"
    "<body style='margin:0;background:#111;color:#ccc;font:14px sans-serif;text-align:center'>"
    "<img id=v src='/stream.mjpg' style='width:100%;max-width:960px'>"
    "<p id=b></p><p id=s></p><script>"
    "const H=location.hostname,C=(q)=>fetch('http://'+H+':8765/cfg?'+q,{mode:'no-cors'});"
    "const L=[['flash on','flash=1'],['flash off','flash=0'],['vflip','vflip=1'],['no vflip','vflip=0'],['espejo','hmirror=1'],['sin espejo','hmirror=0']];"
    "const Z=[['QVGA',6],['VGA',9],['SVGA',10],['XGA',11],['HD',12]];"
    "const b=document.getElementById('b');"
    "L.forEach(x=>{const a=document.createElement('button');a.textContent=x[0];a.onclick=()=>C(x[1]);b.appendChild(a)});"
    "b.appendChild(document.createTextNode(' resolucion: '));"
    "Z.forEach(x=>{const a=document.createElement('button');a.textContent=x[0];a.onclick=()=>{C('size='+x[1]);setTimeout(()=>location.reload(),600)};b.appendChild(a)});"
    "</script>";
  return sendBuf(r, (const uint8_t*)html, strlen(html), "text/html");
}
static volatile int lastW = 0, lastH = 0;
static volatile uint32_t msGet, msEnc, msSend;
static esp_err_t hStream(httpd_req_t* r) {
  xSemaphoreTake(camMux, portMAX_DELAY);
  hiRes = true;
  bool ok = initCamera();
  esp_err_t res = ESP_OK;
  if (!ok) { hiRes = false; xSemaphoreGive(camMux); httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "camara no arranca"); return ESP_OK; }
  httpd_resp_set_type(r, "multipart/x-mixed-replace;boundary=frame");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  uint32_t t0 = millis(); int bad = 0;
  while (res == ESP_OK && millis() - t0 < 600000UL && bad < 40) {
    uint32_t ta = millis();
    camera_fb_t* fb = esp_camera_fb_get();
    msGet = millis() - ta;
    if (!fb) { ++bad; continue; }
    uint8_t* j = nullptr; size_t jl = 0;
    ta = millis();
    bool enc = fmt2jpg(fb->buf, fb->len, fb->width, fb->height, fb->format, 70, &j, &jl);
    msEnc = millis() - ta;
    lastW = fb->width; lastH = fb->height;
    esp_camera_fb_return(fb);
    if (!enc) { ++bad; continue; }
    char hdr[80];
    int hl = snprintf(hdr, sizeof(hdr), "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n", (unsigned)jl);
    ta = millis();
    res = httpd_resp_send_chunk(r, hdr, hl);
    if (res == ESP_OK) res = httpd_resp_send_chunk(r, (const char*)j, jl);
    if (res == ESP_OK) res = httpd_resp_send_chunk(r, "\r\n", 2);
    msSend = millis() - ta;
    free(j);
    ++frames;
  }
  esp_camera_deinit();
  hiRes = false;
  xSemaphoreGive(camMux);
  httpd_resp_send_chunk(r, nullptr, 0);
  return ESP_OK;
}
static esp_err_t hStatus(httpd_req_t* r) {
  char b[300];
  snprintf(b, sizeof(b), "{\"running\": true, \"port\": 8765, \"frames\": %lu, \"captured\": false, \"fps\": %.1f, \"camera_on\": %s, \"camera\": \"%s\", \"heap\": %u, \"rssi\": %d, \"ch\": %d, \"w\": %d, \"h\": %d, \"size\": %d, \"ms_get\": %u, \"ms_enc\": %u, \"ms_send\": %u}",
           (unsigned long)frames, (float)fps, "false", camOk ? "ok" : "error", (unsigned)ESP.getFreeHeap(), WiFi.RSSI(), WiFi.channel(), (int)lastW, (int)lastH, (int)streamSize, (unsigned)msGet, (unsigned)msEnc, (unsigned)msSend);
  return sendBuf(r, (const uint8_t*)b, strlen(b), "application/json");
}
static esp_err_t hOk(httpd_req_t* r) { const char* s = "{\"starting\":true}"; return sendBuf(r, (const uint8_t*)s, strlen(s), "application/json"); }

// /cfg?vflip=1&hmirror=1&brightness=1&contrast=0&saturation=1&ae_level=0&gainceiling=4&flash=1&awb=1 ...
static esp_err_t hCfg(httpd_req_t* r) {
  sensor_t* s = nullptr;  // los ajustes de sensor se aplican en initCamera(); solo se atienden los de WiFi/flash
  char q[160], v[16];
  if (httpd_req_get_url_query_str(r, q, sizeof(q)) == ESP_OK) {
    auto get = [&](const char* k, int& out) { if (httpd_query_key_value(q, k, v, sizeof(v)) == ESP_OK) { out = atoi(v); return true; } return false; };
    int x;
    if (get("vflip", x) && s) s->set_vflip(s, x);
    if (get("hmirror", x) && s) s->set_hmirror(s, x);
    if (get("brightness", x) && s) s->set_brightness(s, x);
    if (get("contrast", x) && s) s->set_contrast(s, x);
    if (get("saturation", x) && s) s->set_saturation(s, x);
    if (get("sharpness", x) && s) s->set_sharpness(s, x);
    if (get("ae_level", x) && s) s->set_ae_level(s, x);
    if (get("gainceiling", x) && s) s->set_gainceiling(s, (gainceiling_t)x);
    if (get("awb", x) && s) s->set_whitebal(s, x);
    if (get("aec", x) && s) s->set_exposure_ctrl(s, x);
    if (get("agc", x) && s) s->set_gain_ctrl(s, x);
    if (get("wb_mode", x) && s) s->set_wb_mode(s, x);
    if (get("settle", x)) settleFrames = x;
    if (get("size", x)) streamSize = x;
    if (get("dram", x)) streamDram = x;
    if (get("fb", x)) streamFb = x;
    if (get("ps", x)) esp_wifi_set_ps(x ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
    if (get("bw", x)) esp_wifi_set_bandwidth(WIFI_IF_STA, x == 20 ? WIFI_BW20 : WIFI_BW40);
    if (get("proto", x)) esp_wifi_set_protocol(WIFI_IF_STA, x);
    if (get("txp", x)) WiFi.setTxPower((wifi_power_t)x);
    if (get("flash", x)) digitalWrite(FLASH_LED_PIN, x ? HIGH : LOW);
  }
  return hOk(r);
}

#include <lwip/sockets.h>
#include <netinet/tcp.h>
static esp_err_t onOpen(httpd_handle_t, int fd) {  // sin Nagle: cabecera y cuerpo salen sin esperar ACK
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  return ESP_OK;
}

static void startServer() {
  httpd_config_t c = HTTPD_DEFAULT_CONFIG();
  c.server_port = 8765;
  c.max_open_sockets = 4;
  c.lru_purge_enable = true;
  c.stack_size = 8192;
  c.core_id = 0;
  c.open_fn = onOpen;
  httpd_handle_t h = nullptr;
  if (httpd_start(&h, &c) != ESP_OK) { Serial.println("httpd fallo"); return; }
  struct { const char* uri; esp_err_t (*fn)(httpd_req_t*); } routes[] = {
      {"/live.rgb332", hLive}, {"/capture64.chw", hCap}, {"/snapshot.rgb", hRgb80}, {"/snapshot.jpg", hJpg},
      {"/status", hStatus}, {"/start", hOk}, {"/resume", hOk}, {"/cfg", hCfg}};
  for (auto& r : routes) { httpd_uri_t u = {r.uri, HTTP_GET, r.fn, nullptr}; httpd_register_uri_handler(h, &u); }
  // El directo va en su propio servidor (puerto 8766): el stream ocupa su hilo y no debe bloquear el resto.
  httpd_config_t c2 = HTTPD_DEFAULT_CONFIG();
  c2.server_port = 8766; c2.ctrl_port = c.ctrl_port + 1; c2.max_open_sockets = 2; c2.stack_size = 8192; c2.core_id = 0; c2.open_fn = onOpen;
  httpd_handle_t h2 = nullptr;
  esp_err_t e2 = httpd_start(&h2, &c2); if (e2 != ESP_OK) Serial.printf("httpd2 fallo 0x%x\n", e2);
  if (e2 == ESP_OK) {
    httpd_uri_t p1 = {"/live", HTTP_GET, hLivePage, nullptr}, p2 = {"/stream.mjpg", HTTP_GET, hStream, nullptr};
    httpd_register_uri_handler(h2, &p1); httpd_register_uri_handler(h2, &p2);
  }
}

static volatile int tXclk = 20;  // MHz del reloj de la camara (orden 'X')
static volatile int tAe = 0, tBr = 0, tCon = 1, tSat = 1, tGain = 2;  // ajustables en caliente con la orden 'K' (ae_level, brillo, contraste, saturacion, techo de ganancia: 0=2X..6=128X)
static bool initCamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0; c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = Y2_GPIO_NUM; c.pin_d1 = Y3_GPIO_NUM; c.pin_d2 = Y4_GPIO_NUM; c.pin_d3 = Y5_GPIO_NUM;
  c.pin_d4 = Y6_GPIO_NUM; c.pin_d5 = Y7_GPIO_NUM; c.pin_d6 = Y8_GPIO_NUM; c.pin_d7 = Y9_GPIO_NUM;
  c.pin_xclk = XCLK_GPIO_NUM; c.pin_pclk = PCLK_GPIO_NUM; c.pin_vsync = VSYNC_GPIO_NUM; c.pin_href = HREF_GPIO_NUM;
  c.pin_sccb_sda = SIOD_GPIO_NUM; c.pin_sccb_scl = SIOC_GPIO_NUM; c.pin_pwdn = PWDN_GPIO_NUM; c.pin_reset = RESET_GPIO_NUM;
  c.xclk_freq_hz = tXclk * 1000000;
  c.pixel_format = PIXFORMAT_RGB565;
  c.frame_size = hiRes ? (framesize_t)streamSize : FRAMESIZE_QQVGA;
  c.jpeg_quality = 12;
  c.fb_count = hiRes ? streamFb : 1;
  c.fb_location = (hiRes && !streamDram) ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;  // fotograma en DRAM (con PSRAM la red se hunde)
  c.grab_mode = CAMERA_GRAB_LATEST;
  if (!psramFound()) { c.fb_location = CAMERA_FB_IN_DRAM; c.fb_count = 1; }
  esp_err_t e = esp_camera_init(&c);
  if (e != ESP_OK) { Serial.printf("esp_camera_init 0x%x\n", e); return false; }
  sensor_t* s = esp_camera_sensor_get();
  Serial.printf("sensor PID 0x%x, PSRAM %s\n", s->id.PID, psramFound() ? "si" : "no");
  // Ajustes pensados para reconocer objetos con luz de interior
  s->set_whitebal(s, 1); s->set_awb_gain(s, 1); s->set_wb_mode(s, 0);
  s->set_exposure_ctrl(s, 1); s->set_aec2(s, 1); s->set_ae_level(s, tAe);
  s->set_gain_ctrl(s, 1); s->set_gainceiling(s, (gainceiling_t)tGain);
  s->set_brightness(s, tBr); s->set_contrast(s, tCon); s->set_saturation(s, tSat); s->set_sharpness(s, 0);
  s->set_bpc(s, 1); s->set_wpc(s, 1); s->set_raw_gma(s, 1); s->set_lenc(s, 1); s->set_dcw(s, 1);
  s->set_hmirror(s, 0); s->set_vflip(s, 0);
  return true;
}

#if CAM_UART_MODE
// Trama: A5 5A tipo(1) largo(2, LE) datos suma16(2, LE).  Ordenes del S3: 'L' directo, 'C' captura 64x64, 'P' ping.
static volatile uint32_t camSeq = 0;
static uint8_t* txBuf;
static volatile int reqSize = CAM_SIZE_DEFAULT;
static int curSize = CAM_SIZE_DEFAULT, curXclk = 20, curFb = 1;
static uint8_t* smallBuf;  // 160x120 RGB565 (byte alto primero) obtenido reduciendo un fotograma mayor
// Reduce cualquier tamano a 160x120 promediando bloques (asi se ve TODO el campo del sensor).
static void downscale(const camera_fb_t* fb) {
  const int W = fb->width, H = fb->height;
  for (int y = 0; y < FH; ++y) {
    int y0 = y * H / FH, y1 = max((y + 1) * H / FH, y0 + 1);
    for (int x = 0; x < FW; ++x) {
      int x0 = x * W / FW, x1 = max((x + 1) * W / FW, x0 + 1);
      uint32_t r = 0, g = 0, b = 0, n = 0;
      const int sx = max(1, (x1 - x0) / 2), sy = max(1, (y1 - y0) / 2);  // como mucho 2x2 muestras por pixel (mas rapido)
      for (int yy = y0; yy < y1; yy += sy) {
        const uint8_t* p = fb->buf + ((size_t)yy * W + x0) * 2;
        for (int xx = x0; xx < x1; xx += sx, p += 2 * sx) { uint16_t v = ((uint16_t)p[0] << 8) | p[1]; r += v >> 11; g += (v >> 5) & 63; b += v & 31; ++n; }
      }
      uint16_t o = ((r / n) << 11) | ((g / n) << 5) | (b / n);
      smallBuf[(y * FW + x) * 2] = o >> 8; smallBuf[(y * FW + x) * 2 + 1] = o & 255;
    }
  }
}
static void camTask(void*) {
  for (;;) {
    if (reqSize != curSize || tXclk != curXclk || streamFb != curFb) {
      esp_camera_deinit();
      streamSize = reqSize; curXclk = tXclk; curFb = streamFb;
      bool ok = initCamera();
      if (!ok) { streamSize = CAM_SIZE_DEFAULT; reqSize = CAM_SIZE_DEFAULT; initCamera(); }
      curSize = reqSize;
      Serial.printf("tamano %d %s\n", curSize, ok ? "ok" : "FALLO");
    }
    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) { vTaskDelay(2); continue; }
    if (fb->width == FW && fb->height == FH) { convert(fb->buf); camSeq = camSeq + 1; ++frames; }
    else { downscale(fb); convert(smallBuf); camSeq = camSeq + 1; ++frames; }
    lastW = fb->width; lastH = fb->height;
    esp_camera_fb_return(fb);
  }
}
static void sendFrame(char type, const uint8_t* src, size_t n) {
  xSemaphoreTake(bufMux, portMAX_DELAY);
  if (n) memcpy(txBuf, src, n);
  xSemaphoreGive(bufMux);
  uint32_t sum = 0;
  for (size_t i = 0; i < n; ++i) sum += txBuf[i];
  uint8_t h[5] = {0xA5, 0x5A, (uint8_t)type, (uint8_t)(n & 255), (uint8_t)(n >> 8)};
  uint8_t t[2] = {(uint8_t)(sum & 255), (uint8_t)((sum >> 8) & 255)};
  Serial1.write(h, 5);
  if (n) Serial1.write(txBuf, n);
  Serial1.write(t, 2);
}
static void waitFresh(uint32_t frames_, uint32_t timeoutMs) {
  uint32_t s0 = camSeq, t0 = millis();
  while (camSeq - s0 < frames_ && millis() - t0 < timeoutMs) delay(1);
}
static void blinkFlash(int n, int ms) { for (int i = 0; i < n; ++i) { digitalWrite(FLASH_LED_PIN, HIGH); delay(ms); digitalWrite(FLASH_LED_PIN, LOW); delay(ms); } }
static uint32_t lastLiveSeq = 0;
static void runUartMode() {
  blinkFlash(3, 120);  // 3 destellos al arrancar: la placa tiene corriente y corre el programa
  txBuf = palloc(LIVE_SZ + 16); smallBuf = palloc(FW * FH * 2);
  hiRes = true; streamSize = CAM_SIZE_DEFAULT; streamFb = 1; streamDram = 0;
  camOk = initCamera();
  Serial.printf("UART mode, camara %s, baud %d, RX=%d TX=%d\n", camOk ? "ok" : "FALLO", CAM_BAUD, CAM_RX_PIN, CAM_TX_PIN);
  Serial1.setRxBufferSize(512);
  Serial1.begin(CAM_BAUD, SERIAL_8N1, CAM_RX_PIN, CAM_TX_PIN);
  if (camOk) xTaskCreatePinnedToCore(camTask, "cam", 6144, nullptr, 3, nullptr, 1);
  uint32_t served = 0, lastLog = millis(), lastFrames = 0;
  for (;;) {
    if (Serial1.available()) {
      int c = Serial1.read();
      if (c == 'L') { if (camSeq == lastLiveSeq) waitFresh(1, 250); lastLiveSeq = camSeq; sendFrame('L', liveBuf, LIVE_SZ); ++served; }
      else if (c == 'C') { waitFresh(2, 500); sendFrame('C', cap64Buf, CAP_N); ++served; }
      else if (c == 'P') sendFrame('P', nullptr, 0);
      else if (c == 'K') {  // ajuste del sensor: 'K' clave valor+100
        uint32_t t = millis(); while (Serial1.available() < 2 && millis() - t < 50) delay(1);
        if (Serial1.available() >= 2) {
          int k = Serial1.read(), v = (int)Serial1.read() - 100;
          sensor_t* sn = esp_camera_sensor_get();
          if (k == 'a') { tAe = v; if (sn) sn->set_ae_level(sn, v); }
          else if (k == 'b') { tBr = v; if (sn) sn->set_brightness(sn, v); }
          else if (k == 'c') { tCon = v; if (sn) sn->set_contrast(sn, v); }
          else if (k == 's') { tSat = v; if (sn) sn->set_saturation(sn, v); }
          else if (k == 'g') { tGain = v; if (sn) sn->set_gainceiling(sn, (gainceiling_t)v); }
        }
      }
      else if (c == 'X') { uint32_t t = millis(); while (!Serial1.available() && millis() - t < 50) delay(1); if (Serial1.available()) tXclk = Serial1.read(); }
      else if (c == 'N') { uint32_t t = millis(); while (!Serial1.available() && millis() - t < 50) delay(1); if (Serial1.available()) streamFb = Serial1.read(); }
      else if (c == 'S') { uint32_t t = millis(); while (!Serial1.available() && millis() - t < 50) delay(1); if (Serial1.available()) reqSize = Serial1.read(); }
      else if (c == 'R') { uint32_t t = millis(); while (!Serial1.available() && millis() - t < 50) delay(1); if (Serial1.available()) camRot = Serial1.read() & 3; }
      else if (c == 'F') digitalWrite(FLASH_LED_PIN, HIGH);
      else if (c == 'f') digitalWrite(FLASH_LED_PIN, LOW);
    } else delay(1);
    if (millis() - lastLog > 5000) {
      Serial.printf("camara %.1f fps, enviados %lu\n", (frames - lastFrames) * 1000.0 / (millis() - lastLog), (unsigned long)served);
      lastLog = millis(); lastFrames = frames;
    }
  }
}
#endif

void setup() {
  Serial.begin(115200);
  pinMode(FLASH_LED_PIN, OUTPUT); digitalWrite(FLASH_LED_PIN, LOW);
  bufMux = xSemaphoreCreateMutex();
  camMux = xSemaphoreCreateMutex();
  rotBuf = palloc(FW * FH * 2); liveBuf = palloc(LIVE_SZ); cap64Buf = palloc(CAP_N); rgb80Buf = palloc(RGB80_N); tmpA = palloc(LIVE_SZ + CAP_N + RGB80_N);
#if CAM_UART_MODE
  runUartMode();
#endif
  camOk = initCamera();            // solo comprueba que el sensor responde
  if (camOk) esp_camera_deinit();
  camActive = false;
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setHostname("pokenet-cam");
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; ++i) delay(250);
  esp_wifi_set_ps(WIFI_PS_NONE);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  Serial.printf("WiFi %s  IP %s\n", WiFi.status() == WL_CONNECTED ? "ok" : "FALLO", WiFi.localIP().toString().c_str());
  startServer();
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) { WiFi.reconnect(); delay(3000); }
  delay(1000);
}
