// =====================================================================
//  Mando musical por voz para M5Stack FIRE + moOde Audio
//
//  Botón A (izquierda), mantener pulsado: hablar ("pon la de Frozen")
//  Botón B (centro):                      pausa / seguir
//  Botón C (derecha):                     siguiente canción
//
//  El FIRE graba la voz y la envía al servidor de la Raspberry Pi,
//  que la entiende, busca la canción y la pone en moOde.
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
static constexpr size_t WAV_HEADER = 44;
static uint8_t* wavBuffer = nullptr;  // cabecera WAV + muestras (PSRAM si la hay)
static size_t maxSamples = MAX_SAMPLES;  // menos si no hay PSRAM (M5GO / Core Basic)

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
//  Grabación: mientras el botón A siga pulsado
// =====================================================================
static void writeWavHeader(uint8_t* h, uint32_t dataBytes) {
  auto w32 = [](uint8_t* p, uint32_t v) { memcpy(p, &v, 4); };
  auto w16 = [](uint8_t* p, uint16_t v) { memcpy(p, &v, 2); };
  memcpy(h, "RIFF", 4);  w32(h + 4, 36 + dataBytes);
  memcpy(h + 8, "WAVEfmt ", 8);
  w32(h + 16, 16); w16(h + 20, 1); w16(h + 22, 1);  // PCM, mono
  w32(h + 24, SAMPLE_RATE); w32(h + 28, SAMPLE_RATE * 2);
  w16(h + 32, 2); w16(h + 34, 16);
  memcpy(h + 36, "data", 4); w32(h + 40, dataBytes);
}

// Devuelve el número de muestras grabadas
static size_t recordWhilePressed() {
  int16_t* samples = reinterpret_cast<int16_t*>(wavBuffer + WAV_HEADER);
  size_t n = 0;

  M5.Speaker.end();  // altavoz y micrófono comparten el mismo periférico (I2S0)
  M5.Mic.begin();
  while (M5.BtnA.isPressed() && n + CHUNK <= maxSamples) {
    M5.Mic.record(samples + n, CHUNK, SAMPLE_RATE);
    n += CHUNK;
    M5.update();
  }
  while (M5.Mic.isRecording()) delay(1);
  M5.Mic.end();
  M5.Speaker.begin();

  // Normalizar volumen (el micro del FIRE es bajito) y quitar nivel de continua
  if (n) {
    int64_t sum = 0;
    for (size_t i = 0; i < n; i++) sum += samples[i];
    const int32_t dc = sum / (int64_t)n;
    int32_t peak = 1;
    for (size_t i = 0; i < n; i++) {
      int32_t v = samples[i] - dc;
      samples[i] = v;
      peak = max(peak, abs(v));
    }
    const float gain = min(12.0f, 26000.0f / peak);
    for (size_t i = 0; i < n; i++) samples[i] = (int16_t)(samples[i] * gain);
  }
  return n;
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

  const size_t n = recordWhilePressed();
  beepEnd();
  if (n < SAMPLE_RATE / 2) {  // menos de medio segundo: pulsación sin querer
    showIdle();
    return;
  }

  drawFace(Mood::Thinking, "Pensando...");
  setLeds(leds.Color(60, 30, 0));
  const size_t bytes = n * sizeof(int16_t);
  writeWavHeader(wavBuffer, bytes);

  JsonDocument doc;
  if (!postToServer("/voz", wavBuffer, WAV_HEADER + bytes, "audio/wav", doc, 45000)) {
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

  // El FIRE tiene PSRAM: 8 s de audio. Sin ella (M5GO, Core Basic) se usa la
  // RAM interna, donde solo caben unos segundos.
  Serial.printf("PSRAM: %u bytes\n", (unsigned)ESP.getPsramSize());
  if (psramFound()) {
    wavBuffer = (uint8_t*)ps_malloc(WAV_HEADER + MAX_SAMPLES * sizeof(int16_t));
  }
  if (!wavBuffer) {
    for (size_t secs = 3; secs >= 2 && !wavBuffer; --secs) {
      maxSamples = SAMPLE_RATE * secs;
      wavBuffer = (uint8_t*)heap_caps_malloc(WAV_HEADER + maxSamples * sizeof(int16_t),
                                             MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    }
    if (wavBuffer) {
      char aviso[24];
      snprintf(aviso, sizeof(aviso), "Graba %u s", (unsigned)(maxSamples / SAMPLE_RATE));
      drawFace(Mood::Happy, "Sin PSRAM", aviso);
      delay(2000);
    }
  }
  if (!wavBuffer) {
    drawFace(Mood::Sad, "Sin memoria");
    while (true) delay(1000);
  }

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
