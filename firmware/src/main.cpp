// =====================================================================
//  Mando musical por voz para M5Stack FIRE + moOde Audio
//
//  Botón A (izquierda), mantener pulsado: hablar ("pon la de Frozen")
//  Botón B (centro):                      pausa / seguir
//  Botón C (derecha):                     siguiente canción
//
//  El FIRE envía la voz al servidor de la Raspberry Pi mientras se habla
//  (por trozos, sin guardarla entera: no necesita PSRAM), y el servidor
//  la entiende, busca la canción y la pone en moOde.
// =====================================================================
#include <M5Unified.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Adafruit_NeoPixel.h>

#if __has_include("config.h")
#include "config.h"
#else
#error "Falta include/config.h: copia include/config.example.h como include/config.h y rellena tus datos"
#endif

// ---------------------------------------------------------------- audio
static constexpr uint32_t SAMPLE_RATE = 16000;
static constexpr size_t CHUNK = 800;  // 50 ms por trozo
static constexpr size_t MAX_SAMPLES = SAMPLE_RATE * MAX_RECORD_SECONDS;
// Tres trozos en rotación: se envía uno mientras el micro llena los otros dos.
static int16_t micBuf[3][CHUNK];

// ----------------------------------------------------------------- LEDs
static constexpr int LED_PIN = 15;
static constexpr int LED_COUNT = 10;
Adafruit_NeoPixel leds(LED_COUNT, LED_PIN, NEO_GRB + NEO_KHZ800);

// --------------------------------------------------------------- estado
enum class Mood { Idle, Listening, Thinking, Happy, Sad, Sleep };
static String nowPlaying = "";
static String playState = "stop";  // play | pause | stop
static uint32_t lastStatusPoll = 0;
static uint32_t lastActivity = 0;

// =====================================================================
//  Pantalla: una carita sencilla + texto
// =====================================================================
static uint16_t moodColor(Mood m) {
  switch (m) {
    case Mood::Listening: return TFT_RED;
    case Mood::Thinking:  return TFT_ORANGE;
    case Mood::Happy:     return TFT_DARKGREEN;
    case Mood::Sad:       return TFT_PURPLE;
    case Mood::Sleep:     return TFT_BLACK;
    default:              return TFT_NAVY;
  }
}

static void setLeds(uint32_t color) {
  for (int i = 0; i < LED_COUNT; i++) leds.setPixelColor(i, color);
  leds.show();
}

static void drawFace(Mood m, const String& line1, const String& line2 = "") {
  auto& d = M5.Display;
  const uint16_t bg = moodColor(m);
  d.startWrite();
  d.fillScreen(bg);

  // Ojos
  const int ey = 75, ex1 = 105, ex2 = 215;
  switch (m) {
    case Mood::Sleep:
    case Mood::Thinking:  // ojos cerrados / pensando
      d.fillRoundRect(ex1 - 25, ey - 4, 50, 8, 4, TFT_WHITE);
      d.fillRoundRect(ex2 - 25, ey - 4, 50, 8, 4, TFT_WHITE);
      break;
    case Mood::Listening:  // ojos muy abiertos
      d.fillCircle(ex1, ey, 30, TFT_WHITE);
      d.fillCircle(ex2, ey, 30, TFT_WHITE);
      d.fillCircle(ex1, ey, 14, TFT_BLACK);
      d.fillCircle(ex2, ey, 14, TFT_BLACK);
      break;
    default:
      d.fillCircle(ex1, ey, 24, TFT_WHITE);
      d.fillCircle(ex2, ey, 24, TFT_WHITE);
      d.fillCircle(ex1 + 4, ey + 2, 10, TFT_BLACK);
      d.fillCircle(ex2 + 4, ey + 2, 10, TFT_BLACK);
  }

  // Boca
  const int mx = 160, my = 135;
  switch (m) {
    case Mood::Happy:
      d.fillArc(mx, my - 10, 40, 32, 20, 160, TFT_WHITE);
      break;
    case Mood::Sad:
      d.fillArc(mx, my + 25, 35, 28, 200, 340, TFT_WHITE);
      break;
    case Mood::Listening:
      d.fillEllipse(mx, my, 16, 20, TFT_WHITE);
      break;
    case Mood::Thinking:
      d.fillCircle(mx - 20, my, 5, TFT_WHITE);
      d.fillCircle(mx, my, 5, TFT_WHITE);
      d.fillCircle(mx + 20, my, 5, TFT_WHITE);
      break;
    default:
      d.fillRoundRect(mx - 25, my - 3, 50, 6, 3, TFT_WHITE);
  }

  // Texto
  d.setTextColor(TFT_WHITE, bg);
  d.setTextDatum(middle_center);
  d.setFont(&fonts::FreeSansBold12pt7b);
  d.drawString(line1.substring(0, 24), 160, 180);
  if (line2.length()) {
    d.setFont(&fonts::FreeSans9pt7b);
    d.drawString(line2.substring(0, 34), 160, 205);
  }

  // Etiquetas de los botones
  d.setFont(&fonts::Font2);
  d.setTextColor(TFT_LIGHTGREY, bg);
  d.drawString("Hablar", 65, 230);
  d.drawString("Pausa", 160, 230);
  d.drawString("Siguiente", 255, 230);
  d.endWrite();
}

