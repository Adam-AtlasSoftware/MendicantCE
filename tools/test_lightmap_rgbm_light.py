"""A mod's RGBM lightmap page's light (xgpu.h XGPU_TEXTURE_MODES_LIGHTMAP_RGBM, docs/mods.md "encoding rgbm"), the
emitter's modules run on the CPU (tools/world_ao_light/spirv_run.py) for a texel and compared with the maths as
xgpu_spirv.c's comments give it: the page's colour times its alpha times the range, held at white with its hue in
any stage that reads a page, past white to the lights' white in the structure's lightmap pass drawn into
display.hdr's half floats, and the enhanced dynamic lights added to it with the sum held at the lights' white with
its hue. The modules are tools/spirv_corpus's lightmap-rgbm-* and lightmap-plain-*: the pixel is the texel through
combiner 0 plus v0. No GPU, display or game data is needed."""

import math
import sys
from pathlib import Path

import pytest

from test_model_highlights import corpus

sys.path.insert(0, str(Path(__file__).resolve().parent / "world_ao_light"))
import spirv_run  # noqa: E402

RANGE = 4.0
LIGHTS_WHITE = 8.0  # xgpu_hdr.h's XGPU_HDR_LIGHTS_WHITE (linear)
LIGHTS_WHITE_VALUE = 2.573330  # ... _VALUE, in the display's gamma
U_DYNAMIC_LIGHT_TINT = 28  # (xgpu_spirv.c's member: past U_COUNT's 27 and U_WORLD_AO)
GRID_Z = 16  # xgpu.h's XGPU_DYNAMIC_LIGHTS_GRID_Z
SHOULDER = 0.25  # (the lights' grid2.z: a light past white widened by it, dynamic_light_add_classic)


@pytest.fixture(scope="module")
def modules(tmp_path_factory):
    out, files = corpus(tmp_path_factory.mktemp("rgbm-light"), "spirv_corpus")

    def load(name):
        data = (out / f"{files[name]}.spv").read_bytes()
        return spirv_run.Module([int.from_bytes(data[at:at + 4], "little") for at in range(0, len(data), 4)])
    return load


def run(module, texel, v0=(0.0, 0.0, 0.0), light=None, stage=2, full=False):
    """the pixel's colour, the page's texel in the stage, v0 added; with a light of that colour (linear) right over
    the point, along its normal, lighting it fully"""
    def sample(name, place):
        if place is None:
            return [64, 64]
        if name == "dynamic_light_cells":
            # (the point's cell holds light 0; the clusters' row and the world's tree none)
            return [1 if light and place[2] < GRID_Z else 0, 0, 0, 0]
        if name == f"tex{stage}":
            return list(texel)
        return [0.5, 0.5, 1.0, 1.0]  # (texture 0: the flat bump)

    point = [10.0, 20.0, 30.0]
    inputs = {"xD0": list(v0) + [1.0], "xT0": [0.5, 0.5, 0.0, 1.0], "xT1": [0.5, 0.5, 0.0, 1.0],
              "xT2": [0.5, 0.5, 0.0, 1.0], "xWorldPosition": point + [1.0], "xWorldNormal": [0.0, 0.0, 1.0, 1.0],
              "xWorldTangent": [1.0, 0.0, 0.0, 1.0], "xWorldBinormal": [0.0, 1.0, 0.0, 1.0],
              "u": {U_DYNAMIC_LIGHT_TINT: [1.0, 1.0, 1.0, 1.0]}}
    if light:
        inputs["dynamic_lights"] = {0: [point + [0.0], [0.0, 0.0, 0.0, 0.0], [0.0, 0.0, SHOULDER, 0.0]],
                                    1: [[point[0], point[1], point[2] + 1e-4, 1.0]],
                                    2: [list(light) + [1.0]], 3: [[0.0, 0.0, 0.0, 0.0]]}
    result = spirv_run.run(module, inputs, sample)
    return result if full else result[:3]


def held(colour, ceiling):
    """the colour held at the ceiling with its hue (its brightest channel there where past it)"""
    brightest = max(colour)
    return [c * ceiling / max(brightest, ceiling) for c in colour]


