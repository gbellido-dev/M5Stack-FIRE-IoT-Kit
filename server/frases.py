"""Frases habladas del ayudante (en euskera), que el FIRE dice por su altavoz.

Cada frase se convierte en un WAV de 16 kHz mono que el FIRE descarga al
arrancar y guarda en su PSRAM. Para cada una:

  1. Si existe server/frases/<id>.wav (o .mp3, .ogg, .m4a), se usa esa
     grabación: así podéis grabarlas con vuestra propia voz.
  2. Si no, se genera con la voz de Google Translate (gTTS) a partir del texto
     de FRASES, y se guarda en server/frases/cache/ para no repetirlo.

Para cambiar un texto basta con editarlo aquí y reiniciar el servicio: el
nombre del archivo en caché incluye el texto, así que se regenera solo.
"""
from __future__ import annotations

import hashlib
import logging
import re
import subprocess
import tempfile
import threading
from pathlib import Path

log = logging.getLogger("moode-voz")

# id -> texto. Los id son los que usa el firmware (no los cambies sin cambiarlo allí).
FRASES: dict[str, str] = {
    "kaixo":      "Kaixo! Eskatu abesti bat.",              # al encender
    "prest":      "Prest nago!",                            # al pulsar A, antes de escuchar
    "luzeago":    "Mantendu botoia sakatuta hitz egiteko.",  # pulsación demasiado corta
    "bila":       "Ados, bila nabil.",                      # tras soltar A, mientras piensa
    "hor_doa":    "Hor doa!",                               # canción encontrada
    "beste_bat":  "Ados, beste bat!",                       # "esa no": prueba otro resultado
    "ados":       "Ados!",                                  # orden hecha (más alto, pausa...)
    "hurrengoa":  "Hurrengoa!",                             # botón C / "siguiente"
    "ez_ulertu":  "Ez dut ulertu. Berriro?",                # no ha entendido la frase
    "ez_aurkitu": "Ez dut aurkitu. Beste bat?",             # no encuentra la canción
    "arazoa":     "Arazo bat dago.",                        # algo ha fallado
}

_ID = re.compile(r"^[a-z0-9_]+$")
_EXT = (".wav", ".mp3", ".ogg", ".m4a")


class Frases:
    def __init__(self, carpeta: Path, idioma: str = "eu"):
        self.carpeta = carpeta
        self.cache = carpeta / "cache"
        self.idioma = idioma
        self._lock = threading.Lock()

    def ids(self) -> list[str]:
        return list(FRASES)

    def _propia(self, fid: str) -> Path | None:
        for ext in _EXT:
            p = self.carpeta / f"{fid}{ext}"
            if p.exists():
                return p
        return None

    def _destino(self, fid: str, origen: str) -> Path:
        h = hashlib.sha1(f"{self.idioma}|{origen}".encode()).hexdigest()[:10]
        return self.cache / f"{fid}-{h}.wav"

    def wav(self, fid: str) -> bytes | None:
        """WAV de 16 kHz mono 16 bits de la frase, o None si no existe o falla."""
        if fid not in FRASES or not _ID.match(fid):
            return None
        propia = self._propia(fid)
        origen = f"{propia.name}:{propia.stat().st_mtime_ns}" if propia else FRASES[fid]
        destino = self._destino(fid, origen)
        with self._lock:
            if not destino.exists():
                try:
                    self._generar(fid, propia, destino)
                except Exception as e:
                    log.warning("No puedo preparar la frase %s: %s", fid, e)
                    return None
        return destino.read_bytes()

    def _generar(self, fid: str, propia: Path | None, destino: Path) -> None:
        self.cache.mkdir(parents=True, exist_ok=True)
        for viejo in self.cache.glob(f"{fid}-*.wav"):  # versiones anteriores
            viejo.unlink(missing_ok=True)
        with tempfile.TemporaryDirectory() as tmp:
            if propia:
                entrada = propia
            else:
                from gtts import gTTS  # solo hace falta si no hay grabación propia
                entrada = Path(tmp) / "tts.mp3"
                gTTS(FRASES[fid], lang=self.idioma).save(str(entrada))
            # 16 kHz mono, sin silencio al principio y con volumen igualado:
            # el altavoz del FIRE es pequeño y así todas suenan parecido
            subprocess.run(
                ["ffmpeg", "-nostdin", "-loglevel", "error", "-y", "-i", str(entrada),
                 "-af", "silenceremove=start_periods=1:start_threshold=-50dB,loudnorm=I=-14:TP=-1",
                 "-ac", "1", "-ar", "16000", "-sample_fmt", "s16", str(destino)],
                check=True, timeout=60,
            )
        log.info("Frase %s lista (%s)", fid, "grabación propia" if propia else "gTTS")

    def preparar_todas(self) -> None:
        """Genera en segundo plano las que falten, para que el FIRE no espere."""
        def run():
            for fid in FRASES:
                self.wav(fid)
        threading.Thread(target=run, daemon=True).start()