static void showIdle() {
  if (playState == "play" && nowPlaying.length()) {
    drawFace(Mood::Happy, "Sonando:", nowPlaying);
    setLeds(leds.Color(0, 25, 0));
  } else if (playState == "pause") {
    drawFace(Mood::Idle, "En pausa", nowPlaying);
    setLeds(leds.Color(0, 0, 15));
  } else {
    drawFace(Mood::Idle, "Pideme una cancion!", "Manten pulsado el boton A");
    setLeds(leds.Color(0, 0, 15));
  }
}

// =====================================================================
//  Sonidos cortos (el altavoz debe estar activo)
// =====================================================================
static void beepStart() { M5.Speaker.tone(1200, 80); delay(90); }
static void beepEnd()   { M5.Speaker.tone(800, 80);  delay(90); }
static void beepError() { M5.Speaker.tone(300, 300); delay(310); }

// =====================================================================
//  Wi-Fi
// =====================================================================
static bool ensureWifi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  drawFace(Mood::Thinking, "Conectando Wi-Fi...", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  return WiFi.status() == WL_CONNECTED;
}

// =====================================================================
//  Voz: se graba y se envía a la vez (HTTP "chunked", PCM 16 bits mono)
// =====================================================================
// SERVER_URL = "http://IP:PUERTO" -> IP y puerto
static bool serverHostPort(String& host, uint16_t& port) {
  String url = SERVER_URL;
  if (!url.startsWith("http://")) return false;
  url = url.substring(7);
  const int slash = url.indexOf('/');
  if (slash >= 0) url = url.substring(0, slash);
  const int colon = url.indexOf(':');
  host = colon >= 0 ? url.substring(0, colon) : url;
  port = colon >= 0 ? (uint16_t)url.substring(colon + 1).toInt() : 80;
  return host.length() && port;
}

static bool sendChunk(WiFiClient& c, const void* data, size_t len) {
  char head[12];
  const int h = snprintf(head, sizeof(head), "%X\r\n", (unsigned)len);
  return c.write((const uint8_t*)head, h) == (size_t)h &&
         c.write((const uint8_t*)data, len) == len &&
         c.write((const uint8_t*)"\r\n", 2) == 2;
}

