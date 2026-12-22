// PokéNet local camera bridge for ESP32-S3.
// It connects to the PC webcam server and exposes the image through the ESP32.
// No cloud service is used. The ESP32 does not alter the model weights.

#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <SPI.h>
#include <Wire.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <math.h>
#include "infer2.h"  // incluye model_v2.h (clasificador INT8 v2, entrada 64x64, Kanto)
#include "infer3.h"  // segundo clasificador: Johto, Hoenn y Sinnoh (model_v2b.h)
#include "pokedex_data.h"
#include "pokedex_ui_data.h"
#define POKE_COUNT 493  // hasta Diamante/Perla (4.a generacion)
static_assert(sizeof(POKE_UI_NAMES) / sizeof(POKE_UI_NAMES[0]) == POKE_COUNT, "pokedex_ui_data.h no tiene POKE_COUNT especies");

// WiFi: lo normal es configurarlo SIN recompilar: conecta el movil al WiFi "PokeNet-ESP32" (clave PokeNet123)
// y abre http://192.168.4.1/wifi. Opcional: copia secrets.example.h a secrets.h para fijar valores al compilar
// (secrets.h NO se sube a git).
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef PN_WIFI_SSID
#define PN_WIFI_SSID ""
#endif
#ifndef PN_WIFI_PASSWORD
#define PN_WIFI_PASSWORD ""
#endif
#ifndef PN_PC_IP
#define PN_PC_IP "192.168.1.100"
#endif
const char* WIFI_SSID = PN_WIFI_SSID;
const char* WIFI_PASSWORD = PN_WIFI_PASSWORD;
// Solo se usan en modo PC (PN_CAM_UART 0): camara web del PC servida por local_camera_server.py (puerto 8765).
const char* PC_SNAPSHOT_URL = "http://" PN_PC_IP ":8765/snapshot.jpg";
const char* PC_RGB_URL = "http://" PN_PC_IP ":8765/snapshot.rgb";
const char* PC_LIVE_URL = "http://" PN_PC_IP ":8765/live.rgb332";
const char* PC_CAP64_URL = "http://" PN_PC_IP ":8765/capture64.chw";
const char* PC_STATUS_URL = "http://" PN_PC_IP ":8765/status";
const char* PC_START_URL = "http://" PN_PC_IP ":8765/start";
const char* PC_RESUME_URL = "http://" PN_PC_IP ":8765/resume";
// 1 = la imagen llega por cable desde una ESP32-CAM (UART1, sin WiFi); 0 = desde la camara del PC por WiFi.
// Cableado: S3 IO14 (TX) -> CAM IO13 (RX);  S3 IO21 (RX) <- CAM IO14 (TX);  GND-GND;  5V-5V (enchufe UART).
#define PN_CAM_UART 1
// 1 = pantalla girada 180 grados (la carcasa Pokedex lleva el USB-C a la izquierda). 0 = USB-C a la derecha (como ahora).
#define PN_FLIP 0
#define PN_CAM_SIZE 10  // framesize de la ESP32-CAM: 1=QQVGA (recorta mucho, zoom), 6=QVGA, 9=VGA, 10=SVGA (campo completo del sensor)
void camSetSize(int n);
void camSetRot(int r);
int camRot = 1;  // giro de la camara (0..3 x 90 grados horario), guardado en NVS; la ESP32-CAM va montada girada

// LCDWiki ES3C28P / ES3N28P: ILI9341V, 240x320, capacitive touch.
constexpr int LCD_CS = 10;
constexpr int LCD_DC = 46;
constexpr int LCD_RST = -1;  // shared with ESP32 EN
constexpr int LCD_BL = 45;
Adafruit_ILI9341 tft(LCD_CS, LCD_DC, LCD_RST);
// ES3C28P capacitive touch controller: FT6336G at I2C address 0x38.
constexpr int TOUCH_SDA = 16;
constexpr int TOUCH_SCL = 15;
constexpr int TOUCH_RST = 18;
constexpr uint8_t TOUCH_ADDR = 0x38;
enum UiMode { UI_HOME, UI_LIVE, UI_RESULT, UI_PET, UI_GAME, UI_CONFIRM, UI_OPTIONS };
UiMode uiMode = UI_HOME;
bool touchPresent = false;
bool captureRequested = false;
uint8_t dexPage = 0;
unsigned long lastTouchMs = 0;
// Modo suspension: tras PN_SLEEP_MS sin tocar la pantalla se apaga la retroiluminacion y baja la CPU;
// un toque la despierta (ese primer toque no pulsa nada). /debug/sleep?s=SEG cambia el tiempo; &now=1 duerme ya.
#define PN_SLEEP_MS 300000UL  // 5 minutos
unsigned long lastActivity = 0, sleepTimeoutMs = PN_SLEEP_MS;
bool sleeping = false;
bool flipped = PN_FLIP;  // pantalla girada 180 grados; se cambia en OPCIONES y se guarda en NVS
uint8_t* jpegBuffer = nullptr;
size_t jpegCapacity = 0;

WebServer server(80);
String wifiSsid, wifiPass, wifiTz = "CET-1CEST,M3.5.0,M10.5.0/3";
unsigned long lastPoll = 0;
int lastHttpCode = 0;
size_t lastFrameBytes = 0;
uint8_t cameraChw[3 * 64 * 64];  // recorte central 64x64 RGB en planos, preparado por el PC
constexpr int LIVE_W = 160, LIVE_H = 101;  // el PC envia 160x101 RGB565 (big endian); se amplia x2
constexpr size_t LIVE_BYTES = (size_t)LIVE_W * LIVE_H * (PN_CAM_UART ? 2 : 1);  // UART: RGB565 (byte alto primero); WiFi: RGB332 con tramado
uint16_t zbuf[112 * 116];    // buffer de composicion (sprites y zona de la mascota)
uint16_t bgZone[112 * 116];  // fondo de la zona de la mascota precalculado
uint8_t inferPad[PV2_MAXPAD];  // relleno para la inferencia (RAM interna)
uint32_t liveFrames = 0; float liveFps = 0;
uint8_t* liveBuf[3] = {nullptr, nullptr, nullptr};  // triple buffer: 2 descargas en paralelo + 1 dibujandose
volatile int liveReady = -1, liveDrawing = -1;
bool liveBusy[3] = {false, false, false};
portMUX_TYPE liveMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t liveSeq = 0, liveDrawnSeq = 0, liveFail = 0;
volatile bool livePause = false;
uint32_t liveLut[256];
#ifndef PN_SPI_HZ
#define PN_SPI_HZ 40000000  // 80000000 es mas rapido, pero depende del panel
#endif
uint16_t viewId = 0;
bool browsing = false;
bool dexHas(uint16_t id);
uint8_t* inferA = nullptr;
uint8_t* inferB = nullptr;
bool captureForInference = false;
bool pcCaptureReady() {
#if PN_CAM_UART
  return true;
#endif
  WiFiClient client; HTTPClient http;
  http.setConnectTimeout(500); http.setTimeout(800);
  if (!http.begin(client, PC_STATUS_URL)) return false;
  int code = http.GET();
  String body = code == HTTP_CODE_OK ? http.getString() : "";
  http.end();
  return body.indexOf("\"captured\": true") >= 0 || body.indexOf("\"captured\":true") >= 0;
}

void resumePcLive() {
#if PN_CAM_UART
  camSetSize(PN_CAM_SIZE); camSetRot(camRot);
  return;
#endif
  WiFiClient client; HTTPClient http;
  http.setConnectTimeout(1200); http.setTimeout(1800);
  if (http.begin(client, PC_START_URL)) {
    http.GET();
    http.end();
    delay(150); // el bucle de la camara del PC publica rapido; updateLive reintenta
  }
  if (http.begin(client, PC_RESUME_URL)) {
    http.GET();
    http.end();
  }
}
bool haveResult = false;
uint16_t resultIds[3] = {0, 0, 0};
float resultPct[3] = {0, 0, 0};
float unknownPct = 0;
uint32_t inferenceMs = 0;

// ---------------------------------------------------------------------------
// Interfaz estilo Pokedex de HeartGold/SoulSilver: plata y acero, cabecera roja,
// escenario oscuro con disco para el sprite, pestanas inferiores y flechas para
// recorrer la Pokedex. Solo usa primitivas GFX (sin arte del juego).
// ---------------------------------------------------------------------------
constexpr uint16_t c565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
const uint16_t SS_BG     = c565(206, 212, 222);  // plata
const uint16_t SS_BG2    = c565(166, 176, 194);
const uint16_t SS_PANEL  = c565(238, 241, 247);
const uint16_t SS_STRIPE = c565(222, 227, 237);
const uint16_t SS_STEEL  = c565(86, 98, 126);
const uint16_t SS_DARK   = c565(36, 42, 64);
const uint16_t SS_RED    = c565(206, 44, 52);
const uint16_t SS_REDD   = c565(132, 22, 36);
const uint16_t SS_REDL   = c565(240, 110, 110);
const uint16_t SS_GOLD   = c565(250, 206, 64);
const uint16_t SS_INK    = c565(30, 34, 50);
const uint16_t SS_GREEN  = c565(56, 176, 92);
const uint16_t SS_ORANGE = c565(240, 140, 40);
const uint16_t SS_WHITE  = 0xFFFF;

const char* typeName(uint8_t typeId) {
  static const char* names[] = {"", "NORMAL", "LUCHA", "VOLADOR", "VENENO", "TIERRA",
    "ROCA", "BICHO", "FANTASMA", "ACERO", "FUEGO", "AGUA", "PLANTA", "ELECTRICO",
    "PSIQUICO", "HIELO", "DRAGON", "SINIESTRO", "HADA"};
  return typeId < 19 ? names[typeId] : "TIPO";
}

uint16_t typeColor(uint8_t typeId) {
  static const uint16_t colors[19] = {
    c565(120,120,120), c565(168,168,120), c565(192,48,40), c565(168,144,240), c565(160,64,160),
    c565(224,192,104), c565(184,160,56), c565(168,184,32), c565(112,88,152), c565(184,184,208),
    c565(240,128,48), c565(104,144,240), c565(120,200,80), c565(248,208,48), c565(248,88,136),
    c565(152,216,216), c565(112,56,248), c565(112,88,72), c565(238,153,172)};
  return typeId < 19 ? colors[typeId] : colors[0];
}

bool lightType(uint8_t t) { return t == 13 || t == 15 || t == 9 || t == 5 || t == 7 || t == 12 || t == 18; }

void printCentered(const char* s, int cx, int y, int size) {
  tft.setTextSize(size);
  tft.setCursor(cx - (int)strlen(s) * 3 * size, y);
  tft.print(s);
}

void printWrapped(const char* text, int x, int y, int cols, int maxLines, int lineH) {
  char line[48];
  int len = strlen(text), pos = 0;
  for (int l = 0; l < maxLines && pos < len; ++l) {
    while (text[pos] == ' ') pos++;
    int end = min(pos + cols, len);
    if (end < len) {
      int b = end;
      while (b > pos && text[b] != ' ') b--;
      if (b > pos) end = b;
    }
    int n = min(end - pos, 47);
    memcpy(line, text + pos, n);
    line[n] = 0;
    tft.setCursor(x, y + l * lineH);
    tft.print(line);
    pos = end;
  }
}

void drawHeader(const char* title, const char* buttonLabel) {
  tft.fillRect(0, 0, 320, 26, SS_RED);
  tft.drawFastHLine(0, 1, 320, SS_REDL);
  tft.fillRect(0, 26, 320, 3, SS_REDD);
  tft.setTextColor(SS_WHITE); tft.setTextSize(2);
  tft.setCursor(8, 6); tft.print(title);
  if (buttonLabel) {
    tft.fillRoundRect(262, 3, 54, 20, 5, SS_REDD);
    tft.drawRoundRect(262, 3, 54, 20, 5, SS_REDL);
    tft.setTextSize(1);
    printCentered(buttonLabel, 289, 9, 1);
  }
}

void drawPanel(int x, int y, int w, int h) {
  tft.fillRoundRect(x, y, w, h, 8, SS_PANEL);
  tft.drawRoundRect(x, y, w, h, 8, SS_STEEL);
}

void drawTypePlate(int x, int y, int w, uint8_t typeId) {
  tft.fillRoundRect(x, y, w, 18, 6, typeColor(typeId));
  tft.drawRoundRect(x, y, w, 18, 6, SS_DARK);
  tft.setTextColor(lightType(typeId) ? SS_INK : SS_WHITE);
  printCentered(typeName(typeId), x + w / 2, y + 5, 1);
}

void drawConfidenceBar(int x, int y, int width, float pct) {
  tft.fillRoundRect(x, y, width, 10, 4, SS_BG2);
  tft.drawRoundRect(x, y, width, 10, 4, SS_STEEL);
  int fill = (int)((width - 4) * pct / 100.0f);
  if (fill < 0) fill = 0;
  if (fill > width - 4) fill = width - 4;
  if (fill > 0) tft.fillRoundRect(x + 2, y + 2, fill, 6, 2, pct >= 60.0f ? SS_GREEN : SS_ORANGE);
}

// Sprite 48x48 ampliado por 'scale'. Los pixeles transparentes se rellenan con
// 'bg' o, si 'disc' es true, con un disco (como el escenario de la Pokedex).
void drawSprite(uint16_t id, int x, int y, int scale, uint16_t bg, bool disc = false,
                uint16_t discCol = 0, uint16_t ringCol = 0) {
  if (id >= POKE_COUNT) return;
  const int n = 48 * scale;
  const int R = n / 2;
  for (int py = 0; py < n; ++py) {
    const int sy = py / scale;
    uint16_t* row = zbuf + py * n;
    for (int px = 0; px < n; ++px) {
      const int p = sy * 48 + px / scale;
      uint16_t color;
      if (pgm_read_byte(&POKE_SPRITE_ALPHA[id][p]) > 0) {
        color = pgm_read_word(&POKE_SPRITES[id][p]);
      } else {
        color = bg;
        if (disc) {
          int dx = 2 * px + 1 - n, dy = 2 * py + 1 - n;  // doble resolucion
          int d2 = dx * dx + dy * dy;
          if (d2 <= (2 * R - 1) * (2 * R - 1)) color = d2 > (2 * R - 7) * (2 * R - 7) ? ringCol : discCol;
        }
      }
      row[px] = color;
    }
  }
  tft.startWrite();
  tft.setAddrWindow(x, y, n, n);
  tft.writePixels(zbuf, (uint32_t)n * n, true);
  tft.endWrite();
}

