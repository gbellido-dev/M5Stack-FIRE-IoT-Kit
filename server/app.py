"""Servidor para el mando musical por voz (M5Stack FIRE -> moOde).

Endpoints:
  POST /voz              voz del FIRE -> entiende y actúa. Admite un WAV o
                         audio en bruto (Content-Type: audio/L16; rate=16000),
                         que el FIRE envía por trozos mientras se habla
  POST /texto            texto plano (para probar sin el FIRE)
                         /voz y /texto con ?simular=1: entienden y buscan, pero
                         no descargan ni ponen nada (dicen qué pondrían)
  POST /control/<cmd>    pausa | seguir | parar | siguiente | anterior |
                         subir_volumen | bajar_volumen
  GET  /estado           qué está sonando
  GET  /frases           ids de las frases habladas del ayudante (euskera)
  GET  /frase/<id>       una frase, en WAV de 16 kHz mono
"""
from __future__ import annotations

import io
import logging
import os
import re
import sys
import wave
from array import array
from pathlib import Path

from flask import Flask, Response, jsonify, request

from frases import Frases
from intent import GeminiBrain, Intent, LocalBrain, entender_texto, fold
from music import Music

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("moode-voz")


def cargar_config() -> None:
    env = Path(__file__).with_name("config.env")
    if env.exists():
        for line in env.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                os.environ.setdefault(k.strip(), v.strip())


cargar_config()
cfg = os.environ.get

music = Music(
    music_root=cfg("MUSIC_ROOT", "/var/lib/mpd/music"),
    subdir=cfg("DOWNLOAD_SUBDIR", "SDCARD/YouTube"),
    max_minutes=int(cfg("MAX_MINUTES", "10")),
    mpd_host=cfg("MPD_HOST", "localhost"),
    mpd_port=int(cfg("MPD_PORT", "6600")),
    moode_url=cfg("MOODE_URL", "http://localhost"),
    bloqueadas=cfg("PALABRAS_BLOQUEADAS", "").split(","),
)


def crear_cerebro():
    tipo = cfg("CEREBRO", "gemini").lower()
    local = None
    if tipo == "local" or cfg("RESPALDO_LOCAL", "0") == "1":
        local = LocalBrain(cfg("WHISPER_MODEL", "base"))
    if tipo == "gemini":
        key = cfg("GEMINI_API_KEY", "")
        if not key:
            raise SystemExit("Falta GEMINI_API_KEY en config.env (o pon CEREBRO=local)")
        return GeminiBrain(key, cfg("GEMINI_MODEL", "gemini-2.5-flash"), respaldo=local)
    return local


cerebro = crear_cerebro()
frases = Frases(Path(__file__).with_name("frases"), cfg("FRASES_IDIOMA", "eu"))
frases.preparar_todas()
app = Flask(__name__)
app.config["MAX_CONTENT_LENGTH"] = 8 * 1024 * 1024  # unos 4 minutos de voz


