// =====================================================================
//  Cara animada del mando musical (M5Stack-Avatar + rótulo de texto).
//  Separada de main.cpp para poder verla también en el simulador (sim/).
// =====================================================================
#pragma once
#include <M5Unified.h>
#include <Avatar.h>

enum class Mood { Idle, Listening, Thinking, Happy, Sad, Sleep, Playing };
static Mood faceMood = Mood::Idle;

// =====================================================================
//  Cara: M5Stack-Avatar (https://github.com/meganetaaan/m5stack-avatar)
//  La cara se anima sola en su propia tarea (parpadea, respira, mira a los
//  lados). Debajo, un rótulo propio con el mensaje y el título de la canción.
// =====================================================================
using namespace m5avatar;
Avatar avatar;

// Textos del rótulo: los escribe loop() y los lee la tarea de la cara
static portMUX_TYPE captionMux = portMUX_INITIALIZER_UNLOCKED;
static char caption1[40] = "";
static char caption2[96] = "";

static void setCaption(const String& l1, const String& l2) {
  portENTER_CRITICAL(&captionMux);
  strlcpy(caption1, l1.c_str(), sizeof(caption1));
  strlcpy(caption2, l2.c_str(), sizeof(caption2));
  portEXIT_CRITICAL(&captionMux);
}

// Batería: la escribe loop() y la dibuja la tarea de la cara (un byte cada
// dato, así que se leen y escriben enteros sin bloqueo)
static volatile int8_t batteryLevel = -1;  // 0-100; -1 = desconocida
static volatile bool batteryCharging = false;

static void setBattery(int level, bool charging) {
  batteryLevel = level < 0 ? -1 : (level > 100 ? 100 : level);
  batteryCharging = charging;
}

// Arriba a la derecha: "75%" y una pila; "+75%" si está cargando.
// Con 15 % o menos, y sin cargar, parpadea.
static void drawBattery(M5Canvas* spi, uint16_t fg) {
  const int lvl = batteryLevel;
  const bool chg = batteryCharging;
  if (lvl < 0) return;
  if (!chg && lvl <= 15 && (lgfx::millis() / 500) % 2) return;
  constexpr int x = 282, y = 6, w = 28, h = 13;
  spi->drawRect(x, y, w, h, fg);
  spi->fillRect(x + w, y + 4, 3, h - 8, fg);  // polo
  const int fill = (w - 4) * lvl / 100;
  if (fill > 0) spi->fillRect(x + 2, y + 2, fill, h - 4, fg);
  char txt[8];
  snprintf(txt, sizeof(txt), chg ? "+%d%%" : "%d%%", lvl);
  spi->setFont(&fonts::Font2);
  spi->setTextDatum(middle_right);
  spi->drawString(txt, x - 4, y + h / 2 + 1);
}

// La boca de siempre + el rótulo, dibujados en el mismo lienzo que la cara
// (así no hay dos tareas escribiendo a la vez en la pantalla).
class CaptionMouth final : public Drawable {
  Mouth mouth{50, 90, 4, 60};

 public:
  void draw(M5Canvas* spi, BoundingRect rect, DrawContext* ctx) override {
    mouth.draw(spi, rect, ctx);

    char l1[sizeof(caption1)], l2[sizeof(caption2)];
    portENTER_CRITICAL(&captionMux);
    memcpy(l1, caption1, sizeof(l1));
    memcpy(l2, caption2, sizeof(l2));
    portEXIT_CRITICAL(&captionMux);

    const uint16_t fg = ctx->getColorDepth() == 1 ? 1 : ctx->getColorPalette()->get(COLOR_PRIMARY);
    spi->setTextColor(fg);
    spi->setTextSize(1);
    drawBattery(spi, fg);
    if (l1[0]) {
      spi->setFont(&fonts::FreeSansBold12pt7b);
      spi->setTextDatum(top_center);
      spi->drawString(l1, 160, 176);
    }
    if (l2[0]) {
      spi->setFont(&fonts::FreeSans9pt7b);
      const int w = spi->textWidth(l2);
      if (w <= 300) {
        spi->setTextDatum(top_center);
        spi->drawString(l2, 160, 210);
      } else {  // no cabe: marquesina
        spi->setTextDatum(top_left);
        const int gap = 60, off = (lgfx::millis() / 20) % (w + gap);
        spi->drawString(l2, 10 - off, 210);
        spi->drawString(l2, 10 - off + w + gap, 210);
      }
    }
  }
};

// La cara por defecto de M5Stack-Avatar, un poco más arriba para el rótulo
static Face* makeFace() {
  constexpr int up = 20;
  constexpr int EYE_SIZE = 14;  // la cara original de Stack-chan usa 8
  return new Face(new CaptionMouth(), new BoundingRect(148 - up, 163),
                  new Eye(EYE_SIZE, false), new BoundingRect(93 - up, 90),
                  new Eye(EYE_SIZE, true), new BoundingRect(96 - up, 230),
                  new Eyeblow(32, 0, false), new BoundingRect(67 - up, 96),
                  new Eyeblow(32, 0, true), new BoundingRect(72 - up, 230));
}

static uint16_t moodColor(Mood m) {
  switch (m) {
    case Mood::Listening: return TFT_MAROON;
    case Mood::Thinking:  return 0xC2E0;  // naranja oscuro
    case Mood::Happy:     return TFT_DARKGREEN;
    case Mood::Playing:   return 0x0300;  // verde más oscuro
    case Mood::Sad:       return TFT_PURPLE;
    case Mood::Sleep:     return TFT_BLACK;
    default:              return TFT_NAVY;
  }
}

static Expression moodExpression(Mood m) {
  switch (m) {
    case Mood::Thinking: return Expression::Doubt;
    case Mood::Happy:
    case Mood::Playing:  return Expression::Happy;
    case Mood::Sad:      return Expression::Sad;
    case Mood::Sleep:    return Expression::Sleepy;
    default:             return Expression::Neutral;
  }
}

static void setFace(Mood m, const String& line1, const String& line2 = "") {
  faceMood = m;
  ColorPalette pal;
  pal.set(COLOR_PRIMARY, m == Mood::Sleep ? TFT_DARKGREY : TFT_WHITE);
  pal.set(COLOR_BACKGROUND, moodColor(m));
  avatar.setColorPalette(pal);
  avatar.setExpression(moodExpression(m));
  // Escuchando: ojos bien abiertos, sin parpadear
  avatar.setIsAutoBlink(m != Mood::Listening);
  if (m == Mood::Listening) avatar.setEyeOpenRatio(1.0f);
  if (m != Mood::Listening && m != Mood::Playing) avatar.setMouthOpenRatio(0.0f);
  setCaption(line1, line2);
}

// La boca "canta" mientras suena música: sílabas de duración irregular
static void singAlong() {
  static uint32_t next = 0;
  static float target = 0;
  if (lgfx::millis() < next) return;
  target = (target > 0.2f) ? random(0, 15) / 100.0f : random(35, 100) / 100.0f;
  next = lgfx::millis() + random(90, 260);
  avatar.setMouthOpenRatio(target);
}