void showMessage(const char* line1, const char* line2 = "") {
  tft.setTextWrap(false);
  tft.fillScreen(SS_BG);
  drawHeader("POKEDEX", nullptr);
  drawPanel(20, 62, 280, 112);
  tft.fillRoundRect(20, 62, 280, 8, 4, SS_STEEL);
  tft.setTextColor(SS_RED); tft.setTextSize(2); tft.setCursor(34, 92); tft.print(line1);
  tft.setTextColor(SS_INK); tft.setTextSize(1);
  printWrapped(line2, 34, 126, 42, 3, 12);
  tft.setTextColor(SS_STEEL); tft.setCursor(8, 226); tft.print("PokeNet  -  IA local en ESP32-S3");
}

void showStage(const char* stage) {
  Serial.print("STAGE: ");
  Serial.println(stage);
  showMessage("Procesando", stage);
}

// Ball decorativa para la pantalla de inicio.
void drawBall(int cx, int cy, int r) {
  tft.fillCircle(cx, cy, r + 3, SS_DARK);
  tft.fillCircle(cx, cy, r, SS_WHITE);
  for (int dy = -r; dy < 0; ++dy) {
    int dx = (int)sqrtf((float)(r * r - dy * dy));
    tft.drawFastHLine(cx - dx, cy + dy, 2 * dx + 1, SS_RED);
  }
  tft.fillRect(cx - r, cy - 3, 2 * r + 1, 7, SS_DARK);
  tft.fillCircle(cx, cy, 11, SS_DARK);
  tft.fillCircle(cx, cy, 7, SS_WHITE);
}

void drawHome() {
  tft.setTextWrap(false);
  tft.fillScreen(SS_BG);
  tft.fillRect(0, 0, 320, 100, SS_DARK);
  tft.fillRect(0, 100, 320, 4, SS_GOLD);
  tft.fillRect(0, 104, 320, 2, SS_REDD);
  drawBall(262, 50, 34);
  tft.setTextSize(4);
  tft.setTextColor(SS_REDD); tft.setCursor(22, 26); tft.print("POKEDEX");
  tft.setTextColor(SS_WHITE); tft.setCursor(20, 24); tft.print("POKEDEX");
  tft.setTextColor(SS_BG2); tft.setTextSize(1);
  tft.setCursor(22, 66); tft.print("KANTO A SINNOH  -  493 ESPECIES");
  tft.setCursor(22, 78); tft.print("Reconocimiento IA sin conexion");

  const char* labels[4] = {"ESCANEAR", "POKEDEX", "MASCOTA", "OPCIONES"};
  for (int i = 0; i < 4; ++i) {
    int y = 110 + i * 32;
    uint16_t fill = i == 0 ? SS_RED : (i == 1 ? SS_STEEL : (i == 2 ? SS_GREEN : SS_DARK));
    tft.fillRoundRect(30, y, 260, 30, 10, fill);
    tft.drawRoundRect(30, y, 260, 30, 10, i == 0 ? SS_REDD : (i == 3 ? SS_STEEL : SS_DARK));
    tft.drawRoundRect(32, y + 2, 256, 26, 8, i == 0 ? SS_REDL : SS_BG2);
    tft.setTextColor(SS_WHITE); printCentered(labels[i], 160, y + 8, 2);
  }
  if (!touchPresent) { tft.setTextColor(SS_BG2); tft.setTextSize(1); tft.setCursor(22, 90); tft.print("Touch no detectado"); }
  uiMode = UI_HOME;
}

void drawOptions() {
  tft.setTextWrap(false);
  tft.fillScreen(SS_BG);
  tft.fillRect(0, 0, 320, 34, SS_DARK);
  tft.fillRect(0, 34, 320, 3, SS_GOLD);
  tft.setTextColor(SS_WHITE); tft.setTextSize(2); tft.setCursor(12, 10); tft.print("OPCIONES");
  tft.fillRoundRect(14, 52, 292, 54, 10, SS_STEEL);
  tft.drawRoundRect(14, 52, 292, 54, 10, SS_DARK);
  tft.setTextColor(SS_WHITE); tft.setTextSize(2); tft.setCursor(26, 62); tft.print("Voltear 180");
  tft.setTextSize(1); tft.setCursor(26, 84); tft.print("Gira la pantalla y el tactil");
  tft.fillRoundRect(232, 66, 64, 26, 13, flipped ? SS_GREEN : SS_REDD);
  tft.fillCircle(flipped ? 283 : 245, 79, 10, SS_WHITE);
  tft.fillRoundRect(14, 116, 292, 54, 10, SS_STEEL);
  tft.drawRoundRect(14, 116, 292, 54, 10, SS_DARK);
  tft.setTextColor(SS_WHITE); tft.setTextSize(2); tft.setCursor(26, 126); tft.print("Girar camara");
  tft.setTextSize(1); tft.setCursor(26, 148); tft.print("Toca para cambiar el giro");
  tft.fillRoundRect(232, 130, 64, 26, 13, SS_DARK);
  tft.setTextColor(SS_WHITE); printCentered(camRot == 0 ? "0" : camRot == 1 ? "90" : camRot == 2 ? "180" : "270", 264, 137, 2);
  tft.fillRoundRect(14, 190, 292, 40, 10, SS_RED);
  tft.drawRoundRect(14, 190, 292, 40, 10, SS_REDD);
  tft.setTextColor(SS_WHITE); printCentered("VOLVER", 160, 203, 2);
  uiMode = UI_OPTIONS;
}

void setFlipped(bool f) {
  flipped = f;
  Preferences op; op.begin("pnopt", false); op.putBool("flip", flipped); op.end();
  tft.setRotation(flipped ? 3 : 1);
}

// Devuelve la cadena evolutiva (hasta 3) a la que pertenece 'id'.
int buildChain(uint16_t id, int* chain) {
  int root = id;
  for (int guard = 0; guard < 3; ++guard) {
    int prev = -1;
    for (int i = 0; i < POKE_COUNT; ++i) {
      if (pgm_read_word(&POKE_UI_EVOLVES_TO[i]) == (uint16_t)(root + 1)) { prev = i; break; }
    }
    if (prev < 0) break;
    root = prev;
  }
  int n = 0, cur = root;
  while (n < 3) {
    chain[n++] = cur;
    uint16_t nx = pgm_read_word(&POKE_UI_EVOLVES_TO[cur]);
    if (nx == 0 || nx > POKE_COUNT) break;
    cur = nx - 1;
  }
  return n;
}

void drawEntryTabs() {
  static const char* labels[3] = {"INFO", "ATAQUES", "EVOLUCION"};
  tft.fillRect(0, 199, 320, 41, SS_BG);
  tft.fillRoundRect(4, 204, 30, 32, 6, SS_STEEL);
  tft.drawRoundRect(4, 204, 30, 32, 6, SS_DARK);
  tft.fillTriangle(24, 212, 24, 228, 13, 220, SS_WHITE);
  tft.fillRoundRect(286, 204, 30, 32, 6, SS_STEEL);
  tft.drawRoundRect(286, 204, 30, 32, 6, SS_DARK);
  tft.fillTriangle(296, 212, 296, 228, 307, 220, SS_WHITE);
  for (int i = 0; i < 3; ++i) {
    int x = 38 + i * 83;
    bool on = (dexPage == i);
    tft.fillRoundRect(x, 204, 79, 32, 6, on ? SS_RED : SS_STEEL);
    tft.drawRoundRect(x, 204, 79, 32, 6, on ? SS_REDD : SS_DARK);
    if (on) tft.drawRoundRect(x + 2, 206, 75, 28, 5, SS_REDL);
    tft.setTextColor(SS_WHITE);
    printCentered(labels[i], x + 39, 216, 1);
  }
}

void drawEntry() {
  const uint16_t id = viewId;
  tft.setTextWrap(false);
  tft.fillScreen(SS_BG);
  char title[32];
  snprintf(title, sizeof(title), "No.%03d %s", id + 1, (const char*)POKE_UI_NAMES[id]);
  drawHeader(title, "INICIO");
  if (dexHas(id)) {  // marca de Pokedex: ya adoptado alguna vez
    tft.fillCircle(246, 13, 7, SS_WHITE);
    for (int dy = -7; dy < 0; ++dy) { int dx = (int)sqrtf((float)(49 - dy * dy)); tft.drawFastHLine(246 - dx, 13 + dy, 2 * dx + 1, SS_REDD); }
    tft.drawFastHLine(239, 13, 15, SS_DARK); tft.fillCircle(246, 13, 2, SS_DARK);
  }

  // Escenario con disco para el sprite.
  tft.fillRoundRect(6, 34, 116, 112, 8, SS_DARK);
  tft.drawRoundRect(6, 34, 116, 112, 8, SS_STEEL);
  drawSprite(id, 16, 41, 2, SS_DARK, true, SS_BG2, SS_WHITE);

  drawTypePlate(6, 152, 116, POKE_TYPE1[id]);
  if (POKE_TYPE2[id] != 0) drawTypePlate(6, 174, 116, POKE_TYPE2[id]);

  drawPanel(128, 34, 186, 162);
  const int tx = 138;
  if (dexPage == 0) {
    tft.setTextSize(1);
    tft.setTextColor(SS_RED); tft.setCursor(tx, 42); tft.print("INFORMACION");
    tft.drawFastHLine(tx, 52, 166, SS_BG2);
    tft.setTextColor(SS_INK);
    printWrapped((const char*)POKE_UI_DESC[id], tx, 58, 27, 4, 11);

    tft.setTextColor(SS_RED); tft.setCursor(tx, 106); tft.print("EVOLUCION");
    tft.setTextColor(SS_INK);
    uint16_t next = pgm_read_word(&POKE_UI_EVOLVES_TO[id]);
    uint8_t level = pgm_read_byte(&POKE_UI_EVOLVE_LEVEL[id]);
    tft.setCursor(tx, 118);
    if (next > 0 && next <= POKE_COUNT) {
      if (level > 0) tft.printf("Nv.%d > #%03d %s", level, next, (const char*)POKE_UI_NAMES[next - 1]);
      else tft.printf("Especial > #%03d %s", next, (const char*)POKE_UI_NAMES[next - 1]);
    } else {
      tft.print("No evoluciona");
    }

    const bool scanned = haveResult && !browsing && id == resultIds[0];
    tft.setTextColor(SS_RED); tft.setCursor(tx, 136);
    tft.print(scanned ? "COINCIDENCIA" : "MODO EXPLORACION");
    if (scanned) {
      tft.setTextColor(SS_INK); tft.setCursor(tx + 84, 136); tft.printf("%.1f%%", resultPct[0]);
      drawConfidenceBar(tx, 148, 166, resultPct[0]);
      tft.setTextColor(SS_STEEL); tft.setCursor(tx, 164);
      tft.printf("%s %.0f%%  %s %.0f%%", (const char*)POKE_UI_NAMES[resultIds[1]], resultPct[1],
                 (const char*)POKE_UI_NAMES[resultIds[2]], resultPct[2]);
      tft.setCursor(tx, 175); tft.printf("IA: %lu ms", (unsigned long)inferenceMs);
    } else {
      tft.setTextColor(SS_STEEL); tft.setCursor(tx, 150); tft.print("Usa las flechas para");
      tft.setCursor(tx, 162); tft.print("recorrer la Pokedex");
    }
    tft.setTextColor(SS_RED); tft.setCursor(tx, 186); tft.print("Toca el sprite: ADOPTAR");
  } else if (dexPage == 1) {
    tft.setTextSize(1);
    tft.setTextColor(SS_RED); tft.setCursor(tx, 42); tft.print("ATAQUES POR NIVEL");
    for (int i = 0; i < 8; ++i) {
      int y = 56 + i * 17;
      if (i % 2 == 0) tft.fillRect(133, y - 4, 176, 16, SS_STRIPE);
      uint8_t level = pgm_read_byte(&POKE_UI_MOVE_LEVELS[id][i]);
      tft.setTextColor(SS_RED); tft.setCursor(tx, y); tft.printf("Nv.%02d", level);
      tft.setTextColor(SS_INK); tft.setCursor(tx + 42, y); tft.print((const char*)POKE_UI_MOVES[id][i]);
    }
  } else {
    tft.setTextSize(1);
    tft.setTextColor(SS_RED); tft.setCursor(tx, 42); tft.print("CADENA EVOLUTIVA");
    int chain[3];
    int n = buildChain(id, chain);
    if (n < 2) {
      drawSprite(id, 178, 62, 2, SS_PANEL);
      tft.setTextColor(SS_INK); printCentered("No evoluciona", 221, 168, 1);
    } else {
      const int stride = 62, total = n * 48 + (n - 1) * (stride - 48);
      int x0 = 128 + (186 - total) / 2;
      for (int i = 0; i < n; ++i) {
        int x = x0 + i * stride;
        if (chain[i] == id) {
          tft.drawRoundRect(x - 4, 66, 56, 56, 7, SS_GOLD);
          tft.drawRoundRect(x - 3, 67, 54, 54, 6, SS_GOLD);
        }
        drawSprite(chain[i], x, 70, 1, SS_PANEL);
        char nm[11];
        strncpy(nm, (const char*)POKE_UI_NAMES[chain[i]], 10); nm[10] = 0;
        tft.setTextColor(SS_INK); printCentered(nm, x + 24, 128, 1);
        char lv[12];
        if (i == 0) snprintf(lv, sizeof(lv), "BASE");
        else {
          uint8_t l = pgm_read_byte(&POKE_UI_EVOLVE_LEVEL[chain[i - 1]]);
          if (l > 0) snprintf(lv, sizeof(lv), "Nv.%d", l); else snprintf(lv, sizeof(lv), "ESPECIAL");
        }
        tft.setTextColor(SS_RED); printCentered(lv, x + 24, 142, 1);
        if (i + 1 < n) {
          int ax = x + 48 + (stride - 48) / 2;
          tft.fillTriangle(ax - 3, 90, ax - 3, 102, ax + 4, 96, SS_STEEL);
        }
      }
    }
  }
  drawEntryTabs();
  uiMode = UI_RESULT;
}

