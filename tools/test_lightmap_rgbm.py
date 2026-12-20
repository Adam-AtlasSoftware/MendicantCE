"""A mod's RGBM lightmap pages (xgpu.h XGPU_TEXTURE_MODES_LIGHTMAP_RGBM, docs/mods.md "encoding rgbm"): the
structure's lightmap pass decodes its page in texture 2 (its colour times its alpha times the range), holds it at
white, or past it at the lights' white into display.hdr's half floats with its combiners unclamped above, and adds
the dynamic lights to the part of its light up to white; its plain twin, and the bit on a stage that is no page (a
cube map), are as before. Checked in the emitter's SPIR-V (tools/spirv_corpus's lightmap-rgbm variants), valid for
Vulkan 1.1. No GPU, display or game data is needed."""

import shutil
import struct
import subprocess

import pytest

from test_model_highlights import corpus

OP_TYPE_FLOAT, OP_CONSTANT, OP_FADD, OP_FMUL, OP_FDIV, OP_EXT_INST = 22, 43, 129, 133, 136, 12
GLSL_FMIN, GLSL_FCLAMP = 37, 43
RANGE = 4.0
LIGHTS_WHITE_VALUE = 2.57333
UNCLAMPED = 65504.0


def instructions(path):
    data = path.read_bytes()
    words = struct.unpack(f"<{len(data) // 4}I", data)
    index = 5
    while index < len(words):
        count = max(words[index] >> 16, 1)
        yield words[index] & 0xFFFF, words[index + 1:index + count]
        index += count


def module(path):
    """the module's float constants (id: value) and its instructions"""
    floats, constants, listed = set(), {}, list(instructions(path))
    for opcode, operands in listed:
        if opcode == OP_TYPE_FLOAT and operands[1] == 32:
            floats.add(operands[0])
    for opcode, operands in listed:
        if opcode == OP_CONSTANT and operands[0] in floats:
            constants[operands[1]] = struct.unpack("<f", struct.pack("<I", operands[2]))[0]
    return constants, listed


def near(value, wanted):
    return abs(value - wanted) <= 1e-4 * max(1.0, abs(wanted))


def uses(path, opcode, value):
    """how many instructions of the opcode take the float constant `value` as an operand"""
    constants, listed = module(path)
    ids = {i for i, v in constants.items() if near(v, value)}
    return sum(1 for op, operands in listed if op == opcode and ids & set(operands[2:]))


def has_constant(path, value):
    return any(near(v, value) for v in module(path)[0].values())


def glsl_count(path, instruction):
    return sum(1 for op, operands in module(path)[1] if op == OP_EXT_INST and operands[3] == instruction)


@pytest.fixture(scope="module")
def variants(tmp_path_factory):
    out, files = corpus(tmp_path_factory.mktemp("rgbm"), "spirv_corpus")
    return out, files


def path_of(variants, index):
    out, files = variants
    return out / f"{files[f'lightmap-rgbm{index}']}.spv"


def test_decoded(variants):
    """the page's colour times its alpha times the range, in each RGBM variant; never in its plain twin"""
    for rgbm, plain in ((0, 1), (2, 3), (4, 5)):
        assert path_of(variants, rgbm).read_bytes() != path_of(variants, plain).read_bytes()
        assert uses(path_of(variants, rgbm), OP_FMUL, RANGE) == uses(path_of(variants, plain), OP_FMUL, RANGE) + 1, rgbm


def test_held(variants):
    """held at white without display.hdr's lights' tag, at the lights' white with it (its brightest channel the
    ceiling: the ceiling over it)"""
    assert uses(path_of(variants, 0), OP_FDIV, 1.0)
    assert not uses(path_of(variants, 0), OP_FDIV, LIGHTS_WHITE_VALUE)
    assert uses(path_of(variants, 2), OP_FDIV, LIGHTS_WHITE_VALUE)
    assert uses(path_of(variants, 4), OP_FDIV, LIGHTS_WHITE_VALUE)
    assert not uses(path_of(variants, 3), OP_FDIV, LIGHTS_WHITE_VALUE)


