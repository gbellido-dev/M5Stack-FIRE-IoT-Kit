"""Entender lo que piden las niñas: audio -> {accion, busqueda, mensaje}.

Dos "cerebros":
  - GeminiBrain: manda el audio a Gemini (clave gratuita de Google AI Studio),
    que transcribe y entiende en un solo paso.
  - LocalBrain: transcribe en la propia Raspberry con faster-whisper y
    entiende con reglas sencillas en español.
"""
from __future__ import annotations

import io
import json
import logging
import re
import unicodedata
import wave
from dataclasses import dataclass

log = logging.getLogger(__name__)

ACCIONES = {
    "poner", "pausa", "seguir", "parar", "siguiente", "anterior",
    "subir_volumen", "bajar_volumen", "otra", "nada",
}


@dataclass
class Intent:
    accion: str
    busqueda: str = ""
    mensaje: str = ""
    oido: str = ""  # lo que se ha entendido (transcripción), para depurar


def fold(text: str) -> str:
    """Quita tildes y eñes: la fuente de la pantalla del FIRE solo tiene ASCII."""
    text = text.replace("ñ", "n").replace("Ñ", "N")
    text = unicodedata.normalize("NFKD", text)
    return "".join(c for c in text if not unicodedata.combining(c) and ord(c) < 128)


# ---------------------------------------------------------------------------
#  Reglas en español (modo local, y respaldo si Gemini falla)
# ---------------------------------------------------------------------------
_ORDENES = [
    # "Esa no": la que suena no es la que querían -> otro resultado de la misma búsqueda
    ("otra", r"\b(esa no|esta no|no es esa|no es esta|no era esa|ez da hori|hori ez)\b"),
    ("subir_volumen", r"\b(sube|subir|subelo|mas alto|mas fuerte|mas volumen)\b"),
    ("bajar_volumen", r"\b(baja|bajar|bajalo|mas bajo|mas flojo|menos volumen)\b"),
    ("siguiente", r"\b(siguiente|pasa|salta|otra cancion|cambia|cambiala|hurrengoa)\b"),
    ("anterior", r"\b(anterior|la de antes|vuelve atras)\b"),
    ("seguir", r"\b(sigue|seguir|continua|reanuda|play|dale)\b"),
    ("pausa", r"\b(pausa|para|parar|stop|calla|callate|silencio|quita|gelditu|isildu)\b"),
]

_PREFIJOS = r"""
    ^(?:
        oye|hola|eh|porfa|por\s+favor|
        (?:me\s+)?pones?(?:me)?|ponme|pon|quiero|queremos|
        (?:oir|escuchar)|reproduce|toca|canta|
        (?:la|una|el|un)\s+(?:cancion|musica|tema|video)|
        cancion|musica|
        (?:la|una|algo|otra)\s+de|las?\s+de|de|
        la|el|una|un|algo
    )\b\s*
"""
_PREFIJOS_RE = re.compile(_PREFIJOS, re.VERBOSE)
_COLETILLAS_RE = re.compile(r"\s*\b(por\s+favor|porfa|porfavor|gracias)\b\s*$")


def _normalizar(texto: str) -> str:
    t = fold(texto.lower())
    t = re.sub(r"[^\w\s]", " ", t)
    return re.sub(r"\s+", " ", t).strip()


def entender_texto(texto: str) -> Intent:
    """Convierte una frase ya transcrita en una orden."""
    t = _normalizar(texto)
    if not t:
        return Intent("nada", mensaje="No te he oido", oido=texto)

    # Frases cortas tipo "para", "siguiente", "sube" -> órdenes de control
    if len(t.split()) <= 4:
        for accion, patron in _ORDENES:
            if re.search(patron, t):
                return Intent(accion, oido=texto)

    # Si no, es una petición de canción: quitar "pon", "la de", etc.
    q = t
    for _ in range(6):
        nuevo = _PREFIJOS_RE.sub("", q).strip()
        if nuevo == q:
            break
        q = nuevo
    q = _COLETILLAS_RE.sub("", q).strip()

    if len(q) < 2:
        return Intent("nada", mensaje="Que cancion quieres?", oido=texto)
    return Intent("poner", busqueda=q, mensaje="Marchando!", oido=texto)