void drawResult() {
  viewId = resultIds[0];
  browsing = false;
  dexPage = 0;
  drawEntry();
}

void drawLiveMarks() {
  // Marcas del visor sobre la zona que usa la IA (cuadrado central derecho).
  const int x0 = 44, x1 = 276, y0 = 6, y1 = 196, L = 18;  // cuadrado central que analiza la IA (x 40..280)
  tft.drawFastHLine(x0, y0, L, SS_GOLD); tft.drawFastVLine(x0, y0, L, SS_GOLD);
  tft.drawFastHLine(x1 - L, y0, L, SS_GOLD); tft.drawFastVLine(x1, y0, L, SS_GOLD);
  tft.drawFastHLine(x0, y1, L, SS_GOLD); tft.drawFastVLine(x0, y1 - L, L, SS_GOLD);
  tft.drawFastHLine(x1 - L, y1, L, SS_GOLD); tft.drawFastVLine(x1, y1 - L, L, SS_GOLD);
  tft.fillRoundRect(6, 6, 52, 16, 5, SS_RED);
  tft.setTextColor(SS_WHITE); printCentered("EN VIVO", 32, 11, 1);
}

void drawLiveBar() {
  tft.fillRect(0, 202, 320, 38, SS_DARK);
  tft.drawFastHLine(0, 202, 320, SS_GOLD);
  tft.fillRoundRect(8, 207, 186, 28, 8, SS_RED);
  tft.drawRoundRect(8, 207, 186, 28, 8, SS_REDL);
  tft.setTextColor(SS_WHITE); printCentered("CAPTURAR", 101, 214, 2);
  tft.fillRoundRect(202, 207, 110, 28, 8, SS_STEEL);
  tft.drawRoundRect(202, 207, 110, 28, 8, SS_BG2);
  printCentered("VOLVER", 257, 214, 2);
}

void drawLiveOverlay() {
  drawLiveMarks();
  drawLiveBar();
  uiMode = UI_LIVE;
}

// ---------------------------------------------------------------------------
// Tamagotchi (mecanicas inspiradas en TamaPoke, codigo propio). 4 necesidades,
// cacas, nivel por tiempo real (+1/hora, con catch-up si hay NTP), evolucion
// con confirmacion, huida, liberar y Pokedex persistente. Todo en NVS.
// ---------------------------------------------------------------------------
struct Pet {
  uint8_t magic, species, food, fun, energy, hyg, sleeping, poops, slips, pad;
  uint16_t zeroMin;
  uint32_t ageMin;
  uint32_t lastEpoch;
};
Pet pet = {};
inline int petSp() { return pet.species | (pet.pad << 8); }  // especie 0..492 (pad = byte alto)
inline void petSetSp(int v) { pet.species = v & 255; pet.pad = v >> 8; }
bool petExists = false, petHop = false, petDirty = false, runawayFlag = false;
uint8_t dexBits[(POKE_COUNT + 7) / 8] = {0};
Preferences petPrefs;
unsigned long lastPetTick = 0, lastPetAnim = 0, lastPetSave = 0, adoptArmedUntil = 0, petNoteUntil = 0;
char petNote[40] = "";
uint8_t confirmKind = 0;  // 0 evolucionar, 1 liberar

bool dexHas(uint16_t id) { return id < POKE_COUNT && (dexBits[id >> 3] >> (id & 7)) & 1; }
void dexMark(uint16_t id) { if (id < POKE_COUNT) dexBits[id >> 3] |= (1 << (id & 7)); }
int dexCount() { int n = 0; for (int i = 0; i < POKE_COUNT; ++i) n += dexHas(i); return n; }

bool timeValid() { return time(nullptr) > 1700000000; }
uint32_t nowEpoch() { return timeValid() ? (uint32_t)time(nullptr) : 0; }
int petLevel() { return min(100, 1 + (int)(pet.ageMin / 60)); }
void bump(uint8_t& v, int d) { v = (uint8_t)constrain((int)v + d, 0, 100); }
void setNote(const char* s) { strncpy(petNote, s, sizeof(petNote) - 1); petNote[sizeof(petNote) - 1] = 0; petNoteUntil = millis() + 2500; }

void petSave() {
  if (timeValid()) pet.lastEpoch = nowEpoch();
  if (petPrefs.begin("pet", false)) {
    petPrefs.putBytes("p", &pet, sizeof(pet));
    petPrefs.putBytes("d", dexBits, sizeof(dexBits));
    petPrefs.end();
  }
  petDirty = false; lastPetSave = millis();
}

void petLoad() {
  if (petPrefs.begin("pet", true)) {
    if (petPrefs.getBytesLength("p") == sizeof(pet)) {
      petPrefs.getBytes("p", &pet, sizeof(pet));
      petExists = (pet.magic == 0xA8 && petSp() < POKE_COUNT);
    }
    size_t dl = petPrefs.getBytesLength("d");  // acepta el formato antiguo de 151 especies (19 bytes)
    if (dl > 0 && dl <= sizeof(dexBits)) petPrefs.getBytes("d", dexBits, dl);
    petPrefs.end();
  }
}

int petEvolveLevel() {
  uint8_t lv = pgm_read_byte(&POKE_UI_EVOLVE_LEVEL[petSp()]);
  return (lv ? lv : 25) + pet.slips;  // los descuidos retrasan la evolucion
}
bool petCanEvolve() {
  uint16_t nx = pgm_read_word(&POKE_UI_EVOLVES_TO[petSp()]);
  return petExists && nx > 0 && nx <= POKE_COUNT && petLevel() >= petEvolveLevel();
}

// Un minuto de vida. Devuelve false si la mascota se escapa.
bool petStep() {
  if (!petExists) return false;
  pet.ageMin++;
  const uint32_t a = pet.ageMin;
  if (pet.sleeping) {
    bump(pet.energy, 2);
    if (a % 9 == 0) bump(pet.food, -1);
    if (a % 12 == 0) bump(pet.fun, -1);
    if (a % 10 == 0) bump(pet.hyg, -1);
    if (pet.energy >= 100) pet.sleeping = 0;
  } else {
    if (a % 3 == 0) bump(pet.food, -1);
    if (a % 4 == 0) bump(pet.fun, -1);
    if (a % 5 == 0) bump(pet.energy, -1);
    if (a % 5 == 0) bump(pet.hyg, -1);
    if (a % 45 == 0 && pet.poops < 4) pet.poops++;
  }
  if (pet.poops && a % 10 == 0) bump(pet.hyg, -(int)pet.poops);
  if ((pet.food <= 10 || pet.fun <= 10 || pet.energy <= 10 || pet.hyg <= 10) && a % 30 == 0 && pet.slips < 5) pet.slips++;
  if (pet.food == 0 && pet.fun == 0 && pet.energy == 0 && pet.hyg == 0) pet.zeroMin++; else pet.zeroMin = 0;
  if (pet.zeroMin >= 60) {  // todo a cero durante 1 h: se escapa
    petExists = false; runawayFlag = true;
    memset(&pet, 0, sizeof(pet));
    petSave();
    return false;
  }
  return true;
}

const char* petStatus() {
  if (millis() < petNoteUntil) return petNote;
  if (pet.sleeping) return "Zzz... esta durmiendo";
  if (petCanEvolve()) return "Toca el sprite: EVOLUCIONAR!";
  if (pet.food < 20) return "Tiene mucha hambre!";
  if (pet.hyg < 20 || pet.poops >= 3) return "Esta sucio. Hace falta un bano";
  if (pet.energy < 15) return "Esta agotado. Apaga la luz";
  if (pet.fun < 20) return "Se aburre. Juega con el";
  if (pet.food >= 70 && pet.fun >= 70 && pet.energy >= 70 && pet.hyg >= 70) return "Esta muy feliz!";
  return "Esta tranquilo";
}

// ---------------------------------------------------------------------------
// Escena de la mascota (direccion artistica inspirada en TamaPoke): cielo segun
// la hora real (amanecer/dia/atardecer/noche), suelo segun el bioma del tipo,
// botones de iconos en arco abajo y HUD compacto arriba. Solo primitivas GFX.
// ---------------------------------------------------------------------------
constexpr int HORIZON = 148;
enum Biome { B_MEADOW, B_BEACH, B_FOREST, B_VOLCANO, B_MOUNTAIN, B_SNOW };
uint16_t skyBand[8];
uint16_t gndA, gndB, gndShadow;
int drawnPoops = 0, sceneBiome = B_MEADOW, scenePeriodNow = 1;
const int BTN_X[4] = {52, 118, 202, 268};
const int BTN_Y[4] = {214, 222, 222, 214};

int scenePeriod() {  // 0 amanecer, 1 dia, 2 atardecer, 3 noche
  if (pet.sleeping) return 3;
  if (!timeValid()) return 1;
  time_t n = time(nullptr); struct tm t; localtime_r(&n, &t);
  int h = t.tm_hour;
  if (h >= 6 && h < 9) return 0;
  if (h >= 9 && h < 18) return 1;
  if (h >= 18 && h < 21) return 2;
  return 3;
}

int biomeOf(uint8_t t) {
  switch (t) {
    case 10: return B_VOLCANO;
    case 11: return B_BEACH;
    case 15: return B_SNOW;
    case 12: case 7: case 4: case 8: case 17: return B_FOREST;
    case 5: case 6: case 2: case 9: return B_MOUNTAIN;
    default: return B_MEADOW;
  }
}

uint16_t mixc(int r1, int g1, int b1, int r2, int g2, int b2, int num, int den) {
  return c565(r1 + (r2 - r1) * num / den, g1 + (g2 - g1) * num / den, b1 + (b2 - b1) * num / den);
}
uint16_t shade(int r, int g, int b, int pct) { return c565(r * pct / 100, g * pct / 100, b * pct / 100); }

void setupScene() {
  scenePeriodNow = scenePeriod();
  sceneBiome = biomeOf(POKE_TYPE1[petSp()]);
  static const int top[4][3] = {{120, 120, 190}, {88, 160, 236}, {80, 60, 130}, {10, 14, 40}};
  static const int bot[4][3] = {{250, 180, 140}, {176, 220, 250}, {250, 130, 90}, {40, 50, 100}};
  const int* t = top[scenePeriodNow]; const int* b = bot[scenePeriodNow];
  for (int i = 0; i < 8; ++i) {
    int r1 = t[0], g1 = t[1], b1 = t[2], r2 = b[0], g2 = b[1], b2 = b[2];
    if (sceneBiome == B_VOLCANO && scenePeriodNow != 3) { r1 = (r1 + 200) / 2; g1 = (g1 + 90) / 2; b1 = (b1 + 60) / 2; r2 = (r2 + 240) / 2; g2 = (g2 + 120) / 2; b2 = (b2 + 70) / 2; }
    skyBand[i] = mixc(r1, g1, b1, r2, g2, b2, i, 7);
  }
  static const int gA[6][3] = {{96, 184, 84}, {236, 214, 150}, {52, 120, 66}, {70, 50, 52}, {140, 140, 150}, {236, 242, 250}};
  static const int gB[6][3] = {{86, 170, 76}, {226, 202, 138}, {46, 108, 60}, {84, 54, 50}, {128, 128, 140}, {222, 230, 242}};
  static const int lum[4] = {90, 100, 78, 42};
  int L = lum[scenePeriodNow];
  gndA = shade(gA[sceneBiome][0], gA[sceneBiome][1], gA[sceneBiome][2], L);
  gndB = shade(gB[sceneBiome][0], gB[sceneBiome][1], gB[sceneBiome][2], L);
  gndShadow = shade(gA[sceneBiome][0], gA[sceneBiome][1], gA[sceneBiome][2], L * 55 / 100);
  if (sceneBiome == B_BEACH) {  // el mar en el horizonte
    skyBand[6] = shade(40, 150, 200, L); skyBand[7] = shade(60, 170, 215, L);
  }
}

uint16_t sceneBg(int x, int y) {
  if (y < HORIZON) return skyBand[y * 8 / HORIZON];
  int dx = x - 160, dy = y - 164;
  if (dx * dx * 36 + dy * dy * 1156 <= 41616) return gndShadow;
  return ((y / 6) & 1) ? gndB : gndA;
}

uint32_t rngState = 12345;
int rnd(int n) { rngState = rngState * 1664525u + 1013904223u; return (int)((rngState >> 16) % (uint32_t)n); }

void drawCloud(int x, int y) {
  tft.fillCircle(x, y + 4, 8, SS_WHITE); tft.fillCircle(x + 12, y, 11, SS_WHITE);
  tft.fillCircle(x + 26, y + 4, 8, SS_WHITE); tft.fillRect(x, y + 4, 27, 8, SS_WHITE);
}

void drawTree(int x, int base, int h, uint16_t dark, uint16_t light, uint16_t cap) {
  tft.fillRect(x - 3, base - 12, 6, 14, c565(96, 64, 36));
  tft.fillTriangle(x, base - h, x - 18, base - 8, x + 18, base - 8, dark);
  tft.fillTriangle(x, base - h - 14, x - 13, base - h + 12, x + 13, base - h + 12, light);
  if (cap) tft.fillTriangle(x, base - h - 14, x - 6, base - h - 2, x + 6, base - h - 2, cap);
}

void drawPoops() {
  static const int px[4] = {82, 238, 60, 262}, py[4] = {178, 180, 160, 162};
  for (int i = 0; i < pet.poops && i < 4; ++i) {
    uint16_t c = c565(120, 72, 30), hi = c565(160, 100, 44);
    tft.fillCircle(px[i], py[i] + 4, 8, c); tft.fillCircle(px[i], py[i] - 3, 6, c);
    tft.fillCircle(px[i], py[i] - 9, 4, c); tft.fillCircle(px[i] - 3, py[i] - 4, 2, hi);
  }
  drawnPoops = pet.poops;
}

