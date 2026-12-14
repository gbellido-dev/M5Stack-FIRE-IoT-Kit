"""Servidor para el mando musical por voz (M5Stack FIRE -> moOde).

Endpoints:
  POST /voz              audio WAV del FIRE -> entiende y actúa
  POST /texto            texto plano (para probar sin el FIRE)
  POST /control/<cmd>    pausa | seguir | parar | siguiente | anterior |
                         subir_volumen | bajar_volumen
  GET  /estado           qué está sonando
"""
from __future__ import annotations

import logging
import os
from pathlib import Path

from flask import Flask, jsonify, request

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
app = Flask(__name__)


def respuesta(ok: bool, mensaje: str, oido: str = "", titulo: str | None = None):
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


def ejecutar(intent: Intent):
    log.info("Oído: %r -> %s %r", intent.oido, intent.accion, intent.busqueda)
    if intent.accion == "nada":
        return respuesta(False, intent.mensaje or "No te he entendido", intent.oido)
    try:
        if intent.accion == "poner":
            r = music.poner(intent.busqueda)
            if not r["ok"]:
                return respuesta(False, r["mensaje"], intent.oido)
            return respuesta(True, intent.mensaje or "Marchando!", intent.oido, r["titulo"])
        music.control(intent.accion)
        return respuesta(True, mensaje_control(intent.accion), intent.oido)
    except Exception:
        log.exception("Error ejecutando %s", intent.accion)
        return respuesta(False, "Algo ha fallado", intent.oido)


@app.post("/voz")
def voz():
    wav = request.get_data()
    if len(wav) < 1000:
        return respuesta(False, "No te he oido")
    return ejecutar(cerebro.entender(wav))


@app.post("/texto")
def texto():
    frase = request.get_data(as_text=True) or request.args.get("q", "")
    return ejecutar(entender_texto(frase))


@app.post("/control/<cmd>")
def control(cmd: str):
    if cmd not in _MENSAJES:
        return respuesta(False, "Orden desconocida"), 400
    try:
        music.control(cmd)
        return respuesta(True, mensaje_control(cmd))
    except Exception:
        log.exception("Error en control %s", cmd)
        return respuesta(False, "Algo ha fallado")


@app.get("/estado")
def estado():
    return respuesta(True, "")


@app.get("/")
def inicio():
    return ("Mando musical por voz funcionando. "
            "Prueba: curl -X POST http://ESTA-IP:8080/texto -d 'pon la de frozen'\n")


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=int(cfg("PORT", "8080")), threaded=True)
