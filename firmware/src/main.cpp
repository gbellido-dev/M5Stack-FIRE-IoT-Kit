// =====================================================================
//  Mando musical por voz para M5Stack FIRE + moOde Audio
//
//  Botón A (izquierda), mantener pulsado: hablar ("pon la de Frozen")
//  Botón B (centro):                      pausa / seguir
//  Botón C (derecha):                     siguiente canción
//
//  Mientras se mantiene A, el FIRE graba la voz en su PSRAM (a 40 MHz, ver
//  sdkconfig.defaults). Al soltar, envía la grabación entera al servidor de
//  la Raspberry Pi, que la entiende, busca la canción y la pone en moOde.
//
//  El ayudante habla en euskera ("Prest nago!", "Hor doa!"...): las frases
//  las prepara el servidor (server/frases.py) y el FIRE las descarga al
//  arrancar y las guarda también en PSRAM.
// =====================================================================
#include <M5Unified.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Adafruit_NeoPixel.h>
#include <esp_heap_caps.h>
#if CONFIG_SPIRAM_BANKSWITCH_ENABLE
#include <esp32/himem.h>
#endif
#include "face.h"

#if __has_include("config.h")
#include "config.h"
#else
#error "Falta include/config.h: copia include/config.example.h como include/config.h y rellena tus datos"
#endif

// ---------------------------------------------------------------- audio
static constexpr uint32_t SAMPLE_RATE = 16000;
static constexpr size_t CHUNK = 800;  // 50 ms por trozo
static constexpr size_t MAX_SAMPLES = SAMPLE_RATE * MAX_RECORD_SECONDS;
static int16_t* recBuf = nullptr;        // grabación (PSRAM si la hay)
static size_t maxSamples = MAX_SAMPLES;  // menos si no hay PSRAM

// ----------------------------------------------------------------- LEDs
static constexpr int LED_PIN = 15;
static constexpr int LED_COUNT = 10;
Adafruit_NeoPixel leds(LED_COUNT, LED_PIN, NEO_GRB + NEO_KHZ800);

// --------------------------------------------------------------- estado
static String nowPlaying = "";
static String playState = "stop";  // play | pause | stop
static uint32_t lastStatusPoll = 0;
static uint32_t lastActivity = 0;

static void setLeds(uint32_t color) {
  for (int i = 0; i < LED_COUNT; i++) leds.setPixelColor(i, color);
  leds.show();
}

static void showIdle() {
  if (playState == "play" && nowPlaying.length()) {
    setFace(Mood::Playing, "Sonando", nowPlaying);
    setLeds(leds.Color(0, 25, 0));
  } else if (playState == "pause") {
    setFace(Mood::Idle, "En pausa", nowPlaying);
    setLeds(leds.Color(0, 0, 15));
  } else {
    setFace(Mood::Idle, "Pideme una cancion!", "Manten pulsado el boton A");
    setLeds(leds.Color(0, 0, 15));
  }
}

// =====================================================================
//  Sonidos cortos (el altavoz debe estar activo). Se usan si no hay frase.
// =====================================================================
static void beepStart() { M5.Speaker.tone(1200, 80); delay(90); }
static void beepEnd()   { M5.Speaker.tone(800, 80);  delay(90); }
static void beepError() { M5.Speaker.tone(300, 300); delay(310); }

// =====================================================================
//  Wi-Fi
// =====================================================================
static bool ensureWifi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  setFace(Mood::Thinking, "Conectando Wi-Fi...", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  return WiFi.status() == WL_CONNECTED;
}

// =====================================================================
//  Comunicación con el servidor de la Raspberry Pi
// =====================================================================
// Sin cuerpo: GET para /estado y /frases, POST vacío para el resto
static bool postToServer(const String& path, const uint8_t* body, size_t len,
                         const char* contentType, JsonDocument& out, uint32_t timeoutMs) {
  if (!ensureWifi()) return false;
  HTTPClient http;
  http.setTimeout(timeoutMs);
  http.setConnectTimeout(4000);
  if (!http.begin(String(SERVER_URL) + path)) return false;
  int code;
  if (body) {
    http.addHeader("Content-Type", contentType);
    code = http.POST(const_cast<uint8_t*>(body), len);
  } else {
    const bool get = path.startsWith("/estado") || path.startsWith("/frases");
    code = get ? http.GET() : http.POST("");
  }
  bool ok = false;
  if (code > 0) {
    String payload = http.getString();
    ok = !deserializeJson(out, payload);
    if (!ok) Serial.printf("HTTP %s -> %d, respuesta no es JSON\n", path.c_str(), code);
  } else {
    Serial.printf("HTTP %s -> %s\n", path.c_str(), http.errorToString(code).c_str());
  }
  http.end();
  return ok;
}

