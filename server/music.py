"""Buscar en YouTube y reproducir en moOde (a través de su MPD)."""
from __future__ import annotations

import logging
import re
import threading
import time
from pathlib import Path
from urllib.parse import quote

import requests
from mpd import MPDClient

log = logging.getLogger(__name__)


class Music:
    def __init__(self, music_root: str, subdir: str, max_minutes: int,
                 mpd_host: str, mpd_port: int, moode_url: str, bloqueadas: list[str]):
        self.music_root = Path(music_root)
        self.subdir = subdir.strip("/")
        self.dir = self.music_root / self.subdir
        self.dir.mkdir(parents=True, exist_ok=True)
        self.max_seconds = max_minutes * 60
        self.mpd_host, self.mpd_port = mpd_host, mpd_port
        self.moode_url = moode_url.rstrip("/")
        self.bloqueadas = [b.strip().lower() for b in bloqueadas if b.strip()]
        self._lock = threading.Lock()
        self._pendientes: list[dict] = []  # candidatos de la última búsqueda, por si "esa no"

    # ------------------------------------------------------------------ MPD
    def _mpd(self) -> MPDClient:
        c = MPDClient()
        c.timeout = 10
        c.connect(self.mpd_host, self.mpd_port)
        return c

    def _with_mpd(self, fn):
        with self._lock:
            c = self._mpd()
            try:
                return fn(c)
            finally:
                try:
                    c.close()
                    c.disconnect()
                except Exception:
                    pass

    # -------------------------------------------------------------- YouTube
    def _bloqueada(self, texto: str) -> bool:
        t = texto.lower()
        return any(b in t for b in self.bloqueadas)

    def buscar(self, query: str) -> list[dict]:
        """Vídeos apropiados entre los 8 primeros: [{id, title, channel, duration}]."""
        import yt_dlp

        if self._bloqueada(query):
            return []
        opts = {"quiet": True, "no_warnings": True, "extract_flat": True, "skip_download": True}
        with yt_dlp.YoutubeDL(opts) as ydl:
            info = ydl.extract_info(f"ytsearch8:{query}", download=False)
        candidatos = []
        for e in info.get("entries") or []:
            dur = e.get("duration") or 0
            title = e.get("title") or ""
            if not e.get("id") or e.get("live_status") in ("is_live", "is_upcoming"):
                continue
            if dur and (dur < 30 or dur > self.max_seconds):
                continue
            if self._bloqueada(title):
                continue
            candidatos.append({
                "id": e["id"], "title": title, "duration": dur,
                "channel": e.get("channel") or e.get("uploader") or "",
            })
        return candidatos

    def descargar(self, video: dict) -> Path:
        """Descarga el audio (o lo reutiliza si ya se pidió antes)."""
        import yt_dlp

        vid = video["id"]
        existentes = [p for p in self.dir.glob(f"*[[]{vid}[]].*") if not p.name.endswith(".part")]
        if existentes:
            return existentes[0]
        opts = {
            "quiet": True, "no_warnings": True,
            "format": "bestaudio[ext=m4a]/bestaudio",
            "outtmpl": str(self.dir / "%(title).80B [%(id)s].%(ext)s"),
            "windowsfilenames": True,
            "noplaylist": True,
        }
        with yt_dlp.YoutubeDL(opts) as ydl:
            info = ydl.extract_info(f"https://www.youtube.com/watch?v={vid}", download=True)
            return Path(ydl.prepare_filename(info))

    # --------------------------------------------------------- Reproducción
    def poner(self, query: str, ordenar=None, simular: bool = False) -> dict:
        """Busca y pone la canción. `ordenar(candidatos)` devuelve los índices
        de los que de verdad son la canción pedida, del mejor al peor (el
        cerebro los elige); sin él, el orden de YouTube. Los que no suenan se
        guardan por si dicen "esa no" (ver otra()).

        Con simular=True no descarga ni pone nada: dice qué pondría.
        """
        candidatos = self.buscar(query)
        orden = list(range(len(candidatos)))
        if candidatos and ordenar:
            try:
                orden = [i for i in ordenar(candidatos) if 0 <= i < len(candidatos)]
            except Exception:
                log.exception("No he podido ordenar los candidatos; uso el orden de YouTube")
        elegidos = [candidatos[i] for i in dict.fromkeys(orden)]
        log.info("YouTube: %s -> %s", query, [f"{v['title']} ({v['id']})" for v in elegidos[:3]])
        if not elegidos:
            return {"ok": False, "mensaje": "No la encuentro", "candidatos": []}
        if simular:
            return {"ok": True, "titulo": elegidos[0]["title"],
                    "candidatos": [v["title"] for v in elegidos]}
        with self._lock:
            self._pendientes = elegidos[1:]
        return self._reproducir(elegidos[0])

    def otra(self, simular: bool = False) -> dict:
        """"Esa no": pone el siguiente candidato de la última búsqueda."""
        with self._lock:
            pendientes = self._pendientes
            if not pendientes:
                return {"ok": False, "mensaje": "No tengo otra"}
            video = pendientes[0]
            if not simular:
                self._pendientes = pendientes[1:]
        log.info("Esa no -> %s (%s)", video["title"], video["id"])
        if simular:
            return {"ok": True, "titulo": video["title"]}
        return self._reproducir(video)

    def _reproducir(self, video: dict) -> dict:
        archivo = self.descargar(video)
        uri = f"{self.subdir}/{archivo.name}"

        def _play(c: MPDClient):
            # Actualizar la carpeta entera: si MPD aún no la conoce (primera
            # canción), un update del archivo suelto no lo encontraría.
            c.update(self.subdir)
            # Esperar a que MPD indexe el archivo nuevo
            song_id = None
            for _ in range(60):
                try:
                    song_id = c.addid(uri)
                    break
                except Exception:
                    time.sleep(0.5)
            if song_id is None:
                raise RuntimeError(f"MPD no encuentra {uri}")
            c.playid(song_id)

        self._with_mpd(_play)
        return {"ok": True, "titulo": video["title"]}

    def control(self, cmd: str) -> None:
        def _do(c: MPDClient):
            estado = c.status().get("state")
            if cmd == "pausa":  # botón B: alterna pausa / seguir
                if estado == "play":
                    c.pause(1)
                else:
                    c.play()
            elif cmd == "seguir":
                c.play()
            elif cmd == "parar":
                c.pause(1)
            elif cmd == "siguiente":
                c.next()
            elif cmd == "anterior":
                c.previous()

        if cmd in ("subir_volumen", "bajar_volumen"):
            self.volumen(+10 if cmd == "subir_volumen" else -10)
        else:
            self._with_mpd(_do)

    def volumen(self, delta: int) -> None:
        """Usa la API de moOde para que su interfaz quede sincronizada."""
        arg = f"-up {delta}" if delta > 0 else f"-dn {-delta}"
        try:
            r = requests.get(f"{self.moode_url}/command/?cmd={quote('set_volume ' + arg)}", timeout=5)
            r.raise_for_status()
        except Exception as e:
            log.warning("API de volumen de moOde falló (%s); uso MPD", e)

            def _vol(c: MPDClient):
                v = int(c.status().get("volume", 50))
                c.setvol(max(0, min(100, v + delta)))

            self._with_mpd(_vol)

    def estado(self) -> dict:
        def _st(c: MPDClient):
            st = c.status()
            song = c.currentsong()
            titulo = song.get("title") or song.get("name") or ""
            if not titulo and song.get("file"):
                titulo = Path(song["file"]).stem
                titulo = re.sub(r"\s*\[[\w-]{11}\]$", "", titulo)  # quitar [id] de YouTube
            return {"estado": st.get("state", "stop"), "titulo": titulo,
                    "volumen": st.get("volume")}

        return self._with_mpd(_st)