void drawBtnIcon(int i, int cx, int cy, bool active) {
  tft.fillCircle(cx, cy, 22, SS_DARK);
  tft.drawCircle(cx, cy, 22, active ? SS_GOLD : SS_WHITE);
  tft.drawCircle(cx, cy, 21, active ? SS_GOLD : SS_BG2);
  if (i == 0) {  // manzana
    tft.fillCircle(cx - 4, cy + 2, 8, SS_RED); tft.fillCircle(cx + 4, cy + 2, 8, SS_RED);
    tft.fillTriangle(cx, cy - 6, cx + 8, cy - 11, cx + 4, cy - 3, SS_GREEN);
    tft.drawFastVLine(cx, cy - 9, 5, c565(120, 72, 30));
  } else if (i == 1) {  // pokeball
    tft.fillCircle(cx, cy, 11, SS_WHITE);
    for (int dy = -11; dy < 0; ++dy) { int dx = (int)sqrtf((float)(121 - dy * dy)); tft.drawFastHLine(cx - dx, cy + dy, 2 * dx + 1, SS_RED); }
    tft.fillRect(cx - 11, cy - 1, 23, 3, SS_DARK); tft.fillCircle(cx, cy, 4, SS_DARK); tft.fillCircle(cx, cy, 2, SS_WHITE);
  } else if (i == 2) {  // luna / sol
    if (!active) { tft.fillCircle(cx - 1, cy, 10, SS_GOLD); tft.fillCircle(cx + 5, cy - 4, 9, SS_DARK); }
    else {
      tft.fillCircle(cx, cy, 6, SS_GOLD);
      for (int k = 0; k < 8; ++k) { float a = k * 0.7854f; tft.drawLine(cx + (int)(9 * cosf(a)), cy + (int)(9 * sinf(a)), cx + (int)(13 * cosf(a)), cy + (int)(13 * sinf(a)), SS_GOLD); }
    }
  } else {  // burbujas
    tft.drawCircle(cx - 5, cy + 4, 7, c565(150, 220, 255)); tft.drawCircle(cx + 6, cy - 2, 6, c565(150, 220, 255));
    tft.drawCircle(cx - 1, cy - 8, 4, SS_WHITE); tft.drawPixel(cx - 7, cy + 2, SS_WHITE); tft.drawPixel(cx + 4, cy - 4, SS_WHITE);
  }
}

void drawButtons() {
  for (int i = 0; i < 4; ++i) drawBtnIcon(i, BTN_X[i], BTN_Y[i], i == 2 && pet.sleeping);
}

void drawMiniIcon(int k, int x, int y) {
  if (k == 0) { tft.fillCircle(x + 4, y + 5, 4, SS_RED); tft.drawPixel(x + 5, y, SS_GREEN); tft.drawPixel(x + 6, y + 1, SS_GREEN); }
  else if (k == 1) { tft.fillCircle(x + 4, y + 4, 4, SS_GOLD); tft.drawPixel(x + 3, y + 3, SS_INK); tft.drawPixel(x + 5, y + 3, SS_INK); tft.drawFastHLine(x + 3, y + 6, 3, SS_INK); }
  else if (k == 2) { tft.fillTriangle(x + 5, y, x + 1, y + 5, x + 4, y + 5, SS_GOLD); tft.fillTriangle(x + 4, y + 4, x + 7, y + 4, x + 3, y + 9, SS_GOLD); }
  else { tft.fillCircle(x + 4, y + 6, 3, c565(80, 170, 255)); tft.fillTriangle(x + 4, y, x + 1, y + 5, x + 7, y + 5, c565(80, 170, 255)); }
}

void drawHud() {
  tft.fillRect(0, 0, 320, 24, SS_DARK);
  tft.drawFastHLine(0, 24, 320, SS_STEEL);
  tft.setTextSize(1); tft.setTextColor(SS_WHITE);
  tft.setCursor(6, 3); tft.printf("%.9s Nv.%d", (const char*)POKE_UI_NAMES[petSp()], petLevel());
  if (timeValid()) {
    time_t n = time(nullptr); struct tm t; localtime_r(&n, &t);
    tft.setTextColor(SS_BG2); tft.setCursor(6, 13); tft.printf("%02d:%02d", t.tm_hour, t.tm_min);
  }
  const uint8_t v[4] = {pet.food, pet.fun, pet.energy, pet.hyg};
  for (int i = 0; i < 4; ++i) {
    int x = 104 + i * 44;
    drawMiniIcon(i, x, 6);
    tft.fillRoundRect(x + 12, 8, 28, 7, 3, SS_STEEL);
    int fill = 24 * v[i] / 100;
    if (fill > 0) tft.fillRoundRect(x + 14, 9, fill, 5, 2, v[i] < 25 ? SS_RED : (v[i] < 50 ? SS_ORANGE : SS_GREEN));
  }
  // casa = volver al inicio
  tft.fillRoundRect(284, 3, 32, 18, 5, SS_REDD);
  tft.fillTriangle(300, 6, 290, 13, 310, 13, SS_WHITE);
  tft.fillRect(293, 13, 14, 6, SS_WHITE); tft.fillRect(298, 15, 4, 4, SS_REDD);
}

void drawPill() {
  const char* s = petStatus();
  tft.fillRoundRect(20, 28, 280, 16, 8, SS_DARK);
  tft.drawRoundRect(20, 28, 280, 16, 8, SS_BG2);
  tft.setTextColor(SS_WHITE); printCentered(s, 160, 32, 1);
}

void drawScene() {
  setupScene();
  for (int py = 0; py < 116; ++py) for (int px = 0; px < 112; ++px) bgZone[py * 112 + px] = sceneBg(104 + px, 56 + py);
  for (int i = 0; i < 8; ++i) tft.fillRect(0, i * HORIZON / 8, 320, (i + 1) * HORIZON / 8 - i * HORIZON / 8, skyBand[i]);
  const int per = scenePeriodNow, bio = sceneBiome;
  rngState = 777;
  // cuerpos celestes y nubes (fuera de la zona de la mascota)
  if (per == 3) {
    tft.fillCircle(48, 76, 14, c565(236, 236, 214)); tft.fillCircle(55, 71, 12, skyBand[1]);
    for (int i = 0; i < 16; ++i) {
      int sx = rnd(2) ? 8 + rnd(88) : 224 + rnd(88), sy = 50 + rnd(80);
      tft.drawPixel(sx, sy, SS_WHITE);
      if (i % 4 == 0) { tft.drawPixel(sx + 1, sy, SS_BG2); tft.drawPixel(sx - 1, sy, SS_BG2); tft.drawPixel(sx, sy + 1, SS_BG2); tft.drawPixel(sx, sy - 1, SS_BG2); }
    }
  } else {
    int sy = per == 1 ? 74 : 112;
    uint16_t sunC = per == 1 ? c565(255, 226, 90) : c565(255, 160, 70);
    tft.fillCircle(46, sy, 15, sunC); tft.drawCircle(46, sy, 17, shade(255, 230, 150, 80));
    if (bio != B_VOLCANO) { drawCloud(236, 62); drawCloud(268, 96); }
  }
  // fondo del bioma (antes del suelo)
  if (bio == B_MEADOW) { tft.fillCircle(30, 156, 46, shade(70, 150, 70, 100 - 10 * (per == 3) * 4)); tft.fillCircle(292, 158, 50, shade(80, 160, 74, scenePeriodNow == 3 ? 52 : 95)); }
  else if (bio == B_MOUNTAIN) {
    tft.fillTriangle(40, 84, -6, HORIZON, 90, HORIZON, shade(128, 132, 150, per == 3 ? 45 : 90));
    tft.fillTriangle(40, 84, 29, 104, 51, 104, SS_WHITE);
    tft.fillTriangle(282, 96, 236, HORIZON, 330, HORIZON, shade(110, 114, 134, per == 3 ? 45 : 90));
    tft.fillTriangle(282, 96, 271, 116, 293, 116, SS_WHITE);
  } else if (bio == B_VOLCANO) {
    tft.fillTriangle(272, 88, 224, HORIZON, 324, HORIZON, c565(86, 70, 76));
    tft.fillTriangle(272, 88, 263, 104, 281, 104, c565(255, 110, 40));
    tft.fillCircle(274, 74, 7, c565(150, 150, 150)); tft.fillCircle(282, 62, 9, c565(130, 130, 134));
  }
  // suelo
  for (int y = HORIZON; y < 240; y += 6) tft.fillRect(0, y, 320, min(6, 240 - y), ((y / 6) & 1) ? gndB : gndA);
  // decoracion de primer plano (fuera de la zona 100..220)
  const int L = per == 3 ? 55 : 100;
  if (bio == B_MEADOW) {
    for (int i = 0; i < 12; ++i) {
      int fx = i < 6 ? 10 + rnd(84) : 226 + rnd(84), fy = 156 + rnd(36);
      uint16_t fc = (i % 3 == 0) ? shade(255, 90, 100, L) : (i % 3 == 1 ? shade(255, 230, 90, L) : shade(255, 255, 255, L));
      tft.drawFastVLine(fx, fy + 2, 4, shade(40, 120, 40, L)); tft.fillRect(fx - 1, fy - 1, 3, 3, fc);
    }
  } else if (bio == B_BEACH) {
    for (int i = 0; i < 8; ++i) { int wx = i < 4 ? 8 + rnd(80) : 228 + rnd(80), wy = 128 + rnd(18); tft.drawFastHLine(wx, wy, 14, shade(220, 245, 255, L)); tft.drawFastHLine(wx + 3, wy + 1, 8, shade(220, 245, 255, L)); }
    tft.fillRect(28, 100, 5, 52, shade(120, 80, 44, L));
    for (int k = 0; k < 3; ++k) tft.fillTriangle(30, 98, 10 + k * 20, 114 - (k == 1 ? 14 : 0), 22 + k * 10, 104, shade(50, 150, 70, L));
    for (int i = 0; i < 4; ++i) tft.fillCircle(236 + rnd(70), 170 + rnd(24), 2, shade(250, 190, 200, L));
  } else if (bio == B_FOREST) {
    drawTree(22, 150, 34, shade(30, 90, 50, L), shade(46, 120, 66, L), 0);
    drawTree(66, 156, 28, shade(36, 100, 56, L), shade(58, 136, 74, L), 0);
    drawTree(262, 152, 32, shade(30, 90, 50, L), shade(46, 120, 66, L), 0);
    drawTree(300, 158, 26, shade(36, 100, 56, L), shade(58, 136, 74, L), 0);
    for (int i = 0; i < 6; ++i) tft.fillCircle(i < 3 ? 12 + rnd(80) : 230 + rnd(80), 176 + rnd(18), 5, shade(40, 110, 56, L));
  } else if (bio == B_VOLCANO) {
    tft.fillRect(8, 174, 68, 7, c565(255, 120, 30)); tft.fillRect(12, 175, 58, 2, c565(255, 210, 70));
    tft.fillRect(236, 182, 72, 7, c565(255, 120, 30)); tft.fillRect(240, 183, 62, 2, c565(255, 210, 70));
    for (int i = 0; i < 10; ++i) tft.drawPixel(i < 5 ? 6 + rnd(90) : 224 + rnd(90), 90 + rnd(80), c565(255, 150, 40));
    for (int i = 0; i < 4; ++i) tft.fillCircle(i < 2 ? 14 + rnd(70) : 232 + rnd(70), 160 + rnd(14), 6, c565(60, 44, 46));
  } else if (bio == B_MOUNTAIN) {
    for (int i = 0; i < 6; ++i) { int rx = i < 3 ? 12 + rnd(80) : 232 + rnd(76); tft.fillCircle(rx, 162 + rnd(30), 5 + rnd(4), shade(110, 110, 124, L)); }
  } else {  // nieve
    drawTree(24, 150, 34, shade(40, 90, 80, L), shade(60, 120, 100, L), SS_WHITE);
    drawTree(268, 152, 32, shade(40, 90, 80, L), shade(60, 120, 100, L), SS_WHITE);
    tft.fillCircle(60, 192, 20, shade(250, 252, 255, L)); tft.fillCircle(256, 196, 24, shade(250, 252, 255, L));
    for (int i = 0; i < 18; ++i) tft.drawPixel(i < 9 ? 6 + rnd(92) : 224 + rnd(90), 48 + rnd(100), SS_WHITE);
  }
  drawPoops();
}

int petFrame = 0, petDx = 0;
bool petBusy = false, silhouette = false;

void heart(int x, int y, int s, uint16_t c) {
  tft.fillCircle(x - s / 2, y, s / 2 + 1, c); tft.fillCircle(x + s / 2, y, s / 2 + 1, c);
  tft.fillTriangle(x - s - 1, y + 1, x + s + 1, y + 1, x, y + s + 3, c);
}
void sparkle(int x, int y, int r, uint16_t c) {
  tft.drawFastHLine(x - r, y, 2 * r + 1, c); tft.drawFastVLine(x, y - r, 2 * r + 1, c);
  tft.drawPixel(x - r / 2, y - r / 2, c); tft.drawPixel(x + r / 2, y - r / 2, c);
  tft.drawPixel(x - r / 2, y + r / 2, c); tft.drawPixel(x + r / 2, y + r / 2, c);
}

// 0 manzana, 1 baya, 2 caramelo. 'bite' 0..3 quita mordiscos del lado derecho.
void drawFood(int kind, int x, int y, int bite) {
  if (kind == 0) {
    tft.fillCircle(x - 4, y, 8, SS_RED); tft.fillCircle(x + 4, y, 8, SS_RED);
    tft.fillTriangle(x, y - 7, x + 9, y - 12, x + 4, y - 4, SS_GREEN);
    tft.drawFastVLine(x, y - 10, 5, c565(120, 72, 30));
    tft.drawPixel(x - 6, y - 3, SS_WHITE); tft.drawPixel(x - 5, y - 4, SS_WHITE);
  } else if (kind == 1) {
    tft.fillCircle(x, y, 9, c565(90, 110, 230)); tft.fillCircle(x - 3, y - 3, 2, c565(180, 200, 255));
    tft.fillTriangle(x, y - 8, x + 8, y - 12, x + 3, y - 5, SS_GREEN);
  } else {
    tft.fillCircle(x, y, 7, c565(255, 120, 190)); tft.drawCircle(x, y, 7, SS_WHITE);
    tft.fillTriangle(x - 7, y, x - 15, y - 6, x - 15, y + 6, c565(255, 160, 210));
    tft.fillTriangle(x + 7, y, x + 15, y - 6, x + 15, y + 6, c565(255, 160, 210));
  }
  if (bite > 0) tft.fillCircle(x + 9, y - 3, 3 + bite * 3, sceneBg(x + 14, y - 3));
}

