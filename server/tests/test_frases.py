"""Pruebas de las frases habladas, sin ffmpeg ni internet (se simulan)."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import frases  # noqa: E402
from frases import FRASES, Frases  # noqa: E402


def _ffmpeg_falso(llamadas):
    def run(cmd, **kw):
        llamadas.append(cmd)
        Path(cmd[-1]).write_bytes(b"RIFF" + Path(cmd[cmd.index("-i") + 1]).read_bytes())
    return run


def test_grabacion_propia_y_cache(tmp_path, monkeypatch):
    llamadas = []
    monkeypatch.setattr(frases.subprocess, "run", _ffmpeg_falso(llamadas))
    (tmp_path / "prest.wav").write_bytes(b"mi-voz")
    f = Frases(tmp_path)
    assert f.wav("prest") == b"RIFFmi-voz"
    assert f.wav("prest") == b"RIFFmi-voz"
    assert len(llamadas) == 1  # la segunda vez sale de la caché


def test_texto_con_gtts(tmp_path, monkeypatch):
    llamadas, textos = [], []

    class GTTSFalso:
        def __init__(self, texto, lang):
            textos.append((texto, lang))

        def save(self, ruta):
            Path(ruta).write_bytes(b"mp3")

    monkeypatch.setattr(frases.subprocess, "run", _ffmpeg_falso(llamadas))
    monkeypatch.setitem(sys.modules, "gtts", type(sys)("gtts"))
    sys.modules["gtts"].gTTS = GTTSFalso
    f = Frases(tmp_path)
    assert f.wav("hor_doa") == b"RIFFmp3"
    assert textos == [(FRASES["hor_doa"], "eu")]
    # Si cambia el texto, se regenera y se borra la versión vieja
    monkeypatch.setitem(FRASES, "hor_doa", "Hor dago!")
    f.wav("hor_doa")
    assert textos[-1] == ("Hor dago!", "eu")
    assert len(list((tmp_path / "cache").glob("hor_doa-*.wav"))) == 1


def test_ids_desconocidos_o_raros(tmp_path):
    f = Frases(tmp_path)
    assert f.wav("no_existe") is None
    assert f.wav("../config") is None


def test_ids_validos_para_el_firmware():
    # El firmware guarda el id en 16 caracteres y solo pide [a-z0-9_]
    for fid in FRASES:
        assert frases._ID.match(fid) and len(fid) < 16
    for fid in ("kaixo", "prest", "luzeago", "bila", "arazoa", "hor_doa", "ez_ulertu"):
        assert fid in FRASES