def test_unclamped_past_white(variants):
    """the combiners' colour unclamped above only past white (a half float's largest), not held at white, nor plain;
    unclamped as a screen effect's pass is, its stages' outputs and the final combiner's inputs alike (its clamps
    the unclamped pass's: the pixel's colour held at the lights' white with its hue, no clamp; its values checked
    in test_lightmap_rgbm_light.py)"""
    assert has_constant(path_of(variants, 2), UNCLAMPED)
    assert has_constant(path_of(variants, 4), UNCLAMPED)
    for index in (0, 1, 3, 5):
        assert not has_constant(path_of(variants, index), UNCLAMPED), index
    assert glsl_count(path_of(variants, 2), GLSL_FCLAMP) == glsl_count(path_of(variants, 8), GLSL_FCLAMP)


def count(path, opcode):
    return sum(1 for op, _ in module(path)[1] if op == opcode)


def test_lights_add_the_light_past_white(variants):
    """the dynamic lights over a base past white: its part past white added after their shoulder (an add more than
    the page's decoding alone makes)"""
    assert count(path_of(variants, 4), OP_FADD) - count(path_of(variants, 5), OP_FADD) == \
        count(path_of(variants, 2), OP_FADD) - count(path_of(variants, 3), OP_FADD) + 1


def test_dynamic_lights_over_light_past_white(variants):
    """with the dynamic lights, the base past white kept: its part up to white under their shoulder (a min more);
    none of it without the lights"""
    assert glsl_count(path_of(variants, 4), GLSL_FMIN) == glsl_count(path_of(variants, 5), GLSL_FMIN) + 1
    assert glsl_count(path_of(variants, 2), GLSL_FMIN) == glsl_count(path_of(variants, 3), GLSL_FMIN)


def test_not_a_page(variants):
    """the bit on a cube map's stage: the plain module, byte for byte (the negative control)"""
    assert path_of(variants, 6).read_bytes() == path_of(variants, 7).read_bytes()


def test_valid(variants):
    validator = shutil.which("spirv-val")
    if not validator:
        pytest.skip("needs spirv-val (SPIRV-Tools)")
    for index in range(9):
        subprocess.run([validator, "--target-env", "vulkan1.1", str(path_of(variants, index))], check=True)


DERIVE = r"""
#include "xgpu_manifest.h"
#include "xgpu_hdr.h"
#include <stdio.h>
#include <string.h>
/* the structure's lightmap pass into a target (HDR or not), its texture 2 an RGBM page or plain, blended or not:
the derived tag's XGPU_HDR_LIGHTS, a line each */
int main(void)
{
	int hdr, rgbm, blend, lights;

	for (hdr = 0; hdr < 2; hdr++)
		for (rgbm = 0; rgbm < 2; rgbm++)
			for (blend = 0; blend < 2; blend++)
				for (lights = 0; lights < 2; lights++)
				{
					struct xgpu_draw_facts facts;
					struct xgpu_draw_derived derived;

					memset(&facts, 0, sizeof(facts));
					facts.color = 1;
					facts.samples = 1;
					facts.hdr_target = hdr;
					facts.environment = 1;
					facts.lightmap_stage = 1;
					facts.lightmap_rgbm = rgbm;
					facts.blend = blend;
					facts.lights_active = lights;
					facts.packed_attributes = 0xe;
					xgpu_draw_derive(&facts, 0, &derived);
					printf("%d %d %d %d %d\n", hdr, rgbm, blend, lights, (derived.hdr & XGPU_HDR_LIGHTS) != 0);
				}
	return 0;
}
"""


def test_derived_past_white(tmp_path):
    """the lightmap pass's light past white (XGPU_HDR_LIGHTS) where its page is RGBM and its target HDR, opaque, the
    dynamic lights or not; with a plain page only where the dynamic lights light it, as before; never in SDR"""
    from test_render_manifest import compile_reader
    source = tmp_path / "derive.c"
    source.write_text(DERIVE)
    binary = compile_reader(tmp_path, source, tmp_path / "derive")
    rows = [tuple(map(int, line.split())) for line in
            subprocess.run([str(binary)], capture_output=True, text=True, check=True).stdout.splitlines()]
    assert len(rows) == 16
    for hdr, rgbm, blend, lights, past in rows:
        assert past == (hdr and ((rgbm and not blend) or lights)), (hdr, rgbm, blend, lights, past)