// =====================================================================
//  Frases habladas (euskera): WAV descargados del servidor, en PSRAM
// =====================================================================
struct Clip {
  char id[16];
  uint8_t* data;
  size_t len;
};
static Clip clips[24];
static size_t clipCount = 0;
static bool phrasesComplete = false;
static volatile bool talking = false;  // la boca se mueve mientras suena una frase

static const Clip* findClip(const char* id) {
  for (size_t i = 0; i < clipCount; i++)
    if (!strcmp(clips[i].id, id)) return &clips[i];
  return nullptr;
}

static bool downloadClip(const char* id) {
  HTTPClient http;
  http.setTimeout(8000);
  http.setConnectTimeout(4000);
  if (!http.begin(String(SERVER_URL) + "/frase/" + id)) return false;
  const int code = http.GET();
  const int size = http.getSize();
  bool ok = false;
  if (code == 200 && size > 44 && size < 512 * 1024) {
    uint8_t* buf = (uint8_t*)ps_malloc(size);
    WiFiClient* s = http.getStreamPtr();
    size_t got = 0;
    const uint32_t t0 = millis();
    while (buf && got < (size_t)size && millis() - t0 < 8000) {
      const int n = s->read(buf + got, size - got);
      if (n > 0) got += n;
      else delay(2);
    }
    if (buf && got == (size_t)size) {
      Clip& c = clips[clipCount++];
      strlcpy(c.id, id, sizeof(c.id));
      c.data = buf;
      c.len = size;
      ok = true;
    } else {
      free(buf);
    }
  }
  Serial.printf("Frase %s -> %s (HTTP %d, %d bytes)\n", id, ok ? "ok" : "falta", code, size);
  http.end();
  return ok;
}

// Descarga las frases que falten. Devuelve true si ya están todas.
static bool loadPhrases() {
  if (!psramFound() || WiFi.status() != WL_CONNECTED) return false;
  JsonDocument doc;
  if (!postToServer("/frases", nullptr, 0, nullptr, doc, 5000)) return false;
  bool all = true;
  for (JsonVariant v : doc["frases"].as<JsonArray>()) {
    const char* id = v | "";
    if (!*id || findClip(id)) continue;
    if (clipCount >= sizeof(clips) / sizeof(clips[0]) || !downloadClip(id)) all = false;
  }
  return all;
}

// Dice una frase. Devuelve false si no la tiene (para pitar en su lugar).
static bool say(const char* id, bool wait = false) {
  const Clip* c = id ? findClip(id) : nullptr;
  if (!c) return false;
  talking = true;
  M5.Speaker.playWav(c->data, c->len, 1, 0, true);
  if (wait) {
    while (M5.Speaker.isPlaying()) delay(10);
  }
  return true;
}