def decoded(texel, ceiling):
    return held([c * texel[3] * RANGE for c in texel[:3]], ceiling)


def lights_added(base, light, past_white, hold=True):
    """dynamic_light_add_classic with display.hdr, as its comment gives it: the light added to the base under the
    shoulder in linear light, rolled off past white toward the lights' white; a base past white held at the lights'
    white with its hue, its part past white added after, the sum held at the lights' white with its hue"""
    base = held([max(c, 0.0) for c in base], LIGHTS_WHITE_VALUE) if past_white else [min(max(c, 0.0), 1.0) for c in base]
    brightest = max(light)
    light = [c + max(brightest - 1.0, 0.0) * SHOULDER for c in light]
    out = []
    for b, c in zip(base, light):
        had = b ** 2.2
        beyond = max(had - 1.0, 0.0)
        had = min(had, 1.0)
        room = max(1.0 - had, 1e-3)
        lit = had + room * (1.0 - math.exp(-c / room))
        lit += (LIGHTS_WHITE - 1.0) * (1.0 - math.exp(-max(had + c - 1.0, 0.0) / (LIGHTS_WHITE - 1.0)))
        out.append(lit + (beyond if past_white else 0.0))
    if past_white and hold:
        out = held(out, LIGHTS_WHITE)
    if not hold:
        return out
    out = [c ** (1.0 / 2.2) for c in out]
    return held(out, LIGHTS_WHITE_VALUE) if past_white else [min(c, LIGHTS_WHITE_VALUE) for c in out]


def close(found, wanted, tolerance=2e-4):
    return all(abs(f - w) <= tolerance * max(1.0, abs(w)) for f, w in zip(found, wanted))


TEXELS = [(0.5, 0.25, 0.125, 1.0), (0.9, 0.3, 0.1, 0.5), (0.75, 0.375, 0.1, 1.0), (1.0, 0.9, 0.2, 1.0),
          (0.1, 0.05, 0.025, 0.1)]


@pytest.mark.parametrize("texel", TEXELS)
def test_held_at_white(modules, texel):
    """without display.hdr: decoded and held at white with its hue; the plain twin's texel as it is"""
    assert close(run(modules("lightmap-rgbm-sdr"), texel), decoded(texel, 1.0)), texel
    assert close(run(modules("lightmap-plain-sdr"), texel), texel[:3]), texel


@pytest.mark.parametrize("texel", TEXELS)
def test_past_white(modules, texel):
    """into display.hdr's half floats: decoded and held at the lights' white with its hue, through the combiners
    unclamped; the plain twin as before (held at white)"""
    assert close(run(modules("lightmap-rgbm-hdr"), texel), decoded(texel, LIGHTS_WHITE_VALUE)), texel
    assert close(run(modules("lightmap-plain-hdr"), texel), texel[:3]), texel


def test_past_white_held_with_its_hue(modules):
    """the pass's colour past the lights' white (the page's light held there, v0 added after it): scaled down by its
    brightest channel, its hue kept, not clipped channel by channel"""
    texel, v0 = (0.6433325, 0.3216663, 0.0857777, 1.0), (0.5, 0.5, 0.5)
    base = [c + v for c, v in zip(decoded(texel, LIGHTS_WHITE_VALUE), v0)]
    found = run(modules("lightmap-rgbm-hdr"), texel, v0)
    assert close(found, held(base, LIGHTS_WHITE_VALUE)), (found, base)
    assert abs(found[1] - min(base[1], LIGHTS_WHITE_VALUE)) > 0.1


def test_dark_texels_kept(modules):
    """a dark texel's light as it is, never scaled up to the ceiling (the hold scales down only)"""
    texel = (0.1, 0.05, 0.025, 0.1)
    for name in ("lightmap-rgbm-sdr", "lightmap-rgbm-hdr"):
        assert close(run(modules(name), texel), [0.04, 0.02, 0.01]), name


