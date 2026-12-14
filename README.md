# 🎵 Mando musical por voz: M5Stack FIRE + moOde Audio

Las niñas mantienen pulsado un botón del **M5Stack FIRE**, piden una canción
("¡pon la de Frozen!") y suena en el **hilo musical** de casa, controlado por
**moOde Audio** en una Raspberry Pi 5.

```
👧 "¡Pon la de la reina del hielo!"
      │  (mantiene pulsado el botón A)
      ▼
📟 M5Stack FIRE ──── audio por Wi‑Fi ────►  🍓 Raspberry Pi 5 (moOde)
                                             1. Entiende la frase (Gemini o Whisper local)
                                             2. Busca en YouTube y descarga el audio (yt-dlp)
                                             3. Lo pone en moOde  ▶️
📟 "Marchando Frozen!" / "Sonando: Suéltalo" ◄──┘           🔊 hilo musical
```

| Botón del FIRE | Qué hace |
|---|---|
| **A** (izquierda), mantener pulsado | Hablar: "pon la de Encanto", "más alto", "siguiente", "para"… |
| **B** (centro) | Pausa / seguir |
| **C** (derecha) | Siguiente canción |

La pantalla muestra una cara animada hecha con
[M5Stack-Avatar](https://github.com/meganetaaan/m5stack-avatar), la librería de
caras de Stack-chan: parpadea, respira y mira a los lados; abre la boca al ritmo
de la voz mientras escucha, "canta" mientras suena la música y se duerme si
nadie la usa. Debajo, un rótulo con el mensaje y el título de la canción (si no
cabe, se desplaza). El fondo y los LEDs laterales cambian de color:
🔵 esperando, 🔴 escuchando, 🟠 pensando, 🟢 sonando, 🟣 algo ha ido mal.

![Caras del mando: esperando, escuchando, pensando, marchando, sonando, error y dormido](docs/caras.png)

---

## 1. Elegir el "cerebro" (gratis)

Las suscripciones de ChatGPT, Claude o Gemini **no** incluyen acceso por API,
pero hay dos opciones sin pagar:

| | **Gemini (recomendado)** | **Local** |
|---|---|---|
| Qué es | Clave **gratuita** de Google AI Studio | Whisper corriendo en la propia Pi 5 |
| Entiende | Muy bien, incluso "la de la reina del hielo que canta" | Frases directas: "pon la de Frozen", "siguiente" |
| Privacidad | El audio va a Google. En el plan gratuito, Google puede usar los datos para mejorar sus productos | Nada sale de casa (salvo la búsqueda en YouTube) |
| Necesita | Clave de API | Nada; tarda 2–4 s más en entender |

Para la clave de Gemini: entra en **https://aistudio.google.com/apikey** con tu
cuenta de Google y pulsa *Create API key*. Copia la clave, se usa en el paso 2.

Puedes cambiar de cerebro cuando quieras en `server/config.env`.

---

## 2. Instalar el servidor en la Raspberry Pi (moOde)

1. Entra en la Pi por SSH desde tu ordenador (el usuario es el que creaste al grabar moOde):
   ```bash
   ssh tu_usuario@moode.local
   ```
   Si no conecta, activa SSH en moOde: *Configure → System → Security → SSH*.

2. Descarga este proyecto e instálalo:
   ```bash
   git clone https://github.com/gbellido-dev/M5Stack-FIRE-IoT-Kit.git
   ```
   ```bash
   cd M5Stack-FIRE-IoT-Kit/server && ./install.sh
   ```
   (Para el modo 100 % local: `./install.sh --local`.)
   Si el repositorio es privado, GitHub te pedirá usuario y un *token* en lugar de la contraseña.

3. Pon tu clave de Gemini:
   ```bash
   nano config.env
   ```
   Rellena `GEMINI_API_KEY=...`, guarda (Ctrl+O, Enter, Ctrl+X) y reinicia el servicio:
   ```bash
   sudo systemctl restart moode-voz
   ```

4. **Pruébalo sin el FIRE**, desde cualquier ordenador de casa (cambia la IP por la de tu Pi):
   ```bash
   curl -X POST http://192.168.1.50:8080/texto -d 'pon la de frozen'
   ```
   Debería sonar en el hilo musical. Para ver qué está pasando:
   ```bash
   journalctl -u moode-voz -f
   ```

Las canciones se guardan en la biblioteca de moOde (`SDCARD/YouTube`). La
segunda vez que se pide una canción sale al instante, y también la tienes en la
interfaz de moOde.

---

## 3. Programar el M5Stack FIRE (Visual Studio Code)

1. Instala **Visual Studio Code** y, dentro, la extensión **PlatformIO IDE**
   (al abrir el repo, VS Code te la recomienda automáticamente).
2. En VS Code: *File → Open Folder…* y abre la **carpeta del repositorio** entera.
   PlatformIO detecta el proyecto por el `platformio.ini` de la raíz; la primera
   vez tarda unos minutos en descargar las herramientas del ESP32.
3. Copia `firmware/include/config.example.h` como `firmware/include/config.h` y rellena:
   - el nombre y la contraseña de tu Wi‑Fi (tiene que ser de **2,4 GHz**: el ESP32 no usa 5 GHz);
   - `SERVER_URL` con la IP de la Pi, por ejemplo `http://192.168.1.50:8080`.
4. Conecta el FIRE por USB‑C y pulsa la flecha **→ (Upload)** en la barra inferior de PlatformIO.
   Si no detecta el puerto, instala el driver USB‑serie: CP210x (Silicon Labs) o CH9102 (WCH), según tu unidad.

> Consejo: pon a la Raspberry una **IP fija** en tu router, para que el FIRE siempre la encuentre.

---

## 4. Problemas típicos

| Síntoma | Solución |
|---|---|
| El FIRE dice "Sin Wi‑Fi" | Revisa `config.h`. La red debe ser de 2,4 GHz |
| "Uy, no llego al servidor de música" | Comprueba la IP en `config.h` y que `curl http://IP:8080/` responda |
| "Mi cerebro no responde" | Falta la clave de Gemini, no hay internet o se ha agotado la cuota gratuita diaria |
| "No la encuentro" / "Algo ha fallado" | YouTube cambió algo: `sudo /etc/cron.weekly/moode-voz-ytdlp` actualiza yt-dlp. Mira `journalctl -u moode-voz -f` |
| Entiende mal | Hablar a 10–20 cm del FIRE, porque el micrófono es pequeño. Con Gemini entiende bastante mejor |
| Ha dejado de funcionar el modelo de Gemini | Google retira modelos antiguos: cambia `GEMINI_MODEL` en `config.env` por uno actual |

---

## 5. Control parental

- Con **Gemini**, el cerebro tiene instrucciones de rechazar peticiones no aptas para niñas.
- En `config.env`, `PALABRAS_BLOQUEADAS` evita buscar ciertas palabras y descarta vídeos cuyo título las contenga.
- `MAX_MINUTES` (10 por defecto) descarta vídeos larguísimos o recopilaciones de horas.

Aun así, YouTube no ofrece "búsqueda segura" por esta vía: échale un ojo a lo que piden de vez en cuando con `journalctl -u moode-voz`.

## ⚖️ Nota sobre YouTube

Descargar audio de YouTube con `yt-dlp` va contra las condiciones de uso de
YouTube, aunque sea para uso doméstico. Úsalo bajo tu responsabilidad. El resto
del sistema (voz → moOde) sirve igual para tu música local o para emisoras de
radio.

---

## Estructura del proyecto

```
platformio.ini     Proyecto PlatformIO (en la raíz para que VS Code lo detecte)
firmware/          Programa del M5Stack FIRE (C++, M5Unified)
  src/main.cpp     Botones, voz por trozos, LEDs y comunicación con la Pi
  src/face.h       Cara animada (M5Stack-Avatar) y rótulo de texto
server/            Servidor para la Raspberry Pi (Python, Flask)
  app.py           API: /voz, /texto, /control/<orden>, /estado
  intent.py        Entender la frase (Gemini o Whisper local + reglas en español)
  music.py         Búsqueda en YouTube (yt-dlp) y control de moOde/MPD
  install.sh       Instalador: dependencias, servicio systemd y actualización semanal
  tests/           Pruebas del intérprete de frases (pytest)
```