// Tarea aparte: mueve la boca mientras habla, sin bloquear al resto
static void talkTask(void*) {
  for (;;) {
    if (talking) {
      if (M5.Speaker.isPlaying()) {
        avatar.setMouthOpenRatio(random(20, 100) / 100.0f);
      } else {
        talking = false;
        avatar.setMouthOpenRatio(0.0f);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(90));
  }
}

// =====================================================================
//  Voz: se graba entera en PSRAM mientras A siga pulsado
// =====================================================================
// Mientras escucha, la boca se mueve con el volumen de la voz (como si imitara).
// El nivel absoluto del micro varía, así que se compara con lo oído hasta ahora.
static void mouthFollowsVoice(const int16_t* buf, float& floorLvl, float& peakLvl) {
  int32_t sum = 0;
  for (size_t i = 0; i < CHUNK; i++) sum += buf[i];
  const int32_t dc = sum / (int32_t)CHUNK;
  uint32_t acc = 0;
  for (size_t i = 0; i < CHUNK; i++) acc += abs(buf[i] - dc);
  const float lvl = acc / (float)CHUNK;
  floorLvl = min(floorLvl, lvl);
  peakLvl = max(peakLvl * 0.995f, lvl);
  const float span = peakLvl - floorLvl;
  float r = span > floorLvl ? (lvl - floorLvl * 1.5f) / span : 0.0f;  // silencio: boca cerrada
  avatar.setMouthOpenRatio(constrain(r * 1.3f, 0.0f, 1.0f));
}

// Graba en recBuf hasta soltar A (o llenar el búfer). Devuelve las muestras.
static size_t recordWhilePressed() {
  // Botón A leído directamente en su pin (GPIO39, a nivel bajo al pulsar),
  // además de con M5Unified: con el micro encendido, la librería lo da por
  // suelto aunque se mantenga pulsado.
  auto pinPressed = []() { return digitalRead(39) == LOW; };
  // Se da por soltado tras 250 ms seguidos sin verlo pulsado por ninguna de
  // las dos vías (evita lecturas falsas sueltas del GPIO39).
  uint32_t releasedAt = 0;
  auto stillHeld = [&]() {
    if (M5.BtnA.isPressed() || pinPressed()) {
      releasedAt = 0;
      return true;
    }
    if (!releasedAt) releasedAt = millis();
    return millis() - releasedAt < 250;
  };

  M5.Speaker.end();  // altavoz y micrófono comparten el mismo periférico (I2S0)
  M5.Mic.begin();
  const uint32_t t0 = millis();
  // El micro admite dos trozos en cola y record() espera a que quede un hueco:
  // cuando acepta el siguiente, el más antiguo ya está lleno.
  M5.Mic.record(recBuf, CHUNK, SAMPLE_RATE);
  M5.Mic.record(recBuf + CHUNK, CHUNK, SAMPLE_RATE);
  size_t queued = 2 * CHUNK, filled = 0;
  float floorLvl = 1e9f, peakLvl = 0;
  while (stillHeld() && queued + CHUNK <= maxSamples) {
    M5.Mic.record(recBuf + queued, CHUNK, SAMPLE_RATE);
    queued += CHUNK;
    mouthFollowsVoice(recBuf + filled, floorLvl, peakLvl);
    filled += CHUNK;
    M5.update();
  }
  while (M5.Mic.isRecording()) delay(1);
  M5.Mic.end();
  avatar.setMouthOpenRatio(0.0f);
  M5.Speaker.begin();
  Serial.printf("Grabado: %.1f s en %lu ms (%s)\n", queued / (float)SAMPLE_RATE,
                (unsigned long)(millis() - t0),
                queued + CHUNK > maxSamples ? "tiempo maximo" : "boton suelto");
  return queued;
}

static void applyStatus(JsonDocument& doc) {
  if (doc["estado"].is<const char*>()) playState = doc["estado"].as<String>();
  if (doc["titulo"].is<const char*>()) nowPlaying = doc["titulo"].as<String>();
}

static void handleVoice() {
  lastActivity = millis();
  setFace(Mood::Listening, "Prest nago!", "Habla y suelta A al acabar");
  setLeds(leds.Color(60, 0, 0));
  if (!say("prest", true)) beepStart();

  const size_t n = recordWhilePressed();
  if (n < SAMPLE_RATE / 2) {  // menos de medio segundo: soltó demasiado pronto
    setFace(Mood::Sad, "Manten pulsado A", "mientras hablas");
    setLeds(leds.Color(40, 0, 40));
    if (!say("luzeago", true)) beepError();
    delay(1500);
    showIdle();
    return;
  }

  setFace(Mood::Thinking, "Mmm...", "Pensando");
  setLeds(leds.Color(60, 30, 0));
  if (!say("bila")) beepEnd();  // suena mientras se envía la grabación

  JsonDocument doc;
  const bool answered = postToServer("/voz", (const uint8_t*)recBuf, n * sizeof(int16_t),
                                     "audio/L16; rate=16000; channels=1", doc, 60000);
  while (M5.Speaker.isPlaying()) delay(10);  // que acabe "bila" antes de la respuesta
  if (!answered) {
    setFace(Mood::Sad, "Uy, no llego", "al servidor de musica");
    setLeds(leds.Color(40, 0, 40));
    if (!say("arazoa", true)) beepError();
    delay(2500);
    showIdle();
    return;
  }

  applyStatus(doc);
  const bool ok = doc["ok"] | false;
  const String msg = doc["mensaje"] | "";
  if (ok) {
    setFace(Mood::Happy, msg.length() ? msg : "Vale!", nowPlaying);
    setLeds(leds.Color(0, 60, 0));
  } else {
    setFace(Mood::Sad, msg.length() ? msg : "No te he entendido", "Prueba otra vez");
    setLeds(leds.Color(40, 0, 40));
  }
  if (!say(doc["frase"] | "", true) && !ok) beepError();
  delay(2500);
  lastStatusPoll = 0;  // refrescar estado enseguida
  showIdle();
}

static void handleControl(const char* cmd, const char* label) {
  lastActivity = millis();
  M5.Speaker.tone(1000, 50);
  JsonDocument doc;
  if (postToServer(String("/control/") + cmd, nullptr, 0, nullptr, doc, 8000)) {
    applyStatus(doc);
    setFace(Mood::Happy, label, nowPlaying);
    say(doc["frase"] | "", true);
    delay(800);
  } else {
    setFace(Mood::Sad, "Uy, no llego", "al servidor de musica");
    if (!say("arazoa", true)) beepError();
    delay(1500);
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

// Búfer de grabación: en PSRAM caben MAX_RECORD_SECONDS de sobra (32 KB por
// segundo). Sin PSRAM, en la RAM interna solo caben 2-3 s.
static bool allocRecording() {
  Serial.printf("PSRAM: %u bytes, libres %u\n", (unsigned)ESP.getPsramSize(),
                (unsigned)ESP.getFreePsram());
#if CONFIG_SPIRAM_BANKSWITCH_ENABLE
  // Con 8 MB, los 4 MB de arriba no caben en el mapa de memoria y quedan como himem
  Serial.printf("Himem: %u bytes, libres %u\n", (unsigned)esp_himem_get_phys_size(),
                (unsigned)esp_himem_get_free_size());
#endif
  if (psramFound()) recBuf = (int16_t*)ps_malloc(MAX_SAMPLES * sizeof(int16_t));
  if (!recBuf) {
    for (size_t secs = 3; secs >= 2 && !recBuf; --secs) {
      maxSamples = SAMPLE_RATE * secs;
      recBuf = (int16_t*)heap_caps_malloc(maxSamples * sizeof(int16_t),
                                          MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    }
    if (recBuf) {
      char aviso[24];
      snprintf(aviso, sizeof(aviso), "Graba %u s", (unsigned)(maxSamples / SAMPLE_RATE));
      setFace(Mood::Happy, "Sin PSRAM", aviso);
      delay(2000);
    }
  }
  Serial.printf("Grabacion maxima: %u s\n", (unsigned)(maxSamples / SAMPLE_RATE));
  return recBuf != nullptr;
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

  avatar.setFace(makeFace());
  avatar.start();  // 1 bit de color: cabe en la RAM interna
  setFace(Mood::Idle, "Kaixo!");
  xTaskCreatePinnedToCore(talkTask, "talk", 2048, nullptr, 1, nullptr, 1);

  if (!allocRecording()) {
    setFace(Mood::Sad, "Sin memoria");
    while (true) delay(1000);
  }

  if (!ensureWifi()) {
    setFace(Mood::Sad, "Sin Wi-Fi", "Revisa include/config.h");
    delay(3000);
  } else {
    setFace(Mood::Thinking, "Kaixo!", "Preparando mi voz...");
    phrasesComplete = loadPhrases();
    say("kaixo");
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

  // Si al arrancar el servidor no tenía todas las frases (sin internet para
  // generarlas, o apagado), se vuelven a pedir cada minuto
  static uint32_t lastPhraseTry = millis();
  if (!phrasesComplete && psramFound() && millis() - lastPhraseTry > 60000) {
    lastPhraseTry = millis();
    phrasesComplete = loadPhrases();
  }

  // Batería cada 10 s (el IP5306 del FIRE da el nivel en pasos de 25 %)
  static uint32_t lastBattery = 0;
  if (!lastBattery || millis() - lastBattery > 10000) {
    lastBattery = millis();
    setBattery(M5.Power.getBatteryLevel(),
               M5.Power.isCharging() == m5::Power_Class::is_charging);
  }

  if (faceMood == Mood::Playing && !talking) singAlong();

  // Tras 2 minutos sin tocar nada: pantalla más tenue y, si no suena música,
  // se queda dormido (cualquier botón lo despierta)
  const bool inactive = millis() - lastActivity > 120000;
  M5.Display.setBrightness(inactive ? 20 : 120);
  if (inactive && playState != "play" && faceMood == Mood::Idle) {
    setFace(Mood::Sleep, "Zzz...");
  }
  delay(10);
}