@pytest.mark.parametrize("name,stage", [("lightmap-rgbm-stage1", 1), ("lightmap-rgbm-stage0", 0)])
def test_other_stages(modules, name, stage):
    """the specular lightmap's pass (texture 1) and the reflection mask's (texture 0): decoded too, and held at white
    with its hue though the draw's tag is the lights' (only the lightmap pass's texture 2 goes past white)"""
    for texel in TEXELS:
        assert close(run(modules(name), texel, stage=stage), decoded(texel, 1.0)), (name, texel)


# (base in the display's gamma as the page decodes it, the light's colour linear)
LIGHT_CASES = [
    ((0.5, 0.5, 0.5, 1.0), (0.0, 0.0, 0.0), (2.0, 2.0, 2.0)),            # base 2.0 + light 2
    ((0.5, 0.25, 0.125, 1.0), (0.0, 0.0, 0.0), (2.0, 2.0, 2.0)),         # (2, 1, 0.5) + light 2
    ((0.6433325, 0.6433325, 0.6433325, 1.0), (0.0, 0.0, 0.0), (5.0, 5.0, 5.0)),  # base 2.57 + light 5
    ((0.6433325, 0.3216663, 0.0857777, 1.0), (0.0, 0.0, 0.0), (5.0, 5.0, 5.0)),  # (2.57, 1.29, 0.34) + light 5
    ((0.6433325, 0.3216663, 0.0857777, 1.0), (0.5, 0.5, 0.5), (1.0, 0.5, 0.25)),  # a base past the page's hold
    ((0.2, 0.15, 0.1, 1.0), (0.0, 0.0, 0.0), (0.5, 0.25, 3.0)),          # under white, a blue light
]


@pytest.mark.parametrize("texel,v0,light", LIGHT_CASES)
def test_lights_over_light_past_white(modules, texel, v0, light):
    """the dynamic lights over a base past white: their light under the shoulder up to white and rolled off past
    it, the base's part past white added, the sum held at the lights' white with its hue (no channel clipped alone)"""
    base = [c + v for c, v in zip(decoded(texel, LIGHTS_WHITE_VALUE), v0)]
    found = run(modules("lightmap-rgbm-lit"), texel, v0, light)
    wanted = lights_added(base, light, True)
    assert close(found, wanted, 1e-3), (texel, v0, light, found, wanted)
    assert max(found) <= LIGHTS_WHITE_VALUE * (1.0 + 1e-5)


def test_lights_hold_keeps_the_hue(modules):
    """base 2.57 (coloured) + light 5: the sum past the lights' white is scaled, its channels' ratios kept in
    linear light; a channel clamped alone would differ"""
    texel, light = (0.6433325, 0.3216663, 0.0857777, 1.0), (5.0, 5.0, 5.0)
    found = [c ** 2.2 for c in run(modules("lightmap-rgbm-lit"), texel, (0.0, 0.0, 0.0), light)]
    unheld = lights_added(decoded(texel, LIGHTS_WHITE_VALUE), light, True, hold=False)
    assert max(unheld) > LIGHTS_WHITE * 1.3
    assert abs(max(found) - LIGHTS_WHITE) <= 1e-2
    clipped = [min(c, LIGHTS_WHITE) for c in unheld]
    assert all(abs(f / found[0] - u / unheld[0]) <= 1e-3 for f, u in zip(found, unheld)), (found, unheld)
    assert abs(found[1] / found[0] - clipped[1] / clipped[0]) > 0.05


@pytest.mark.parametrize("texel,v0,light", LIGHT_CASES)
def test_plain_lit_as_before(modules, texel, v0, light):
    """the plain page's pass with the dynamic lights: its base saturated, as upstream's (the negative control)"""
    base = [min(c, 1.0) + v for c, v in zip(texel[:3], v0)]
    found = run(modules("lightmap-plain-lit"), texel, v0, light)
    assert close(found, lights_added(base, light, False), 1e-3), (texel, light, found)


@pytest.mark.parametrize("texel", TEXELS)
def test_alpha_is_one(modules, texel):
    """the decoded texel's alpha is 1 (the page's alpha is its multiplier, not the surface's opacity)"""
    for name in ("lightmap-rgbm-sdr", "lightmap-rgbm-hdr"):
        assert run(modules(name), texel, full=True)[3] == pytest.approx(1.0), (name, texel)
