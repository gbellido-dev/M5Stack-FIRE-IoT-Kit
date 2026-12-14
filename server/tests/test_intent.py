import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import pytest  # noqa: E402

from intent import entender_texto, fold  # noqa: E402


@pytest.mark.parametrize("frase,busqueda", [
    ("Pon la de Frozen", "frozen"),
    ("¡Ponme la canción de Encanto, por favor!", "encanto"),
    ("Oye, quiero escuchar Baby Shark", "baby shark"),
    ("pon una de Taylor Swift", "taylor swift"),
    ("Reproduce Despacito", "despacito"),
    ("La de Vaiana", "vaiana"),
    ("Pon la de no se habla de Bruno", "no se habla de bruno"),
])
def test_peticiones_de_cancion(frase, busqueda):
    i = entender_texto(frase)
    assert i.accion == "poner"
    assert i.busqueda == busqueda


@pytest.mark.parametrize("frase,accion", [
    ("Para", "pausa"),
    ("¡Para la música!", "pausa"),
    ("Siguiente", "siguiente"),
    ("otra canción", "siguiente"),
    ("Sube el volumen", "subir_volumen"),
    ("más alto", "subir_volumen"),
    ("bájalo", "bajar_volumen"),
    ("sigue", "seguir"),
])
def test_ordenes(frase, accion):
    assert entender_texto(frase).accion == accion


def test_vacio():
    assert entender_texto("").accion == "nada"
    assert entender_texto("pon").accion == "nada"


def test_fold():
    assert fold("¡Canción de Señor Pingüino!") == "Cancion de Senor Pinguino!"