# ---------------------------------------------------------------------------
#  Cerebros
# ---------------------------------------------------------------------------
class LocalBrain:
    def __init__(self, model_size: str = "base"):
        from faster_whisper import WhisperModel  # import perezoso: dependencia opcional

        log.info("Cargando Whisper '%s' (la primera vez se descarga)...", model_size)
        self.model = WhisperModel(model_size, device="cpu", compute_type="int8")

    @staticmethod
    def _wav_a_numpy(wav_bytes: bytes):
        """WAV PCM 16 bits -> float32 mono a 16 kHz (lo que espera Whisper).

        Se decodifica aquí para no depender de PyAV, que a veces no casa
        con la versión de faster-whisper instalada.
        """
        import numpy as np

        with wave.open(io.BytesIO(wav_bytes)) as w:
            rate, canales = w.getframerate(), w.getnchannels()
            datos = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)
        audio = datos.astype(np.float32) / 32768.0
        if canales > 1:
            audio = audio.reshape(-1, canales).mean(axis=1)
        if rate != 16000:  # remuestreo lineal sencillo
            n = int(len(audio) * 16000 / rate)
            audio = np.interp(np.linspace(0, len(audio) - 1, n), np.arange(len(audio)), audio)
        return audio.astype(np.float32)

    def transcribir(self, wav_bytes: bytes) -> str:
        segments, _ = self.model.transcribe(
            self._wav_a_numpy(wav_bytes), language="es", beam_size=1, vad_filter=True,
            initial_prompt="Pon la canción de Frozen. Pon la de Encanto. Siguiente. Para.",
        )
        return " ".join(s.text for s in segments).strip()

    def entender(self, wav_bytes: bytes) -> Intent:
        return entender_texto(self.transcribir(wav_bytes))


_PROMPT_GEMINI = """\
Eres el ayudante musical de una casa del País Vasco. Unas niñas te hablan
para pedir canciones que se pondrán en el hilo musical buscándolas en
YouTube. En casa se habla castellano y euskera: pueden pedir en cualquiera
de los dos, o mezclarlos ("pon la de Pirritx eta Porrotx").

Escucha el audio y responde SOLO con un JSON con estas claves:
  "oido":     transcripción literal de lo que han dicho, en el idioma en
              que lo han dicho (no la traduzcas)
  "accion":   una de: poner, pausa, seguir, parar, siguiente, anterior,
              subir_volumen, bajar_volumen, otra, nada
  "busqueda": si accion es "poner", la mejor búsqueda para YouTube: título
              de la canción y, si lo sabes, artista o película. En el idioma
              en que la conocen: canciones vascas o pedidas en euskera
              (Pirritx eta Porrotx, Txirri Mirri eta Txiribiton, Gozategi,
              Izaro...), en euskera; canciones infantiles o de película
              pedidas en castellano, añade "castellano". Si no, "".
  "mensaje":  frase muy corta y alegre para la pantalla (máx. 22 letras, sin
              tildes), p. ej. "Marchando Frozen!".

Reglas:
- Entiende cómo hablan las niñas: "la de la reina del hielo que canta"
  -> "Suéltalo Frozen castellano".
- "otra": cuando dicen que la canción que suena NO es la que querían
  ("esa no", "no es esa", "ez da hori", "hori ez"). No es lo mismo que
  "siguiente" ("pasa", "la siguiente", "hurrengoa"), que pasa de canción.
- NO adivines. Si no estás seguro de qué canción piden (palabras sin
  sentido, audio confuso, un nombre que no reconoces), usa accion "nada" y
  mensaje "Repitelo, porfa!". Es mejor preguntar que poner otra cosa.
- Si piden algo no apropiado para niñas, usa accion "nada" y un mensaje
  amable como "Esa no, elige otra!".
- Si no hay voz, accion "nada" y mensaje "No te he oido".
"""

