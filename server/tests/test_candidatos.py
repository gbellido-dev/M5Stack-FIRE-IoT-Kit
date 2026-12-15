"""Elegir entre resultados de YouTube y "esa no", sin YouTube ni MPD (simulados)."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from intent import entender_texto  # noqa: E402
from music import Music  # noqa: E402

VIDEOS = [
    {"id": f"id{i}", "title": t, "channel": "c", "duration": 200}
    for i, t in enumerate(["Karaoke", "Oficial", "Version", "Reaccion"])
]


@pytest.fixture
def music(tmp_path, monkeypatch):
    m = Music(str(tmp_path), "YouTube", 10, "localhost", 6600, "http://localhost", [])
    puestos = []
    monkeypatch.setattr(m, "buscar", lambda q: list(VIDEOS))
    monkeypatch.setattr(m, "_reproducir", lambda v: puestos.append(v["id"]) or
                        {"ok": True, "titulo": v["title"]})
    m.puestos = puestos
    return m


def test_pone_el_que_elige_el_cerebro(music):
    r = music.poner("x", ordenar=lambda c: [1, 2])
    assert r == {"ok": True, "titulo": "Oficial"}
    assert music.puestos == ["id1"]


def test_esa_no_pone_el_siguiente_elegido_y_luego_se_acaba(music):
    music.poner("x", ordenar=lambda c: [1, 2])
    assert music.otra()["titulo"] == "Version"
    assert music.otra() == {"ok": False, "mensaje": "No tengo otra"}
    assert music.puestos == ["id1", "id2"]


def test_ninguno_es_la_cancion(music):
    assert music.poner("x", ordenar=lambda c: [])["ok"] is False
    assert music.puestos == []


def test_indices_raros_y_repetidos_se_ignoran(music):
    music.poner("x", ordenar=lambda c: [9, -1, 3, 3, 0])
    assert music.puestos == ["id3"]
    assert music.otra()["titulo"] == "Karaoke"
    assert music.otra()["ok"] is False


def test_si_el_cerebro_falla_orden_de_youtube(music):
    def falla(c):
        raise RuntimeError("sin internet")
    music.poner("x", ordenar=falla)
    assert music.puestos == ["id0"]


def test_simular_no_pone_nada(music):
    r = music.poner("x", ordenar=lambda c: [1, 0], simular=True)
    assert r["candidatos"] == ["Oficial", "Karaoke"]
    assert music.puestos == []


def test_sin_busqueda_previa_no_hay_otra(music):
    assert music.otra()["ok"] is False


@pytest.mark.parametrize("frase,accion", [
    ("esa no", "otra"),
    ("no es esa", "otra"),
    ("ez da hori", "otra"),
    ("otra cancion", "siguiente"),
    ("hurrengoa", "siguiente"),
    ("gelditu", "pausa"),
])
def test_ordenes_nuevas(frase, accion):
    assert entender_texto(frase).accion == accion


def test_esta_noche_no_es_esa_no():
    assert entender_texto("pon esta noche").accion == "poner"