def pcm_a_wav(pcm: bytes, rate: int) -> bytes:
    """PCM de 16 bits mono -> WAV, quitando el nivel de continua y subiendo el
    volumen (el micro del FIRE es bajito): hasta x12, con el pico a 26000."""
    muestras = array("h")
    muestras.frombytes(pcm[: len(pcm) // 2 * 2])
    if sys.byteorder != "little":
        muestras.byteswap()
    if muestras:
        dc = sum(muestras) // len(muestras)
        pico = max(1, max(abs(v - dc) for v in muestras))
        g = min(12.0, 26000.0 / pico)
        muestras = array("h", (max(-32768, min(32767, int((v - dc) * g))) for v in muestras))
        if sys.byteorder != "little":
            muestras.byteswap()
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(muestras.tobytes())
    return buf.getvalue()


def respuesta(ok: bool, mensaje: str, oido: str = "", titulo: str | None = None,
              frase: str = "", extra: dict | None = None):
    try:
        st = music.estado()
    except Exception as e:
        log.warning("No puedo leer el estado de MPD: %s", e)
        st = {"estado": "stop", "titulo": ""}
    if titulo:
        st["titulo"] = titulo
    return jsonify({
        "ok": ok,
        "mensaje": fold(mensaje)[:24],
        "titulo": fold(st.get("titulo", ""))[:60],
        "estado": st.get("estado", "stop"),
        "oido": oido,
        "frase": frase,  # id de la frase que dice el FIRE (ver frases.py)
        **(extra or {}),
    })


_MENSAJES = {
    "pausa": "Pausa!", "parar": "Parado", "seguir": "Seguimos!",
    "siguiente": "Siguiente!", "anterior": "La de antes!",
    "subir_volumen": "Mas alto!", "bajar_volumen": "Mas bajito",
}


def mensaje_control(cmd: str) -> str:
    if cmd == "pausa":  # el botón B alterna: decir lo que ha pasado de verdad
        try:
            return "Pausa!" if music.estado()["estado"] != "play" else "Seguimos!"
        except Exception:
            pass
    return _MENSAJES.get(cmd, "Vale!")


def frase_control(cmd: str) -> str:
    return "hurrengoa" if cmd == "siguiente" else "ados"


def ordenar_candidatos(intent: Intent):
    """El cerebro (Gemini) elige cuáles de los resultados son la canción pedida.
    El modo local no sabe elegir: se queda con el orden de YouTube."""
    if not hasattr(cerebro, "elegir"):
        return None
    return lambda candidatos: cerebro.elegir(intent.oido, intent.busqueda, candidatos)


def ejecutar(intent: Intent, simular: bool = False):
    """Con simular=True entiende y busca, pero no descarga ni pone nada:
    la respuesta dice qué pondría (para probar sin molestar en casa)."""
    log.info("Oído: %r -> %s %r%s", intent.oido, intent.accion, intent.busqueda,
             " (simulado)" if simular else "")
    extra = {"accion": intent.accion, "busqueda": intent.busqueda} if simular else None
    if intent.accion == "nada":
        return respuesta(False, intent.mensaje or "No te he entendido", intent.oido,
                         frase="ez_ulertu", extra=extra)
    try:
        if intent.accion in ("poner", "otra"):
            if intent.accion == "poner":
                r = music.poner(intent.busqueda, ordenar_candidatos(intent), simular=simular)
                ok_msg, ok_frase = intent.mensaje or "Marchando!", "hor_doa"
            else:
                r = music.otra(simular=simular)
                ok_msg, ok_frase = "Probamos otra!", "beste_bat"
            if simular:
                extra["candidatos"] = r.get("candidatos", [])
            if not r["ok"]:
                return respuesta(False, r["mensaje"], intent.oido, frase="ez_aurkitu", extra=extra)
            return respuesta(True, ok_msg, intent.oido, r["titulo"], frase=ok_frase, extra=extra)
        if simular:
            return respuesta(True, mensaje_control(intent.accion), intent.oido, extra=extra)
        music.control(intent.accion)
        return respuesta(True, mensaje_control(intent.accion), intent.oido,
                         frase=frase_control(intent.accion))
    except Exception:
        log.exception("Error ejecutando %s", intent.accion)
        return respuesta(False, "Algo ha fallado", intent.oido, frase="arazoa")


@app.post("/voz")
def voz():
    datos = request.get_data()
    tipo = (request.content_type or "").lower()
    log.info("/voz recibido: %d bytes, tipo %r, chunked=%s", len(datos), tipo, request.headers.get("Transfer-Encoding"))
    if tipo.startswith(("audio/l16", "audio/pcm")):  # el FIRE, por trozos
        m = re.search(r"rate=(\d+)", tipo)
        rate = int(m.group(1)) if m else 16000
        if len(datos) < rate:  # menos de medio segundo (2 bytes por muestra)
            return respuesta(False, "No te he oido", frase="luzeago")
        wav = pcm_a_wav(datos, rate)
        log.info("Voz: %.1f s", len(datos) / 2 / rate)
    else:
        wav = datos
        if len(wav) < 1000:
            return respuesta(False, "No te he oido", frase="luzeago")
    return ejecutar(cerebro.entender(wav), simular=_simular())


def _simular() -> bool:
    return request.args.get("simular", "") not in ("", "0", "no")


@app.post("/texto")
def texto():
    dicho = request.get_data(as_text=True) or request.args.get("q", "")
    return ejecutar(entender_texto(dicho), simular=_simular())


@app.post("/control/<cmd>")
def control(cmd: str):
    if cmd not in _MENSAJES:
        return respuesta(False, "Orden desconocida"), 400
    try:
        music.control(cmd)
        return respuesta(True, mensaje_control(cmd), frase=frase_control(cmd))
    except Exception:
        log.exception("Error en control %s", cmd)
        return respuesta(False, "Algo ha fallado", frase="arazoa")


@app.get("/estado")
def estado():
    return respuesta(True, "")


@app.get("/frases")
def lista_frases():
    return jsonify({"frases": frases.ids()})


@app.get("/frase/<fid>")
def frase(fid: str):
    wav = frases.wav(fid)
    if wav is None:
        estado = 404 if fid not in frases.ids() else 503  # 503: gTTS sin internet
        return Response("Frase no disponible\n", status=estado)
    return Response(wav, mimetype="audio/wav")


@app.get("/")
def inicio():
    return ("Mando musical por voz funcionando. "
            "Prueba: curl -X POST http://ESTA-IP:8080/texto -d 'pon la de frozen'\n")


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=int(cfg("PORT", "8080")), threaded=True)