void drawAmbient() {
  const int f = petFrame;
  if (pet.sleeping) {  // Z que suben
    for (int i = 0; i < 3; ++i) {
      int k = (f + i * 3) % 9, zy = 112 - k * 6;
      if (zy < 58) continue;
      tft.setTextColor(SS_WHITE); tft.setTextSize(k < 3 ? 1 : (k < 6 ? 2 : 3));
      tft.setCursor(184 + k * 2, zy); tft.print("Z");
    }
    return;
  }
  const bool dirty = pet.hyg < 35 || pet.poops >= 2;
  const bool hungry = pet.food < 30;
  const bool happy = pet.food >= 70 && pet.fun >= 70 && pet.energy >= 70 && pet.hyg >= 70;
  if (dirty) {  // moscas y vaho
    for (int i = 0; i < 3; ++i) {
      float a = f * 0.9f + i * 2.1f;
      int fx = 160 + (int)(cosf(a) * (34 + i * 4)), fy = 96 + (int)(sinf(a * 1.3f) * 16);
      tft.fillRect(fx, fy, 2, 2, SS_INK); tft.drawPixel(fx - 1, fy - 1, SS_WHITE); tft.drawPixel(fx + 2, fy - 1, SS_WHITE);
    }
    for (int x = 146; x <= 174; x += 14)
      for (int s = 0; s < 3; ++s) {
        int xo = ((f + s) & 1) ? 2 : -2, y = 60 + s * 6;
        tft.drawLine(x + xo, y, x - xo, y + 6, c565(130, 190, 70));
      }
  }
  if (hungry) {  // globo de pensamiento con manzana
    tft.fillCircle(180, 98, 2, SS_WHITE); tft.fillCircle(184, 90, 3, SS_WHITE);
    if (f % 4 != 3) {
      tft.fillCircle(196, 72, 14, SS_WHITE); tft.drawCircle(196, 72, 14, SS_STEEL);
      tft.fillCircle(193, 74, 4, SS_RED); tft.fillCircle(199, 74, 4, SS_RED);
      tft.fillTriangle(196, 70, 202, 65, 198, 71, SS_GREEN);
    }
  }
  if (!dirty && !hungry && (pet.fun < 25 || pet.energy < 20)) {  // gota de sudor / aburrimiento
    int dy = 76 + (f % 4) * 6;
    tft.fillCircle(194, dy + 4, 3, c565(80, 170, 255)); tft.fillTriangle(194, dy - 3, 191, dy + 3, 197, dy + 3, c565(80, 170, 255));
  }
  if (happy) {  // corazones y destellos
    for (int i = 0; i < 2; ++i) {
      int k = (f + i * 4) % 8;
      heart(128 + i * 56 + (k & 1) * 2, 150 - k * 10, 4, SS_RED);
    }
    sparkle(116 + (f % 3) * 36, 84 + (f % 2) * 24, 3, SS_GOLD);
  }
  if (petCanEvolve()) {
    tft.fillRoundRect(116, 60, 40, 16, 6, SS_GOLD);
    tft.setTextColor(SS_INK); printCentered("EVO!", 136, 64, 1);
    sparkle(200 - (f % 3) * 4, 70 + (f % 4) * 8, 3, SS_WHITE);
  }
}

void drawPetSprite() {
  const int zx = 104, zw = 112, zy = 56, zh = 116;
  const int sx = 112 + petDx, sy = petHop ? 62 : 68;
  memcpy(zbuf, bgZone, sizeof(zbuf));
  const uint8_t* alpha = POKE_SPRITE_ALPHA[petSp()];
  const uint16_t* spr = POKE_SPRITES[petSp()];
  for (int r = 0; r < 96; ++r) {
    const int zr = sy + r - zy;
    if (zr < 0 || zr >= zh) continue;
    const int sr = (r >> 1) * 48;
    uint16_t* row = zbuf + zr * zw;
    for (int c = 0; c < 96; ++c) {
      const int zc = sx + c - zx;
      if (zc < 0 || zc >= zw) continue;
      if (alpha[sr + (c >> 1)]) row[zc] = silhouette ? 0xFFFF : spr[sr + (c >> 1)];
    }
  }
  tft.startWrite();
  tft.setAddrWindow(zx, zy, zw, zh);
  tft.writePixels(zbuf, (uint32_t)zw * zh, true);
  tft.endWrite();
  if (!petBusy) drawAmbient();
}

void drawPetStats() {  // HUD + frase + botones (y escena si cambian las cacas)
  if (pet.poops < drawnPoops) { drawScene(); drawPetSprite(); }
  else if (pet.poops > drawnPoops) drawPoops();
  drawHud();
  drawPill();
  drawButtons();
}

void drawPet() {
  tft.setTextWrap(false);
  drawScene();
  petHop = false;
  drawPetSprite();
  drawHud();
  drawPill();
  drawButtons();
  uiMode = UI_PET;
}

void bathAnim() {  // espuma animada sobre la mascota
  for (int f = 0; f < 16; ++f) {
    for (int k = 0; k < 9; ++k) {
      int bx = 106 + (int)(esp_random() % 108), by = 168 - f * 7 + (int)(esp_random() % 34), r = 3 + (int)(esp_random() % 7);
      if (by < 58) by = 58 + k;
      tft.drawCircle(bx, by, r, c565(200, 240, 255));
      tft.drawPixel(bx - r / 3, by - r / 3, SS_WHITE);
    }
    delay(90);
  }
  // destellos de limpio
  petBusy = true;
  for (int f = 0; f < 6; ++f) {
    drawPetSprite();
    for (int k = 0; k < 4; ++k) sparkle(110 + (int)(esp_random() % 100), 62 + (int)(esp_random() % 100), 2 + (f + k) % 3, k & 1 ? SS_GOLD : SS_WHITE);
    delay(100);
  }
  petBusy = false;
  drawPetSprite();
}

void feedAnim() {
  petBusy = true;
  const int kind = esp_random() % 3;
  for (int i = 0; i < 6; ++i) { drawPetSprite(); drawFood(kind, 160, 62 + i * 12, 0); delay(70); }
  for (int b = 1; b <= 3; ++b)
    for (int j = 0; j < 2; ++j) {
      petHop = !petHop;
      drawPetSprite();
      if (b < 3) drawFood(kind, 160, 126, b);
      for (int k = 0; k < 3; ++k) tft.fillRect(146 + (int)(esp_random() % 28), 132 + (int)(esp_random() % 18), 2, 2, c565(230, 200, 150));
      delay(120);
    }
  petHop = false;
  for (int i = 0; i < 6; ++i) {
    drawPetSprite();
    heart(160, 124 - i * 11, 5, SS_RED);
    sparkle(130 + (i % 2) * 60, 90 + i * 6, 3, SS_GOLD);
    delay(90);
  }
  petBusy = false;
}

void shakeAnim() {  // negar con la cabeza
  petBusy = true;
  for (int i = 0; i < 8; ++i) { petDx = (i & 1) ? 6 : -6; drawPetSprite(); delay(70); }
  petDx = 0;
  petBusy = false;
  drawPetSprite();
}

void petPetAnim() {  // caricia: corazones
  petBusy = true;
  for (int i = 0; i < 6; ++i) {
    petHop = (i & 1);
    drawPetSprite();
    heart(140, 110 - i * 9, 4, SS_RED); heart(180, 120 - i * 10, 5, c565(255, 120, 150));
    delay(80);
  }
  petHop = false;
  petBusy = false;
  drawPetSprite();
}

void evoAnim() {  // parpadeo de silueta con destellos
  petBusy = true;
  for (int i = 0; i < 12; ++i) {
    silhouette = (i & 1) == 0;
    drawPetSprite();
    for (int k = 0; k < 3; ++k) sparkle(108 + (int)(esp_random() % 100), 60 + (int)(esp_random() % 104), 2 + (int)(esp_random() % 4), k & 1 ? SS_GOLD : SS_WHITE);
    delay(i < 8 ? 130 : 90);
  }
  silhouette = false;
  petBusy = false;
  drawPetSprite();
}

void petAdopt(uint16_t id) {
  pet = {};
  pet.magic = 0xA8; petSetSp(id);
  pet.food = 70; pet.fun = 70; pet.energy = 80; pet.hyg = 90;
  petExists = true;
  dexMark(id);
  petSave();
  showMessage("Adoptado!", (const char*)POKE_UI_NAMES[id]);
  delay(1300);
  drawPet();
}

void drawConfirm() {
  tft.fillScreen(SS_BG);
  drawHeader(confirmKind == 0 ? "EVOLUCION" : "LIBERAR", nullptr);
  drawPanel(20, 44, 280, 104);
  tft.setTextColor(SS_RED); tft.setTextSize(2);
  tft.setCursor(34, 62); tft.print(confirmKind == 0 ? "Evolucionar?" : "Liberar mascota?");
  tft.setTextColor(SS_INK); tft.setTextSize(1);
  if (confirmKind == 0) {
    uint16_t nx = pgm_read_word(&POKE_UI_EVOLVES_TO[petSp()]);
    tft.setCursor(34, 96); tft.printf("%s -> %s", (const char*)POKE_UI_NAMES[petSp()], (const char*)POKE_UI_NAMES[nx - 1]);
  } else {
    printWrapped("Se ira para siempre. Esta accion no se puede deshacer.", 34, 96, 42, 3, 12);
  }
  tft.fillRoundRect(30, 168, 120, 44, 10, confirmKind == 0 ? SS_GREEN : SS_RED);
  tft.drawRoundRect(30, 168, 120, 44, 10, SS_DARK);
  tft.setTextColor(SS_WHITE); printCentered("ACEPTAR", 90, 183, 2);
  tft.fillRoundRect(170, 168, 120, 44, 10, SS_STEEL);
  tft.drawRoundRect(170, 168, 120, 44, 10, SS_DARK);
  printCentered("CANCELAR", 230, 183, 2);
  uiMode = UI_CONFIRM;
}

void doConfirm(bool yes) {
  if (!yes) { drawPet(); return; }
  if (confirmKind == 0 && petCanEvolve()) {
    uint16_t nx = pgm_read_word(&POKE_UI_EVOLVES_TO[petSp()]);
    drawPet();
    evoAnim();
    petSetSp(nx - 1); pet.slips = 0;
    dexMark(petSp());
    petSave();
    drawPet();
    evoAnim();
    setNote("Evoluciono!");
    drawPet();
  } else if (confirmKind == 1) {
    showMessage("Adios", (const char*)POKE_UI_NAMES[petSp()]);
    petExists = false;
    memset(&pet, 0, sizeof(pet));
    petSave();
    delay(1800);
    drawHome();
  } else {
    drawPet();
  }
}

// Minijuego: para la bola dentro de la zona dorada (3 rondas).
int gRound = 0, gHits = 0, gDir = 1;
float gX = 30, gSpeed = 4;
unsigned long gLast = 0;

void drawGameFrame() {
  tft.fillRoundRect(20, 110, 280, 24, 8, SS_DARK);
  tft.fillRect(132, 110, 56, 24, SS_GOLD);
  tft.fillCircle((int)gX, 122, 9, SS_RED);
  tft.drawCircle((int)gX, 122, 9, SS_WHITE);
}

void drawGameScreen() {
  tft.fillScreen(SS_BG);
  drawHeader("JUGAR", nullptr);
  drawPanel(20, 44, 280, 50);
  tft.setTextColor(SS_INK); tft.setTextSize(1);
  tft.setCursor(32, 56); tft.print("Toca la pantalla cuando la bola");
  tft.setCursor(32, 70); tft.print("este dentro de la zona dorada.");
  tft.setTextColor(SS_RED); tft.setTextSize(2);
  tft.setCursor(20, 160); tft.printf("Ronda %d/3", gRound + 1);
  tft.setTextSize(1); tft.setTextColor(SS_STEEL);
  tft.setCursor(20, 186); tft.printf("Aciertos: %d", gHits);
  drawGameFrame();
  uiMode = UI_GAME;
}

void startGame() {
  if (pet.energy < 15) { setNote("Esta muy cansado"); drawPetStats(); return; }
  gRound = 0; gHits = 0; gX = 30; gDir = 1; gSpeed = 4;
  drawGameScreen();
}

void gameStep() {
  if (millis() - gLast < 20) return;
  gLast = millis();
  gX += gDir * gSpeed;
  if (gX > 290) { gX = 290; gDir = -1; }
  if (gX < 30) { gX = 30; gDir = 1; }
  drawGameFrame();
}

void gameTap() {
  bool hit = fabsf(gX - 160) <= 30;
  if (hit) gHits++;
  tft.setTextSize(3); tft.setTextColor(hit ? SS_GREEN : SS_RED);
  tft.fillRect(150, 150, 170, 40, SS_BG);
  tft.setCursor(160, 156); tft.print(hit ? "BIEN!" : "FALLO");
  delay(650);
  gRound++;
  if (gRound >= 3) {
    bump(pet.fun, 6 + gHits * 9); bump(pet.energy, -8); bump(pet.food, -3); bump(pet.hyg, -2);
    char buf[40]; snprintf(buf, sizeof(buf), "Aciertos %d/3 - se divirtio!", gHits);
    setNote(buf);
    petSave();
    drawPet();
    return;
  }
  gSpeed += 1.8f; gX = 30; gDir = 1;
  drawGameScreen();
}