// Abre la conexión, graba mientras el botón A siga pulsado y envía cada trozo
// en cuanto está lleno. Deja la respuesta pendiente de leer en `c`.
// Devuelve false si no llega al servidor; en `samples`, lo grabado.
static bool streamVoice(WiFiClient& c, size_t& samples) {
  samples = 0;
  String host;
  uint16_t port = 0;
  if (!ensureWifi()) return false;
  if (!serverHostPort(host, port)) {
    Serial.println("SERVER_URL debe ser http://IP:PUERTO");
    return false;
  }
  c.setNoDelay(true);
  if (!c.connect(host.c_str(), port, 4000)) {
    Serial.printf("HTTP /voz -> no conecta con %s:%u\n", host.c_str(), port);
    return false;
  }
  c.printf("POST /voz HTTP/1.1\r\nHost: %s:%u\r\n"
           "Content-Type: audio/L16; rate=%u; channels=1\r\n"
           "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n",
           host.c_str(), port, (unsigned)SAMPLE_RATE);

  M5.Speaker.end();  // altavoz y micrófono comparten el mismo periférico (I2S0)
  M5.Mic.begin();
  // El micro admite dos trozos en cola y record() espera a que quede un hueco:
  // cuando acepta el siguiente, el más antiguo ya está lleno y se puede enviar.
  M5.Mic.record(micBuf[0], CHUNK, SAMPLE_RATE);
  M5.Mic.record(micBuf[1], CHUNK, SAMPLE_RATE);
  size_t queued = 2 * CHUNK, k = 0;
  bool sent = true;
  while (sent && M5.BtnA.isPressed() && queued + CHUNK <= MAX_SAMPLES) {
    M5.Mic.record(micBuf[(k + 2) % 3], CHUNK, SAMPLE_RATE);
    queued += CHUNK;
    sent = sendChunk(c, micBuf[k], sizeof(micBuf[k]));
    samples += CHUNK;
    k = (k + 1) % 3;
    M5.update();
  }
  while (M5.Mic.isRecording()) delay(1);
  M5.Mic.end();
  M5.Speaker.begin();

  // Los dos últimos trozos, ya llenos, y el final del envío
  for (int i = 0; i < 2 && sent; i++, k = (k + 1) % 3) {
    sent = sendChunk(c, micBuf[k], sizeof(micBuf[k]));
    samples += CHUNK;
  }
  if (sent) sent = c.write((const uint8_t*)"0\r\n\r\n", 5) == 5;
  if (!sent) {
    Serial.println("HTTP /voz -> envio cortado");
    c.stop();
  }
  return sent;
}

// Lee la respuesta HTTP de `c` (el servidor cierra al terminar) y su JSON
static bool readJsonResponse(WiFiClient& c, JsonDocument& out, uint32_t timeoutMs) {
  String resp;
  const uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    while (c.available()) resp += (char)c.read();
    if (!c.connected() && !c.available()) break;
    delay(5);
  }
  const int code = resp.startsWith("HTTP/1.") ? resp.substring(9, 12).toInt() : 0;
  const int body = resp.indexOf("\r\n\r\n");
  if (code <= 0 || body < 0) {
    Serial.printf("HTTP /voz -> sin respuesta completa (%u bytes)\n", resp.length());
    return false;
  }
  if (deserializeJson(out, resp.substring(body + 4))) {
    Serial.printf("HTTP /voz -> %d, respuesta no es JSON\n", code);
    return false;
  }
  return true;
}

// =====================================================================
//  Comunicación con el servidor de la Raspberry Pi
// =====================================================================
static bool postToServer(const String& path, uint8_t* body, size_t len,
                         const char* contentType, JsonDocument& out, uint32_t timeoutMs) {
  if (!ensureWifi()) return false;
  HTTPClient http;
  http.setTimeout(timeoutMs);
  http.setConnectTimeout(4000);
  if (!http.begin(String(SERVER_URL) + path)) return false;
  int code;
  if (body) {
    http.addHeader("Content-Type", contentType);
    code = http.POST(body, len);
  } else {
    code = path.startsWith("/estado") ? http.GET() : http.POST("");
  }
  bool ok = false;
  if (code > 0) {
    String payload = http.getString();
    ok = !deserializeJson(out, payload);
  } else {
    Serial.printf("HTTP %s -> %s\n", path.c_str(), http.errorToString(code).c_str());
  }
  http.end();
  return ok;
}