_PROMPT_ELEGIR = """\
Unas niñas han pedido una canción para el hilo musical de casa (se habla
castellano y euskera).
Lo que han dicho: "{pedido}"
Búsqueda hecha en YouTube: "{busqueda}"

Resultados:
{lista}

Elige los resultados que sirven y ordénalos del mejor al peor:
- Si piden una canción concreta, solo esa canción. Prefiere la versión
  original u oficial (canal del artista, "- Topic", VEVO, la película), en
  el idioma en que la pidieron.
- Si piden un artista, grupo o disco ("Pirritx eta Porrotx", "Izaro"), vale
  cualquier canción suya: primero las oficiales y más conocidas.
- Si piden algo genérico ("una de piratas"), vale cualquier canción
  infantil que encaje.
- Solo canciones: descarta lo que no es música (making-of, "cómo se hizo",
  entrevistas, tutoriales, reacciones, noticias) y, salvo que lo pidan,
  karaoke, versiones y recopilaciones.
- Si dudas de si un resultado sirve, ponlo al final en vez de descartarlo.
Si ninguno sirve, devuelve una lista vacía.

Responde SOLO con un JSON: {{"orden": [índices]}}
"""


def _mmss(segundos) -> str:
    s = int(segundos or 0)
    return f"{s // 60}:{s % 60:02d}" if s else "?"


class GeminiBrain:
    def __init__(self, api_key: str, model: str, respaldo: LocalBrain | None = None):
        from google import genai

        self.client = genai.Client(api_key=api_key)
        self.model = model
        self.respaldo = respaldo

    def entender(self, wav_bytes: bytes) -> Intent:
        from google.genai import types

        try:
            resp = self.client.models.generate_content(
                model=self.model,
                contents=[
                    types.Part.from_bytes(data=wav_bytes, mime_type="audio/wav"),
                    _PROMPT_GEMINI,
                ],
                config=types.GenerateContentConfig(
                    response_mime_type="application/json", temperature=0.2,
                ),
            )
            data = json.loads(resp.text)
            accion = data.get("accion", "nada")
            if accion not in ACCIONES:
                accion = "nada"
            return Intent(
                accion=accion,
                busqueda=str(data.get("busqueda", "")).strip(),
                mensaje=str(data.get("mensaje", "")).strip(),
                oido=str(data.get("oido", "")).strip(),
            )
        except Exception as e:  # sin internet, cuota agotada, etc.
            log.warning("Gemini ha fallado: %s", e)
            if self.respaldo:
                return self.respaldo.entender(wav_bytes)
            return Intent("nada", mensaje="Mi cerebro no responde", oido="")

    def elegir(self, pedido: str, busqueda: str, candidatos: list[dict]) -> list[int]:
        """Índices de los candidatos que son la canción pedida, del mejor al peor.
        Si Gemini falla, el orden de YouTube."""
        from google.genai import types

        lista = "\n".join(
            f"{i}. {c['title']} | canal: {c.get('channel') or '?'} | {_mmss(c.get('duration'))}"
            for i, c in enumerate(candidatos)
        )
        prompt = _PROMPT_ELEGIR.format(pedido=pedido or busqueda, busqueda=busqueda, lista=lista)
        try:
            resp = self.client.models.generate_content(
                model=self.model, contents=[prompt],
                config=types.GenerateContentConfig(
                    response_mime_type="application/json", temperature=0.0,
                ),
            )
            orden = json.loads(resp.text).get("orden", [])
            orden = [int(i) for i in orden if str(i).lstrip("-").isdigit()]
            log.info("Gemini elige %s de %d resultados para %r", orden, len(candidatos), busqueda)
            return orden
        except Exception as e:
            log.warning("Gemini no ha podido elegir: %s", e)
            return list(range(len(candidatos)))


def duracion_wav(wav_bytes: bytes) -> float:
    with wave.open(io.BytesIO(wav_bytes)) as w:
        return w.getnframes() / float(w.getframerate())