void petAction(int a) {
  if (pet.sleeping && a != 2) { setNote("Shh... esta durmiendo"); drawPetStats(); return; }
  if (a == 0) {
    if (pet.food >= 95) { shakeAnim(); setNote("No tiene hambre"); }
    else { feedAnim(); bump(pet.food, 30); bump(pet.hyg, -2); setNote("Nam nam! Delicioso"); }
  } else if (a == 1) {
    startGame();
    return;
  } else if (a == 2) {
    pet.sleeping = !pet.sleeping;
    setNote(pet.sleeping ? "A dormir... buenas noches" : "Buenos dias!");
    petSave();
    drawPet();
    return;
  } else {
    if (pet.poops == 0 && pet.hyg >= 90) setNote("Ya esta limpio");
    else { bathAnim(); pet.poops = 0; pet.hyg = 100; bump(pet.fun, -3); setNote("Limpio y reluciente!"); }
  }
  petSave();
  drawPetStats();
  drawPetSprite();
}

void petCatchUp() {
  uint32_t now = nowEpoch();
  if (petExists && pet.lastEpoch > 1700000000 && now > pet.lastEpoch) {
    uint32_t minutes = min((uint32_t)20160, (now - pet.lastEpoch) / 60);  // hasta 2 semanas
    Serial.printf("Catch-up mascota: %lu min\n", (unsigned long)minutes);
    for (uint32_t i = 0; i < minutes; ++i) if (!petStep()) break;
  }
  petSave();
  if (uiMode == UI_PET && petExists) drawPet();
}

void petLoop() {
  static bool caught = false;
  if (!caught && timeValid()) { caught = true; petCatchUp(); }
  if (petExists && millis() - lastPetTick >= 60000) {
    lastPetTick = millis();
    petStep();
    petDirty = true;
    if (uiMode == UI_PET && petExists) drawPetStats();
  }
  if (runawayFlag && uiMode != UI_LIVE) {
    runawayFlag = false;
    showMessage("Se escapo!", "Lo descuidaste demasiado y tu mascota se fue.");
    delay(2800);
    drawHome();
  }
  if (uiMode == UI_PET && petExists && millis() - lastPetAnim > 250) {
    lastPetAnim = millis();
    petFrame++;
    petHop = ((petFrame / 2) & 1) && !pet.sleeping;
    drawPetSprite();
  }
  if (uiMode == UI_PET && petExists && millis() - lastPetAnim > 400) {
    static unsigned long lastPeriodCheck = 0;
    if (millis() - lastPeriodCheck > 30000) { lastPeriodCheck = millis(); if (scenePeriod() != scenePeriodNow) drawPet(); }
  }
  if (uiMode == UI_GAME) gameStep();
  if (petDirty && millis() - lastPetSave > 300000) petSave();
  static bool dimmed = false;
  bool want = (uiMode == UI_PET && petExists && pet.sleeping);
  if (!sleeping && want != dimmed) { dimmed = want; analogWrite(LCD_BL, want ? 25 : 255); }
}

bool readTouchPoint(int& x, int& y) {
  if (!touchPresent) return false;
  Wire.beginTransmission(TOUCH_ADDR);
  Wire.write(0x02); // number of touch points
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)TOUCH_ADDR, 5) != 5) return false;
  uint8_t points = Wire.read();
  uint8_t xh = Wire.read(), xl = Wire.read(), yh = Wire.read(), yl = Wire.read();
  if ((points & 0x0F) == 0) return false;
  lastActivity = millis();
  int rawX = ((xh & 0x0F) << 8) | xl;
  int rawY = ((yh & 0x0F) << 8) | yl;
  // FT6336 reports portrait coordinates. Rotation(1) maps to 320x240.
  if (flipped) {
    x = constrain(319 - rawY, 0, 319);
    y = constrain(rawX, 0, 239);
  } else {
    x = constrain(rawY, 0, 319);
    y = constrain(239 - rawX, 0, 239);
  }
  return true;
}


// Segundo nucleo para la inferencia: reparte los canales de cada capa (ver infer2.h).
static TaskHandle_t pnWorker = nullptr;
static SemaphoreHandle_t pnDone = nullptr;
static PnJobFn pnJob = nullptr;
static void* pnArg = nullptr;
static void pnWorkerTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    pnJob(pnArg);
    xSemaphoreGive(pnDone);
  }
}
static void pnRunOtherImpl(PnJobFn f, void* a) { pnJob = f; pnArg = a; xTaskNotifyGive(pnWorker); }
static void pnWaitOtherImpl() { xSemaphoreTake(pnDone, portMAX_DELAY); }
static void setupInferWorker() {
  pnDone = xSemaphoreCreateBinary();
  if (xTaskCreatePinnedToCore(pnWorkerTask, "infer0", 4096, nullptr, 2, &pnWorker, 0) == pdPASS) {
    pnRunOther = pnRunOtherImpl;
    pnWaitOther = pnWaitOtherImpl;
  }
}

void inferCamera() {
  if (!inferA || !inferB) return;
  showStage("Analizando...");
  uint32_t started = millis();
  // Dos clasificadores: Kanto (1-151) y Johto/Hoenn/Sinnoh (152-493). Gana B si esta claramente mas seguro que A.
  uint8_t idsA[3]; float pctA[3], unkA;
  pokeInfer(cameraChw, inferA, inferB, inferPad, idsA, pctA, &unkA);
  uint16_t idsB[3]; float pctB[3], unkB;
  pokeInfer3(cameraChw, inferA, inferB, inferPad, idsB, pctB, &unkB);
  const bool okA = unkA < PV2_UNK_THR * 100.0f, okB = unkB < PV3_UNK_THR * 100.0f;
  const bool useB = okB && (!okA || pctB[0] > 1.5f * pctA[0]);  // B solo gana si esta claramente mas seguro (medido en simulacion)
  for (int k = 0; k < 3; ++k) { resultIds[k] = useB ? (uint16_t)(idsB[k] + 151) : idsA[k]; resultPct[k] = useB ? pctB[k] : pctA[k]; }
  unknownPct = useB ? unkB : unkA;
  inferenceMs = millis() - started;
  Serial.printf("STAGE: inferencia %lu ms, id=%u %.1f%% desconocido=%.1f%% (Kanto %.1f%%, resto %.1f%%)\n", (unsigned long)inferenceMs, resultIds[0] + 1, resultPct[0], unknownPct, unkA, unkB);
  if (!okA && !okB) {  // ninguna red lo reconoce
    char msg[72];
    snprintf(msg, sizeof(msg), "No parece un Pokemon de Kanto a Sinnoh (%.0f%% seguro). Encuadra mejor.", fminf(unkA, unkB));
    showMessage("No identificado", msg);
    delay(2200);
    drawLiveOverlay();  // vuelve al visor
    return;
  }
  haveResult = true;
  drawResult();
}

#if PN_CAM_UART
#include "driver/uart.h"
constexpr int CAM_RX = 21, CAM_TX = 14;
constexpr uint32_t CAM_BAUD = 3000000;
SemaphoreHandle_t camUartMux = nullptr;
volatile uint32_t camGood = 0, camBad = 0, camRxBytes = 0, camNoSync = 0, camBadHdr = 0, camShort = 0, camBadSum = 0;
static bool camRead(uint8_t* dst, size_t n, uint32_t timeoutMs) {
  uint32_t t0 = millis(); size_t got = 0;
  while (got < n) {
    uint32_t el = millis() - t0;
    if (el >= timeoutMs) return false;
    int r = uart_read_bytes(UART_NUM_1, dst + got, n - got, pdMS_TO_TICKS(min<uint32_t>(timeoutMs - el, 40)));
    if (r > 0) { got += r; camRxBytes = camRxBytes + r; }
  }
  return true;
}
void camSetRot(int r) {
  if (!camUartMux) return;
  xSemaphoreTake(camUartMux, portMAX_DELAY);
  Serial1.write((uint8_t)'R'); Serial1.write((uint8_t)(r & 3));
  xSemaphoreGive(camUartMux);
}
void camSetSize(int n) {
  if (!camUartMux) return;
  xSemaphoreTake(camUartMux, portMAX_DELAY);
  Serial1.write((uint8_t)'S'); Serial1.write((uint8_t)n);
  xSemaphoreGive(camUartMux);
}
// Pide una trama a la ESP32-CAM: A5 5A tipo largo(2) datos suma16(2). Un solo enlace, protegido con mutex.
bool camFetch(char cmd, uint8_t* dst, size_t n, uint32_t timeoutMs) {
  if (!camUartMux) return false;
  xSemaphoreTake(camUartMux, portMAX_DELAY);
  bool ok = false;
  uart_flush_input(UART_NUM_1);
  Serial1.write((uint8_t)cmd);
  const uint32_t t0 = millis();
  uint8_t b, prev = 0; bool sync = false;
  while (millis() - t0 < timeoutMs) {
    if (!camRead(&b, 1, timeoutMs - (millis() - t0))) break;
    if (prev == 0xA5 && b == 0x5A) { sync = true; break; }
    prev = b;
  }
  if (!sync) camNoSync = camNoSync + 1;
  else {
    uint8_t h[3];
    if (!camRead(h, 3, 200) || h[0] != (uint8_t)cmd || (size_t)(h[1] | (h[2] << 8)) != n) camBadHdr = camBadHdr + 1;
    else if (!camRead(dst, n, 600)) camShort = camShort + 1;
    else {
      uint8_t t[2];
      if (camRead(t, 2, 200)) {
        uint32_t sum = 0;
        for (size_t i = 0; i < n; ++i) sum += dst[i];
        ok = ((sum & 255) == t[0]) && (((sum >> 8) & 255) == t[1]);
        if (!ok) camBadSum = camBadSum + 1;
      } else camShort = camShort + 1;
    }
  }
  if (ok) camGood = camGood + 1; else camBad = camBad + 1;
  xSemaphoreGive(camUartMux);
  return ok;
}
#endif

// Descarga exactamente 'n' bytes de 'url' en 'dst'. Sin JPEG: el PC envia datos
// ya listos (RGB565 para la pantalla, RGB 80x60 para la IA).
bool fetchBytes(const char* url, uint8_t* dst, size_t n, uint32_t timeoutMs, int slot = -1) {
  static WiFiClient keepClient[2];
  static HTTPClient keepHttp[2];
  const bool reuse = slot >= 0;
  WiFiClient localClient;
  HTTPClient localHttp;
  WiFiClient& client = reuse ? keepClient[slot] : localClient;
  HTTPClient& http = reuse ? keepHttp[slot] : localHttp;
  http.setReuse(reuse);
  http.setConnectTimeout(2500);
  http.setTimeout(timeoutMs);
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  lastHttpCode = code;
  if (code != HTTP_CODE_OK) {
    Serial.printf("HTTP %d en %s\n", code, url);
    http.end();
    if (reuse) client.stop();
    return false;
  }
  int length = http.getSize();
  if (length > 0 && (size_t)length != n) {
    Serial.printf("Tamano inesperado %d (esperado %u)\n", length, (unsigned)n);
    http.end();
    if (reuse) client.stop();
    return false;
  }
  WiFiClient* source = http.getStreamPtr();
  size_t got = 0;
  unsigned long deadline = millis() + timeoutMs;
  while (got < n && millis() < deadline) {
    size_t available = source->available();
    if (!available) {
      if (!source->connected()) break;
      delay(1);
      continue;
    }
    int r = source->readBytes(dst + got, min(available, n - got));
    if (r <= 0) break;
    got += r;
  }
  http.end();
  if (got != n) { Serial.printf("Descarga incompleta %u/%u\n", (unsigned)got, (unsigned)n); if (reuse) client.stop(); }
  return got == n;
}

void initLiveLut() {
  for (int v = 0; v < 256; ++v) {
    int r = (v >> 5) & 7, g = (v >> 2) & 7, b = v & 3;
    uint16_t c = (uint16_t)((((r << 2) | (r >> 1)) << 11) | (((g << 3) | g) << 5) | ((b << 3) | (b << 1) | (b >> 1)));
    uint16_t sw = (uint16_t)((c << 8) | (c >> 8));  // el panel recibe el byte alto primero
    liveLut[v] = (uint32_t)sw * 0x10001u;
  }
}

void drawLiveFrame(const uint8_t* src) {
  static uint16_t rowbuf[320];
  tft.startWrite();
  tft.setAddrWindow(0, 0, 320, 2 * LIVE_H);
  for (int r = 0; r < LIVE_H; ++r) {
    uint32_t* d = (uint32_t*)rowbuf;
#if PN_CAM_UART
    const uint16_t* s16 = (const uint16_t*)(src + (size_t)r * LIVE_W * 2);  // ya viene en el orden del panel
    for (int x = 0; x < LIVE_W; ++x) d[x] = (uint32_t)s16[x] * 0x10001u;
#else
    const uint8_t* s = src + r * LIVE_W;
    for (int x = 0; x < LIVE_W; ++x) d[x] = liveLut[s[x]];
#endif
    tft.writePixels(rowbuf, 320, true, true);
    tft.writePixels(rowbuf, 320, true, true);
  }
  tft.endWrite();
}

// Nucleo 0: dos tareas descargan fotogramas en paralelo (cada conexion TCP esta
// limitada por la ventana de la placa) mientras el nucleo 1 dibuja el ultimo.
void liveTask(void* arg) {
  const int slot = (int)(intptr_t)arg;
  for (;;) {
#if PN_CAM_UART
    if (slot == 1) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }  // un solo enlace serie
    if (slot == 0 && uiMode == UI_LIVE) {  // la camara arranca en tamano pequeno (zoom): se lo recordamos de vez en cuando
      static uint32_t lastSz = 0;
      if (millis() - lastSz > 3000) { lastSz = millis(); camSetSize(PN_CAM_SIZE); camSetRot(camRot); }
    }
#endif
    if (uiMode != UI_LIVE || livePause || !liveBuf[0]) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    int idx = -1;
    portENTER_CRITICAL(&liveMux);
    for (int i = 0; i < 3; ++i) if (i != liveReady && i != liveDrawing && !liveBusy[i]) { idx = i; liveBusy[i] = true; break; }
    portEXIT_CRITICAL(&liveMux);
    if (idx < 0) { vTaskDelay(1); continue; }
#if PN_CAM_UART
    bool ok = camFetch('L', liveBuf[idx], LIVE_BYTES, 700);
#else
    bool ok = fetchBytes(PC_LIVE_URL, liveBuf[idx], LIVE_BYTES, 3000, slot);
#endif
    portENTER_CRITICAL(&liveMux);
    liveBusy[idx] = false;
    if (ok) { liveReady = idx; liveSeq = liveSeq + 1; liveFail = 0; }
    portEXIT_CRITICAL(&liveMux);
    if (!ok) { liveFail = liveFail + 1; vTaskDelay(pdMS_TO_TICKS(40)); }
  }
}