static void applyStatus(JsonDocument& doc) {
  if (doc["estado"].is<const char*>()) playState = doc["estado"].as<String>();
  if (doc["titulo"].is<const char*>()) nowPlaying = doc["titulo"].as<String>();
}

static void handleVoice() {
  lastActivity = millis();
  beepStart();
  drawFace(Mood::Listening, "Te escucho...", "Suelta el boton al terminar");
  setLeds(leds.Color(60, 0, 0));

  WiFiClient c;
  size_t n = 0;
  const bool sent = streamVoice(c, n);
  beepEnd();
  if (sent && n < SAMPLE_RATE / 2) {  // menos de medio segundo: pulsación sin querer
    c.stop();
    showIdle();
    return;
  }

  JsonDocument doc;
  bool answered = false;
  if (sent) {
    drawFace(Mood::Thinking, "Pensando...");
    setLeds(leds.Color(60, 30, 0));
    answered = readJsonResponse(c, doc, 45000);
  }
  c.stop();
  if (!answered) {
    beepError();
    drawFace(Mood::Sad, "Uy, no llego", "al servidor de musica");
    setLeds(leds.Color(40, 0, 40));
    delay(3000);
    showIdle();
    return;
  }

  applyStatus(doc);
  const bool ok = doc["ok"] | false;
  const String msg = doc["mensaje"] | "";
  if (ok) {
    drawFace(Mood::Happy, msg.length() ? msg : "Vale!", nowPlaying);
    setLeds(leds.Color(0, 60, 0));
  } else {
    beepError();
    drawFace(Mood::Sad, msg.length() ? msg : "No te he entendido", "Prueba otra vez");
    setLeds(leds.Color(40, 0, 40));
  }
  delay(3500);
  lastStatusPoll = 0;  // refrescar estado enseguida
  showIdle();
}

static void handleControl(const char* cmd, const char* label) {
  lastActivity = millis();
  M5.Speaker.tone(1000, 50);
  JsonDocument doc;
  if (postToServer(String("/control/") + cmd, nullptr, 0, nullptr, doc, 8000)) {
    applyStatus(doc);
    drawFace(Mood::Happy, label, nowPlaying);
    delay(1200);
  } else {
    beepError();
    drawFace(Mood::Sad, "Uy, no llego", "al servidor de musica");
    delay(2000);
  }
  showIdle();
}

static void pollStatus() {
  if (millis() - lastStatusPoll < 5000) return;
  lastStatusPoll = millis();
  JsonDocument doc;
  const String prevTitle = nowPlaying, prevState = playState;
  if (postToServer("/estado", nullptr, 0, nullptr, doc, 3000)) {
    applyStatus(doc);
    if (prevTitle != nowPlaying || prevState != playState) showIdle();
  }
}

// =====================================================================
void setup() {
  auto cfg = M5.config();
  cfg.internal_mic = true;
  cfg.internal_spk = true;
  M5.begin(cfg);
  Serial.begin(115200);

  M5.Display.setBrightness(120);
  M5.Speaker.setVolume(140);
  leds.begin();
  leds.setBrightness(80);

  if (!ensureWifi()) {
    drawFace(Mood::Sad, "Sin Wi-Fi", "Revisa include/config.h");
    delay(3000);
  }
  lastActivity = millis();
  showIdle();
}

void loop() {
  M5.update();

  if (M5.BtnA.wasPressed()) handleVoice();
  else if (M5.BtnB.wasPressed()) handleControl("pausa", "Pausa / seguir");
  else if (M5.BtnC.wasPressed()) handleControl("siguiente", "Siguiente!");

  pollStatus();

  // Ahorro: atenuar pantalla tras 2 minutos sin tocar nada
  M5.Display.setBrightness(millis() - lastActivity > 120000 ? 20 : 120);
  delay(10);
}
