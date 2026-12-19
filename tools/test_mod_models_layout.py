"""A mod model's parts are laid out within the mirror's segments (port/linux/game/mod_models_layout.h): no part's
vertices or strip span two of the segments where they need not, and a model that fits one segment is laid out as
it was before, byte for byte (the negative control), built alone (port/linux/tests/mod_models_layout_test.c); and
mod_models.c must lay its geometry out with it. No GPU or game data."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
MODELS = ROOT / "port" / "linux" / "game" / "mod_models.c"


def test_layout(tmp_path):
    cc = shutil.which("clang") or shutil.which("cc")
    if not cc:
        pytest.skip("needs a C compiler")
    binary = tmp_path / "mod_models_layout_test"
    subprocess.run([cc, "-std=gnu89", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    str(ROOT / "port/linux/tests/mod_models_layout_test.c"), "-o", str(binary)], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    assert run.returncode == 0, run.stdout + run.stderr
    assert "mod_models_layout_test: ok" in run.stdout


def test_models_use_the_layout():
    text = MODELS.read_text()
    start = text.index("static boolean geometries_make(")
    body = text[start:text.index("static struct mod_model *mod_model_new(", start)]
    assert '#include "mod_models_layout.h"' in text
    assert "mod_models_layout(" in body
    assert "geometry_allocate(made->geometry_size, alignment," in body
    # every part's vertices and strip are put where the layout says
    assert "made->geometry + vertex_offsets[first + part_index]" in body
    assert "made->geometry + strip_offsets[first + part_index]" in body