void updateLive() {
  static bool failShown = false;
  static uint32_t windowStart = 0, windowFrames = 0;
  if (!liveBuf[0]) {
    showMessage("Sin memoria", "No hay PSRAM para el video");
    drawLiveOverlay();
    return;
  }
  if (liveFail >= 6 && !failShown) {
    failShown = true;
    showMessage("Sin imagen del PC", "Abre app.py en el PC, inicia la camara y comprueba la IP.");
    drawLiveOverlay();
    return;
  }
  if (liveSeq == liveDrawnSeq || liveReady < 0) return;
  failShown = false;
  int idx; uint32_t seq;
  portENTER_CRITICAL(&liveMux);
  idx = liveReady; seq = liveSeq; liveDrawing = idx;
  portEXIT_CRITICAL(&liveMux);
  drawLiveFrame(liveBuf[idx]);
  portENTER_CRITICAL(&liveMux);
  liveDrawing = -1;
  portEXIT_CRITICAL(&liveMux);
  liveDrawnSeq = seq;
  drawLiveMarks();
  ++windowFrames; ++liveFrames;
  if (millis() - windowStart >= 2000) { liveFps = windowFrames * 1000.0f / (millis() - windowStart); windowStart = millis(); windowFrames = 0; }
}

void doCapture() {
  livePause = true;
  showStage("Descargando imagen...");
#if PN_CAM_UART
  if (!camFetch('C', cameraChw, sizeof(cameraChw), 1500)) {
#else
  if (!fetchBytes(PC_CAP64_URL, cameraChw, sizeof(cameraChw), 5000)) {
#endif
    showMessage("Captura fallida", "El PC no envio la imagen. Reintenta.");
    delay(1500);
    livePause = false;
    return;
  }
  inferCamera();
  livePause = false;
}

void handleTouch() {
  static unsigned long holdStart = 0;
  static bool holdFired = false;
  int x, y;
  if (!readTouchPoint(x, y)) { holdStart = 0; holdFired = false; return; }
  // Mascota: contacto sobre el sprite. Primer toque = acariciar/evolucionar,
  // mantener 3 s = liberar.
  if (uiMode == UI_PET && x >= 100 && x <= 220 && y >= 56 && y < 180) {
    if (!holdStart) {
      holdStart = millis();
      lastTouchMs = millis();
      if (pet.sleeping) { setNote("Shh... esta durmiendo"); drawPetStats(); }
      else if (petCanEvolve()) { confirmKind = 0; drawConfirm(); holdStart = 0; }
      else { bump(pet.fun, 2); setNote("Le gusta!"); petDirty = true; petPetAnim(); drawPetStats(); }
    } else if (!holdFired && millis() - holdStart >= 3000) {
      holdFired = true;
      confirmKind = 1;
      drawConfirm();
    }
    return;
  }
  holdStart = 0;
  if (millis() - lastTouchMs < 350) return;
  lastTouchMs = millis();
  if (uiMode == UI_HOME) {
    if (x >= 30 && x <= 290 && y >= 108 && y <= 140) {
      resumePcLive();
      liveFail = 0; liveReady = -1; liveDrawnSeq = liveSeq;
      drawLiveOverlay();
      lastPoll = millis();
    } else if (x >= 30 && x <= 290 && y >= 141 && y <= 172) {
      browsing = true;
      viewId = haveResult ? resultIds[0] : 0;
      dexPage = 0;
      drawEntry();
    } else if (x >= 30 && x <= 290 && y >= 205 && y <= 238) {
      drawOptions();
    } else if (x >= 30 && x <= 290 && y >= 173 && y <= 204) {
      if (petExists) drawPet();
      else {
        showMessage("Sin mascota", "Abre la Pokedex y toca el sprite de un Pokemon para adoptarlo.");
        delay(2500);
        drawHome();
      }
    }
  } else if (uiMode == UI_OPTIONS) {
    if (y >= 190) drawHome();
    else if (y >= 114 && y < 174) {
      camRot = (camRot + 1) & 3;
      { Preferences op; op.begin("pnopt", false); op.putUChar("rot", camRot); op.end(); }
#if PN_CAM_UART
      camSetRot(camRot);
#endif
      drawOptions();
      int tx, ty; unsigned long t0 = millis();
      while (readTouchPoint(tx, ty) && millis() - t0 < 1500) delay(20);
      lastTouchMs = millis();
    }
    else if (y >= 48 && y <= 110) {
      setFlipped(!flipped);
      drawOptions();
      int tx, ty; unsigned long t0 = millis();
      while (readTouchPoint(tx, ty) && millis() - t0 < 1500) delay(20);  // esperar a que levante el dedo
      lastTouchMs = millis();
    }
  } else if (uiMode == UI_PET) {
    if (y < 26 && x >= 280) drawHome();
    else if (y >= 190) {
      for (int i = 0; i < 4; ++i) if (abs(x - BTN_X[i]) <= 33) { petAction(i); break; }
    }
  } else if (uiMode == UI_GAME) {
    if (y >= 40) gameTap();
  } else if (uiMode == UI_CONFIRM) {
    if (y >= 166 && y <= 214) {
      if (x >= 30 && x <= 150) doConfirm(true);
      else if (x >= 170 && x <= 290) doConfirm(false);
    }
  } else if (uiMode == UI_LIVE && y >= 200) {
    if (x <= 198) {
      doCapture();
      lastPoll = millis();
    } else {
      drawHome();
    }
  } else if (uiMode == UI_RESULT) {
    if (y < 30 && x >= 258) {
      drawHome();
    } else if (y < 30) {  // tocar el titulo salta al inicio de la siguiente generacion
      static const uint16_t genStart[5] = {0, 151, 251, 386, 493};
      int g = 0; while (g < 4 && viewId >= genStart[g + 1]) ++g;
      viewId = genStart[(g + 1) % 4]; browsing = true; dexPage = 0; drawEntry();
    } else if (y >= 34 && y < 150 && x < 124) {
      if (millis() < adoptArmedUntil) {
        adoptArmedUntil = 0;
        petAdopt(viewId);
      } else {
        adoptArmedUntil = millis() + 3000;
        tft.fillRoundRect(10, 122, 108, 20, 6, SS_RED);
        tft.drawRoundRect(10, 122, 108, 20, 6, SS_WHITE);
        tft.setTextColor(SS_WHITE); printCentered("TOCA DE NUEVO", 64, 129, 1);
      }
    } else if (y >= 200) {
      if (x < 36) { viewId = (viewId + POKE_COUNT - 1) % POKE_COUNT; browsing = true; drawEntry(); }
      else if (x >= 284) { viewId = (viewId + 1) % POKE_COUNT; browsing = true; drawEntry(); }
      else {
        int tab = constrain((x - 36) / 83, 0, 2);
        if (tab != dexPage) { dexPage = tab; drawEntry(); }
      }
    }
  }
}

bool fetchFrame(WiFiClient& client, HTTPClient& http) {
  http.setConnectTimeout(2500);
  http.setTimeout(5000);
  if (!http.begin(client, PC_SNAPSHOT_URL)) return false;
  lastHttpCode = http.GET();
  if (lastHttpCode != HTTP_CODE_OK) {
    http.end();
    return false;
  }
  client = http.getStream();
  return true;
}

void handleRoot() {
  String html = "<!doctype html><meta charset='utf-8'><title>PokéNet ESP32</title>";
  html += "<h2>PokéNet · ESP32-S3</h2>";
  html += "<p>Wi-Fi: conectado · AP ESP32: 192.168.4.1</p>";
  html += "<p>PC: " + String(PC_SNAPSHOT_URL) + "</p>";
  html += "<p>Último fotograma: " + String(lastFrameBytes) + " bytes</p>";
  html += "<p><a href='/snapshot.jpg'>Fotograma</a> · <a href='/stream.mjpg'>Vídeo</a></p>";
  server.send(200, "text/html; charset=utf-8", html);
}

void handleStatus() {
  String json = "{\"wifi\":\"connected\",\"ip\":\"" + WiFi.localIP().toString();
  json += "\",\"pc_http\":" + String(lastHttpCode);
  json += ",\"last_frame_bytes\":" + String(lastFrameBytes);
  json += ",\"unknown_pct\":" + String(unknownPct, 1) + ",\"inference_ms\":" + String(inferenceMs) + ",\"live_fps\":" + String(liveFps, 1) + ",\"heap\":" + String(ESP.getFreeHeap())
#if PN_CAM_UART
         + ",\"cam_good\":" + String(camGood) + ",\"cam_bad\":" + String(camBad) + ",\"cam_rx_bytes\":" + String(camRxBytes) + ",\"cam_nosync\":" + String(camNoSync) + ",\"cam_badhdr\":" + String(camBadHdr) + ",\"cam_short\":" + String(camShort) + ",\"cam_badsum\":" + String(camBadSum)
#endif
         + "}";
  server.send(200, "application/json", json);
}

void handleBench() {  // mide por separado descarga y dibujado del video
  if (!liveBuf[0]) { server.send(500, "text/plain", "sin PSRAM"); return; }
  livePause = true; delay(250);
  if (server.hasArg("hz")) tft.setSPISpeed((uint32_t)server.arg("hz").toInt());
  const int n = 20; int ok = 0; uint32_t tf = 0, td = 0;
  for (int i = 0; i < n; ++i) {
    uint32_t t0 = micros();
    bool r = fetchBytes(PC_LIVE_URL, liveBuf[0], LIVE_BYTES, 3000, 0);
    uint32_t t1 = micros();
    if (!r) continue;
    ++ok; tf += t1 - t0;
    drawLiveFrame(liveBuf[0]);
    td += micros() - t1;
  }
  float sceneMs = 0, spriteMs = 0;
  if (petExists) {  // coste de la escena de la mascota
    uint32_t s0 = micros(); drawPet(); sceneMs = (micros() - s0) / 1000.0f;
    s0 = micros(); for (int i = 0; i < 10; ++i) drawPetSprite(); spriteMs = (micros() - s0) / 10000.0f;
  }
  drawHome();
  livePause = false;
  char b[200];
  snprintf(b, sizeof(b), "{\"ok\":%d,\"fetch_ms\":%.1f,\"draw_ms\":%.1f,\"pet_scene_ms\":%.1f,\"pet_frame_ms\":%.1f}", ok, ok ? tf / 1000.0f / ok : 0.0f, ok ? td / 1000.0f / ok : 0.0f, sceneMs, spriteMs);
  server.send(200, "application/json", b);
}

void handleDebugLive() {  // equivale a pulsar ESCANEAR (para medir FPS sin tocar la pantalla)
  resumePcLive();
  liveFail = 0; liveReady = -1; liveDrawnSeq = liveSeq;
  drawLiveOverlay();
  server.send(200, "text/plain", "live");
}

void handleDebugCapture() {
  // Diagnostic equivalent of pressing CAPTURAR, useful when testing the
  // touchscreen separately from the camera/inference pipeline.
  uiMode = UI_LIVE;
  doCapture();
  char b[160];
  if (haveResult) snprintf(b, sizeof(b), "captura OK id=%d %.1f%% | id=%d %.1f%% | id=%d %.1f%% | desconocido=%.1f%% | %lu ms",
                           resultIds[0] + 1, resultPct[0], resultIds[1] + 1, resultPct[1], resultIds[2] + 1, resultPct[2], unknownPct, (unsigned long)inferenceMs);
  else snprintf(b, sizeof(b), "captura sin resultado | desconocido=%.1f%% | %lu ms", unknownPct, (unsigned long)inferenceMs);
  server.send(200, "text/plain", b);
}

void handleSnapshot() {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(2500);
  http.setTimeout(5000);
  if (!http.begin(client, PC_SNAPSHOT_URL)) {
    server.send(502, "text/plain", "No se pudo abrir el servidor del PC");
    return;
  }
  lastHttpCode = http.GET();
  if (lastHttpCode != HTTP_CODE_OK) {
    http.end();
    server.send(502, "text/plain", "El PC no devolvio un fotograma");
    return;
  }
  int length = http.getSize();
  WiFiClient* source = http.getStreamPtr();
  server.setContentLength(length > 0 ? length : CONTENT_LENGTH_UNKNOWN);
  server.send(200, "image/jpeg", "");
  uint8_t buffer[2048];
  size_t total = 0;
  unsigned long deadline = millis() + 6000;
  while (http.connected() && (length > 0 || millis() < deadline)) {
    size_t available = source->available();
    if (!available) { delay(1); continue; }
    int readNow = source->readBytes(buffer, min(available, sizeof(buffer)));
    if (readNow <= 0) break;
    server.client().write(buffer, readNow);
    total += readNow;
    if (length > 0) length -= readNow;
  }
  lastFrameBytes = total;
  http.end();
}

void handleStream() {
  WiFiClient viewer = server.client();
  viewer.print("HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
  while (viewer.connected()) {
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(2500);
    http.setTimeout(5000);
    if (http.begin(client, PC_SNAPSHOT_URL)) {
      lastHttpCode = http.GET();
      if (lastHttpCode == HTTP_CODE_OK) {
        int length = http.getSize();
        WiFiClient* source = http.getStreamPtr();
        viewer.print("--frame\r\nContent-Type: image/jpeg\r\n");
        if (length > 0) viewer.printf("Content-Length: %d\r\n\r\n", length);
        else viewer.print("\r\n");
        uint8_t buffer[2048];
        size_t total = 0;
        unsigned long deadline = millis() + 5000;
        while (http.connected() && (length > 0 || millis() < deadline)) {
          size_t available = source->available();
          if (!available) { delay(1); continue; }
          int readNow = source->readBytes(buffer, min(available, sizeof(buffer)));
          if (readNow <= 0) break;
          viewer.write(buffer, readNow);
          total += readNow;
          if (length > 0) length -= readNow;
        }
        viewer.print("\r\n");
        lastFrameBytes = total;
      }
      http.end();
    }
    delay(80);
  }
}

void setup() {
  Serial.begin(115200);
  delay(50);
  pinMode(LCD_BL, OUTPUT);
  digitalWrite(LCD_BL, HIGH);
  SPI.begin(12, 13, 11, LCD_CS);
  tft.begin(PN_SPI_HZ);
  // En este panel concreto la polaridad normal requiere invertir el modo
  // interno del ILI9341 (el nombre de la API es contraintuitivo).
  tft.invertDisplay(true);
  { Preferences op; op.begin("pnopt", true); flipped = op.getBool("flip", PN_FLIP); camRot = op.getUChar("rot", 1) & 3; op.end(); }
  tft.setRotation(flipped ? 3 : 1);
  pinMode(TOUCH_RST, OUTPUT);
  digitalWrite(TOUCH_RST, HIGH);
  Wire.begin(TOUCH_SDA, TOUCH_SCL, 400000);
  Wire.beginTransmission(TOUCH_ADDR);
  touchPresent = (Wire.endTransmission() == 0);
  Serial.printf("FT6336_TOUCH=%s\n", touchPresent ? "OK" : "NO_DETECTADO");
  showMessage("PokeNet", "Iniciando Wi-Fi...");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // sin ahorro de energia del modem: menos latencia
  {
    Preferences wp; wp.begin("pnwifi", true);
    String ns = wp.getString("ssid", ""), np = wp.getString("pass", ""), nz = wp.getString("tz", "");
    wp.end();
    wifiSsid = ns.length() ? ns : String(WIFI_SSID);
    wifiPass = ns.length() ? np : String(WIFI_PASSWORD);
    if (nz.length()) wifiTz = nz;
  }
  if (wifiSsid.length()) WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  Serial.print("Conectando a Wi-Fi");
  unsigned long started = millis();
  while (wifiSsid.length() && WiFi.status() != WL_CONNECTED && millis() - started < 10000) {
    delay(100);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("ERROR_WIFI: usando AP local");
    showMessage("Sin WiFi: PokeNet-ESP32", "192.168.4.1/wifi");
    WiFi.mode(WIFI_AP_STA);
  }
  WiFi.softAP("PokeNet-ESP32", "PokeNet123");
  Serial.print("ESP32_IP=");
  Serial.println(WiFi.status() == WL_CONNECTED ? WiFi.localIP() : WiFi.softAPIP());
  configTime(0, 0, "pool.ntp.org", "time.google.com");  // hora real para la mascota
  setenv("TZ", wifiTz.c_str(), 1); tzset();  // por defecto Europa central; se cambia en /wifi o con /pet/tz?v=...
  server.on("/wifi", HTTP_GET, []() {
    String h = "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'><title>PokeNet Wi-Fi</title>"
               "<h2>PokeNet: configurar Wi-Fi</h2><p>Estado: " + String(WiFi.status() == WL_CONNECTED ? "conectado a " + WiFi.SSID() : String("sin conexi&oacute;n")) +
               "</p><form method=post action=/wifi/save>Red (SSID)<br><input name=ssid maxlength=32><br>Clave<br><input name=pass type=password maxlength=63><br>"
               "Zona horaria (POSIX TZ)<br><input name=tz value='" + wifiTz + "' size=34><br><small>Ej.: CET-1CEST,M3.5.0,M10.5.0/3 (Madrid/Par&iacute;s), GMT0BST,M3.5.0/1,M10.5.0 (Londres), EST5EDT,M3.2.0,M11.1.0 (Nueva York)</small><br><br>"
               "<button>Guardar y reiniciar</button></form>";
    server.send(200, "text/html; charset=utf-8", h);
  });
  server.on("/wifi/save", HTTP_POST, []() {
    Preferences wp; wp.begin("pnwifi", false);
    if (server.arg("ssid").length()) { wp.putString("ssid", server.arg("ssid")); wp.putString("pass", server.arg("pass")); }
    if (server.arg("tz").length()) wp.putString("tz", server.arg("tz"));
    wp.end();
    server.send(200, "text/html; charset=utf-8", "<meta charset=utf-8><p>Guardado. Reiniciando...</p>");
    delay(800); ESP.restart();
  });
  server.on("/debug/sleep", []() {
    String v = server.arg("s"); if (v.length()) sleepTimeoutMs = v.toInt() * 1000UL;
    if (server.arg("now") == "1") lastActivity = millis() - sleepTimeoutMs - 1;
    server.send(200, "text/plain", String("timeout_s=") + (sleepTimeoutMs / 1000) + " sleeping=" + (sleeping ? 1 : 0));
  });
  server.on("/debug/flip", []() {  // ?v=0|1 cambia la orientacion (como el interruptor de OPCIONES)
    if (server.arg("v").length()) { setFlipped(server.arg("v") == "1"); if (uiMode == UI_OPTIONS) drawOptions(); else drawHome(); }
    server.send(200, "text/plain", String("flipped=") + (flipped ? 1 : 0));
  });
  server.on("/debug/dex", []() {  // ?id=N (1..493): comprueba los datos de la Pokedex sin mirar la pantalla
    int i = server.arg("id").toInt() - 1;
    if (i < 0 || i >= POKE_COUNT) { server.send(400, "text/plain", "id fuera de rango"); return; }
    String j = String("{\"name\":\"") + (const char*)POKE_UI_NAMES[i] + "\",\"type1\":" + pgm_read_byte(&POKE_TYPE1[i]) + ",\"type2\":" + pgm_read_byte(&POKE_TYPE2[i]) +
               ",\"evolves_to\":" + pgm_read_word(&POKE_UI_EVOLVES_TO[i]) + ",\"evolve_level\":" + pgm_read_byte(&POKE_UI_EVOLVE_LEVEL[i]) +
               ",\"desc\":\"" + (const char*)POKE_UI_DESC[i] + "\",\"moves\":[";
    for (int m = 0; m < 8; ++m) { const char* mv = (const char*)POKE_UI_MOVES[i][m]; if (!mv[0]) break; j += String(m ? "," : "") + "\"" + mv + " " + pgm_read_byte(&POKE_UI_MOVE_LEVELS[i][m]) + "\""; }
    server.send(200, "application/json", j + "]}");
  });
  server.on("/pet/tz", []() { String v = server.arg("v"); if (v.length()) { setenv("TZ", v.c_str(), 1); tzset(); } server.send(200, "text/plain", "ok"); });
  server.on("/pet/stats", []() {
    char b[200];
    snprintf(b, sizeof(b), "{\"exists\":%d,\"species\":%d,\"level\":%d,\"food\":%d,\"fun\":%d,\"energy\":%d,\"hyg\":%d,\"poops\":%d,\"slips\":%d,\"time\":%d,\"dex\":%d}",
             petExists, petSp() + 1, petLevel(), pet.food, pet.fun, pet.energy, pet.hyg, pet.poops, pet.slips, timeValid(), dexCount());
    server.send(200, "application/json", b);
  });
  server.on("/pet/lvl", []() {
    int n = server.arg("n").toInt();
    if (petExists && n >= 1 && n <= 100) { pet.ageMin = (uint32_t)(n - 1) * 60; petSave(); }
    server.send(200, "text/plain", "ok");
  });
  server.on("/pet/wipe", []() {
    memset(&pet, 0, sizeof(pet)); memset(dexBits, 0, sizeof(dexBits)); petExists = false; petSave();
    server.send(200, "text/plain", "ok");
  });
  server.on("/", handleRoot);
  server.on("/status", handleStatus);
  server.on("/debug/capture", handleDebugCapture);
  server.on("/debug/bench", handleBench);
  server.on("/debug/live", handleDebugLive);
#if PN_CAM_UART
  server.on("/debug/frame", []() {  // vuelca un fotograma RGB565 160x101; ?size=N cambia antes la resolucion de la camara
    if (server.hasArg("size")) {
      xSemaphoreTake(camUartMux, portMAX_DELAY);
      Serial1.write((uint8_t)'S'); Serial1.write((uint8_t)server.arg("size").toInt());
      xSemaphoreGive(camUartMux);
      delay(1800);
    }
    bool ok = false;
    for (int i = 0; i < 3 && !ok; ++i) ok = camFetch('L', liveBuf[0], LIVE_BYTES, 1500);
    if (!ok) { server.send(500, "text/plain", "sin imagen"); return; }
    server.setContentLength(LIVE_BYTES);
    server.send(200, "application/octet-stream", "");
    server.sendContent((const char*)liveBuf[0], LIVE_BYTES);
  });
  server.on("/debug/cfg", []() {  // ?k=a&v=-1 : ajuste del sensor (a=ae_level b=brillo c=contraste s=saturacion g=techo de ganancia)
    if (!server.hasArg("k") || !server.hasArg("v")) { server.send(400, "text/plain", "k y v"); return; }
    xSemaphoreTake(camUartMux, portMAX_DELAY);
    Serial1.write((uint8_t)'K'); Serial1.write((uint8_t)server.arg("k")[0]); Serial1.write((uint8_t)(server.arg("v").toInt() + 100));
    xSemaphoreGive(camUartMux);
    server.send(200, "text/plain", "ok");
  });
  server.on("/debug/rot", []() {  // ?v=0..3 giro de la camara (se guarda)
    if (server.hasArg("v")) { camRot = server.arg("v").toInt() & 3; Preferences op; op.begin("pnopt", false); op.putUChar("rot", camRot); op.end();
#if PN_CAM_UART
      camSetRot(camRot);
#endif
    }
    server.send(200, "text/plain", String("rot=") + camRot);
  });
  server.on("/debug/cmd", []() {  // ?c=X&v=10 (XCLK MHz)  ?c=N&v=2 (fb_count)  : ordenes de un byte con parametro
    if (!server.hasArg("c") || !server.hasArg("v")) { server.send(400, "text/plain", "c y v"); return; }
    xSemaphoreTake(camUartMux, portMAX_DELAY);
    Serial1.write((uint8_t)server.arg("c")[0]); Serial1.write((uint8_t)server.arg("v").toInt());
    xSemaphoreGive(camUartMux);
    server.send(200, "text/plain", "ok");
  });
  server.on("/debug/cam", []() {  // prueba del cable: pide 'P' (ping) y 'L', devuelve bytes recibidos
    uint32_t rx0 = camRxBytes;
    uint8_t dummy[1];
    bool ping = camFetch('P', dummy, 0, 800);
    uint32_t rxPing = camRxBytes - rx0;
    bool live = camFetch('L', liveBuf[0], LIVE_BYTES, 1500);
    server.send(200, "application/json", String("{\"ping\":") + (ping ? "true" : "false") + ",\"ping_rx\":" + rxPing +
      ",\"live\":" + (live ? "true" : "false") + ",\"total_rx\":" + camRxBytes + "}");
  });
#endif
  server.on("/snapshot.jpg", handleSnapshot);
  server.on("/stream.mjpg", handleStream);
  server.begin();
  liveBuf[0] = (uint8_t*)ps_malloc(LIVE_BYTES);
  liveBuf[1] = (uint8_t*)ps_malloc(LIVE_BYTES);
  liveBuf[2] = (uint8_t*)ps_malloc(LIVE_BYTES);
  if (!liveBuf[0] || !liveBuf[1] || !liveBuf[2]) { liveBuf[0] = nullptr; Serial.println("ERROR: sin PSRAM para el video"); }
  initLiveLut();
  setupInferWorker();
#if PN_CAM_UART
  Serial1.setRxBufferSize(16384);
  Serial1.begin(CAM_BAUD, SERIAL_8N1, CAM_RX, CAM_TX);
  uart_set_rx_full_threshold(UART_NUM_1, 40);  // aviso temprano: el FIFO fisico es de 128 B y a 3 Mbaud se llena en 0,4 ms
  camUartMux = xSemaphoreCreateMutex();
  camSetSize(PN_CAM_SIZE); camSetRot(camRot);
#endif
  xTaskCreatePinnedToCore(liveTask, "live0", 8192, (void*)0, 1, nullptr, 0);
  xTaskCreatePinnedToCore(liveTask, "live1", 8192, (void*)1, 1, nullptr, 0);
  // activaciones en RAM interna (mucho mas rapida que PSRAM); si no hay hueco, PSRAM
  inferA = (uint8_t*)heap_caps_malloc(PV2_MAXACT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!inferA) inferA = (uint8_t*)ps_malloc(PV2_MAXACT);
  inferB = (uint8_t*)heap_caps_malloc(PV2_MAXACT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!inferB) inferB = (uint8_t*)ps_malloc(PV2_MAXACT);
  petLoad();
  lastPetTick = millis();
  drawHome();
  Serial.println("POKENET_READY");
}

void sleepEnter() {
  if (sleeping) return;
  if (uiMode == UI_LIVE || uiMode == UI_GAME || uiMode == UI_CONFIRM || uiMode == UI_OPTIONS) drawHome();
  if (petDirty) petSave();
  sleeping = true;
  analogWrite(LCD_BL, 0);
  setCpuFrequencyMhz(80);  // el bus APB sigue a 80 MHz: SPI y UART no cambian
  Serial.println("SUSPENSION");
}

void sleepWake() {
  sleeping = false;
  setCpuFrequencyMhz(240);
  analogWrite(LCD_BL, (uiMode == UI_PET && petExists && pet.sleeping) ? 25 : 255);
  unsigned long t = millis(); int x, y;
  while (readTouchPoint(x, y) && millis() - t < 1500) delay(20);  // espera a que levante el dedo
  lastActivity = millis();
  lastTouchMs = millis();
  Serial.println("DESPIERTO");
}

void loop() {
  server.handleClient();
  if (sleeping) {
    int x, y;
    if (readTouchPoint(x, y)) sleepWake();
    else {
      static unsigned long lastSleepPet = 0;
      if (millis() - lastSleepPet > 2000) { lastSleepPet = millis(); petLoop(); }  // la mascota sigue viva
      delay(30);
    }
    return;
  }
  if (millis() - lastActivity > sleepTimeoutMs) { sleepEnter(); return; }
  handleTouch();
  petLoop();
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastRetry = 0;
    if (millis() - lastRetry > 15000) { lastRetry = millis(); WiFi.reconnect(); }
    delay(10);
    return;
  }
  if (uiMode == UI_LIVE && millis() - lastPoll > 0) {
    updateLive();
    lastPoll = millis();
  }
}
