"""A mod's RGBM lightmap pages (xgpu.h XGPU_TEXTURE_MODES_LIGHTMAP_RGBM, docs/mods.md "encoding rgbm") between the
game and the renderer, each part's own code compiled and run with stand-ins for what it calls: the backend's word
that it reads them (xgpu_stream.h's XGPU_STREAM_HDR_*: Vulkan's host says so, Metal's does not); a pipeline's key's
bits into its pixel program (xgpu_vulkan_stream.c's pipeline_pixel_program); the key's bit into the draw's light past
white (xgpu_manifest.c's xgpu_manifest_derive); a page's encoding sent with its size to the ray-traced lighting
(world_rt_game.c's world_rt_source_lightmap_size, xgpu_vulkan_rt.c's xgpu_vulkan_rt_texture_facts), and lt2's anchor
decoding it (lt/lt2_still.glsl's lt2_still_lightmap_sample, compiled by glslangValidator and run on the CPU by
tools/world_ao_light/spirv_run.py). No GPU, display or game data is needed."""

import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import pytest

from test_render_manifest import SOURCE, standin

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools" / "world_ao_light"))
from harness import enum_with, function, mutated, read  # noqa: E402
import spirv_run  # noqa: E402

PROGRAM = r"""
#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_manifest.h"
#include "xgpu_hdr.h"
#include "xgpu_shader.h"
#include <stdio.h>
#include <string.h>

#include "decls.inc"

struct xgpu_backend_capabilities xgpu_backend_capabilities;

/* (the Vulkan host's stream: its device reads its colour attachments, or not) */
static struct
{
	struct
	{
		int color_read;
	} capabilities;
} stream;

/* (xgpu_vulkan_rt.c's: the lightmap pages' facts, and the hit table's words written) */
#define SCENE_TEXTURE_AT 1000u
static struct
{
	int ready;
	uint32_t *hit_words;
	uint32_t lightmap_sizes[SCENE_TEXTURE_SLOTS], lightmap_encodings[SCENE_TEXTURE_SLOTS];
} rt;
static uint32_t hit_words[SCENE_TEXTURE_AT + SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS];
static void rt_hit_write(uint32_t at, const uint32_t *words, uint32_t count)
{
	memcpy(hit_words + at, words, count * sizeof(*words));
}

/* (world_rt_game.c's: a bitmap tag's page, a mod's RGBM page or not) */
#define NONE (-1)
#define BITMAP_GROUP_TAG 0x6269746du
struct world_rt_source_map
{
	long bitmap;
	short index;
};
struct bitmap_data
{
	short width, height;
};
static struct bitmap_data page = { 64, 32 };
static long page_encoding;
static int tag_index_is_group(long tag, unsigned long group)
{
	return tag == 7 && group == BITMAP_GROUP_TAG;
}
static struct bitmap_data const *bitmap_group_try_and_get_bitmap(long tag, short index)
{
	return tag == 7 && index == 0 ? &page : NULL;
}
static long mod_bitmaps_lightmap_encoding(struct bitmap_data const *bitmap)
{
	return bitmap == &page ? page_encoding : 0;
}

#include "under_test.inc"

static int derived_past_white(int rgbm, int mode, int sampler, int environment, int hdr, int blend, int immediate)
{
	struct xgpu_manifest_draw draw, derived;
	struct xgpu_manifest_context context;
	struct xgpu_manifest_settings settings;

	memset(&draw, 0, sizeof(draw));
	memset(&context, 0, sizeof(context));
	memset(&settings, 0, sizeof(settings));
	draw.key.color_format = XGPU_FORMAT_BGRA8;
	draw.key.blend = (uint8_t)blend;
	draw.key.immediate = (uint8_t)immediate;
	draw.key.pixel.texture_modes = (uint32_t)mode << 10 | (rgbm ? XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2) : 0);
	draw.key.pixel.sampler_type[2] = (uint8_t)sampler;
	context.screen_colour = 1;
	context.environment = (uint8_t)environment;
	settings.samples = 1;
	settings.hdr = hdr;
	xgpu_manifest_derive(&draw, &context, &settings, 0, &derived);
	return (derived.key.pixel.hdr & XGPU_HDR_LIGHTS) != 0;
}

int main(void)
{
	static const unsigned int bytes[] = { 0, 1, 2, 3 };
	struct xgpu_stream_pipeline_define definition;
	struct xgpu_pixel_program program;
	struct world_rt_source_map map = { 7, 0 };
	uint32_t pairs[4];
	unsigned int index;

	/* the backend's word: hdr's bits read, Vulkan's and Metal's said */
	for (index = 0; index < 4; index++)
	{
		capabilities_hdr((uint8_t)bytes[index]);
		printf("read %u %d %d\n", bytes[index], xgpu_backend_capabilities.hdr, xgpu_backend_capabilities.lightmap_rgbm);
	}
	for (index = 0; index < 2; index++)
	{
		stream.capabilities.color_read = (int)index;
		capabilities_hdr(stream_hdr_capabilities());
		printf("vulkan %u %d %d\n", index, xgpu_backend_capabilities.hdr, xgpu_backend_capabilities.lightmap_rgbm);
	}
	capabilities_hdr((uint8_t)(METAL_HDR));
	printf("metal %d %d\n", xgpu_backend_capabilities.hdr, xgpu_backend_capabilities.lightmap_rgbm);

	/* a pipeline's key: its RGBM pages' stages into its pixel program */
	memset(&definition, 0, sizeof(definition));
	definition.key.pixel.texture_modes = XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2) | XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(0) |
		XGPU_TEXTURE_MODES_NORMAL_MAP;
	pipeline_pixel_program(&definition, &program);
	printf("program %u %lu\n", program.lightmap_rgbm, program.material_maps);
	definition.key.pixel.texture_modes = XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(1) | XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(3);
	pipeline_pixel_program(&definition, &program);
	printf("program %u %lu\n", program.lightmap_rgbm, program.material_maps);

	/* the key into the draw's light past white: the page's bit, a 2D lookup's PROJECT2D, the environment, HDR */
	printf("derive %d %d %d %d %d %d %d %d\n", derived_past_white(1, 1, _xgpu_sampler_2d, 1, 1, 0, 0),
		derived_past_white(0, 1, _xgpu_sampler_2d, 1, 1, 0, 0), derived_past_white(1, 3, _xgpu_sampler_2d, 1, 1, 0, 0),
		derived_past_white(1, 1, _xgpu_sampler_cube, 1, 1, 0, 0), derived_past_white(1, 1, _xgpu_sampler_2d, 0, 1, 0, 0),
		derived_past_white(1, 1, _xgpu_sampler_2d, 1, 0, 0, 0), derived_past_white(1, 1, _xgpu_sampler_2d, 1, 1, 1, 0),
		derived_past_white(1, 1, _xgpu_sampler_2d, 1, 1, 0, 1));

	/* a page's size with its encoding, into its slot's words */
	page_encoding = _mod_lightmap_encoding_rgbm;
	pairs[1] = (uint32_t)world_rt_source_lightmap_size(&map);
	page_encoding = _mod_lightmap_encoding_plain;
	pairs[3] = (uint32_t)world_rt_source_lightmap_size(&map);
	printf("size %#x %#x\n", pairs[1], pairs[3]);
	pairs[0] = 3;
	pairs[2] = 4;
	rt.ready = 1;
	rt.hit_words = hit_words;
	xgpu_vulkan_rt_texture_facts(pairs, 2);
	printf("facts %#x %u %#x %u\n", rt.lightmap_sizes[3], rt.lightmap_encodings[3], rt.lightmap_sizes[4],
		rt.lightmap_encodings[4]);
	printf("words %#x %u %#x %u\n", hit_words[SCENE_TEXTURE_AT + 3 * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE],
		hit_words[SCENE_TEXTURE_AT + 3 * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_ENCODING],
		hit_words[SCENE_TEXTURE_AT + 4 * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE],
		hit_words[SCENE_TEXTURE_AT + 4 * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_ENCODING]);
	return 0;
}
"""

WANTED = """read 0 0 0
read 1 1 0
read 2 0 1
read 3 1 1
vulkan 0 0 1
vulkan 1 1 1
metal 1 0
program 5 0
program 10 0
derive 1 0 0 0 0 0 0 0
size 0x80200040 0x200040
facts 0x200040 1 0x200040 0
words 0x200040 1 0x200040 0
"""

STREAM_ENCODE = "port/linux/src/xgpu_stream_encode.c"
VULKAN_STREAM = "port/linux/vulkan/xgpu_vulkan_stream.c"
VULKAN_RT = "port/linux/vulkan/xgpu_vulkan_rt.c"
WORLD_RT_GAME = "port/linux/game/world_rt_game.c"
MANIFEST = "xgpu_manifest.c"

CONTROLS = {
    # the backend's word read from display.hdr's bit (Metal's host would say it reads RGBM pages)
    "read-display-bit": (STREAM_ENCODE, "lightmap_rgbm = (hdr & XGPU_STREAM_HDR_LIGHTMAP_RGBM) != 0;",
                         "lightmap_rgbm = (hdr & XGPU_STREAM_HDR_DISPLAY) != 0;"),
    # Vulkan's host not saying it reads them
    "vulkan-silent": (VULKAN_STREAM, "XGPU_STREAM_HDR_DISPLAY : 0) | XGPU_STREAM_HDR_LIGHTMAP_RGBM);",
                      "XGPU_STREAM_HDR_DISPLAY : 0) | 0);"),
    # the key's bits not into the pixel program, or shifted
    "program-forgets": (VULKAN_STREAM, "\tpixel->lightmap_rgbm = xgpu_pixel_program_lightmap_rgbm(", "\t(void)("),
    "program-shifted": ("port/linux/src/xgpu_shader.h", "XGPU_TEXTURE_MODES_LIGHTMAP_RGBM_STAGES) >> 20))",
                        "XGPU_TEXTURE_MODES_LIGHTMAP_RGBM_STAGES) >> 21))"),
    # the derive's fact never set, or without its 2D lookup's guard, or past white without the environment
    "derive-blind": (MANIFEST, "facts.lightmap_rgbm = xgpu_lightmap_rgbm_page(", "facts.lightmap_rgbm = 0 && xgpu_lightmap_rgbm_page("),
    "derive-unguarded": ("port/linux/src/xgpu.h", "return (texture_modes & XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2)) && ((texture_modes >> 10) & 0x1f) == 1 &&\n\t\tsampler_2 == _xgpu_sampler_2d;",
                         "return (texture_modes & XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2)) != 0;"),
    "derive-immediate": (MANIFEST, "facts->environment && !facts->blend && !facts->immediate)",
                        "facts->environment && !facts->blend)"),
    "derive-anywhere": (MANIFEST, "facts->lightmap_rgbm && facts->environment && !facts->blend",
                        "facts->lightmap_rgbm && !facts->blend"),
    # the page's encoding never sent, or not split from its size
    "size-plain": (WORLD_RT_GAME, "== _mod_lightmap_encoding_rgbm ? WORLD_RT_LIGHTMAP_RGBM : 0UL);",
                   "== _mod_lightmap_encoding_rgbm ? 0UL : 0UL);"),
    "facts-plain": (VULKAN_RT, "uint32_t encoding = size >> 31;", "uint32_t encoding = 0;"),
    "facts-unsplit": (VULKAN_RT, "\t\tsize &= 0x7FFFFFFFu;\n", "\n"),
}


def build(folder, fault=None):
    """the program, its parts the sources' (one with a fault), compiled with the manifest's reader's"""
    sources = {name: read(name) for name in (STREAM_ENCODE, VULKAN_STREAM, VULKAN_RT, WORLD_RT_GAME)}
    headers = {name: (SOURCE / name).read_text(encoding="latin-1") for name in ("xgpu_shader.h", "xgpu.h", MANIFEST)}
    if fault:
        name, before, after = fault
        if name in sources:
            sources[name] = mutated(sources[name], before, after)
        else:
            key = name.rsplit("/", 1)[-1]
            headers[key] = mutated(headers[key], before, after)
    records = read("port/linux/vulkan/lt/scene_records.glsl")
    decls = "".join(re.findall(r"^#define SCENE_TEXTURE_(?:SLOTS|WORDS|LIGHTMAP_SIZE|LIGHTMAP_ENCODING)\b[^\n]*\n",
                               records, re.M))
    decls += re.search(r"^#define WORLD_RT_LIGHTMAP_RGBM\b[^\n]*\n", read("port/linux/include/world_rt.h"), re.M).group(0)
    decls += enum_with(read("port/linux/game/mods.h"), "_mod_lightmap_encoding_rgbm") + "\n"
    metal = re.search(r"capabilities->hdr = ([^;]+);", read("port/macos/xgpu_metal_stream.m")).group(1)
    decls += f"#define METAL_HDR ({metal})\n"
    code = function(sources[STREAM_ENCODE], "capabilities_hdr") + "\n"
    code += "\n".join(function(sources[VULKAN_STREAM], name) for name in
                      ("stream_hdr_capabilities", "pixel_program_convert", "pipeline_pixel_program")) + "\n"
    code += function(sources[VULKAN_RT], "xgpu_vulkan_rt_texture_facts") + "\n"
    code += function(sources[WORLD_RT_GAME], "world_rt_source_lightmap_size") + "\n"
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "decls.inc").write_text(decls, encoding="latin-1")
    (folder / "under_test.inc").write_text(code, encoding="latin-1")
    (folder / "program.c").write_text(PROGRAM)
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        pytest.skip("no C compiler")
    # (the manifest's reader's sources and stand-ins, test_render_manifest.py's, with the program's headers)
    compiled = standin(folder / "standin")
    for name, text in headers.items():
        (folder / "standin" / name).write_text(text, encoding="latin-1")
    subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
                    "-DXGPU_MANIFEST_READER_ONLY", f"-I{folder / 'standin'}", f"-I{folder}", str(folder / "program.c"),
                    *map(str, compiled), "-o", str(folder / "program"), "-lm"], check=True)
    return folder / "program"


def output(binary):
    return subprocess.run([str(binary)], capture_output=True, text=True, check=True).stdout


def test_plumbing(tmp_path):
    """each part as its code gives it (WANTED: the backend's word read; Vulkan's says it reads RGBM pages, Metal's
    display.hdr alone; the key's stages 0 and 2 into the program's 1 << n; past white only for the page's bit, its
    2D lookup's PROJECT2D, the environment, an HDR target, opaque, not an immediate draw; the size's top bit the encoding, into its word)"""
    assert output(build(tmp_path)) == WANTED


@pytest.mark.parametrize("control", sorted(CONTROLS))
def test_plumbing_control(tmp_path, control):
    assert output(build(tmp_path, CONTROLS[control])) != WANTED


# ---------- the hit table's own words (xgpu_vulkan_rt.c's rt_hit_room)

HIT_PROGRAM = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decls.inc"

#define SCENE_TEXTURE_AT 1000u
#define RT_HIT_DATA (SCENE_TEXTURE_AT + SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS + 16u)
#define RT_HOST_NEAR_CACHED 3
#define VK_NULL_HANDLE 0
#define VK_BUFFER_USAGE_STORAGE_BUFFER_BIT 1
#define VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR 2
typedef uint64_t VkDeviceSize;

/* (the buffer the table's words are copied into: memory the host reads cached, or not) */
struct rt_buffer
{
	int buffer;
	void *mapped;
	int host_cached;
};
static int cached;
static struct
{
	uint32_t hit_used, hit_capacity, *hit_words;
	int hit_uma_direct;
	struct rt_buffer hit_buffer;
	unsigned hit_ssbo_generation, hit_version;
	uint32_t lightmap_sizes[SCENE_TEXTURE_SLOTS], lightmap_encodings[SCENE_TEXTURE_SLOTS];
} rt;
static int rt_buffer_make(VkDeviceSize size, int usage, int host, struct rt_buffer *buffer)
{
	(void)usage;
	(void)host;
	buffer->buffer = 1;
	buffer->mapped = calloc(1, (size_t)size);
	buffer->host_cached = cached;
	return buffer->mapped != NULL;
}
static void rt_buffer_free(struct rt_buffer *buffer)
{
	free(buffer->mapped);
}
static void rt_garbage_add(struct rt_buffer *buffer, int handle)
{
	(void)buffer;
	(void)handle;
}
static void rt_emitters_gpu_again(void)
{
}

#include "under_test.inc"

static void print_slots(const uint32_t *words, const char *name)
{
	uint32_t slot;

	printf("%s", name);
	for (slot = 2; slot < 5; slot++)
		printf(" %#x/%u", words[SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE],
			words[SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_ENCODING]);
	printf("\n");
}

int main(void)
{
	for (cached = 0; cached < 2; cached++)
	{
		uint32_t at;

		memset(&rt, 0, sizeof(rt));
		rt.lightmap_sizes[3] = 0x200040u;
		rt.lightmap_encodings[3] = 1;
		rt.lightmap_sizes[4] = 0x200040u;
		at = rt_hit_room(100);
		/* (a new table: the first words, in the host's words and, when it keeps its own, the buffer's) */
		printf("made %d at %u\n", cached, at == RT_HIT_DATA);
		print_slots(rt.hit_words, "words");
		print_slots(rt.hit_buffer.mapped, "buffer");
		/* (a grown one: the same words, the page's encoding kept) */
		rt.hit_used = rt.hit_capacity - 8u;
		at = rt_hit_room(64);
		printf("grown %d %d\n", cached, rt.hit_capacity > 1u << 20);
		print_slots(rt.hit_words, "words");
		print_slots(rt.hit_buffer.mapped, "buffer");
	}
	return 0;
}
"""

HIT_WANTED = """made 0 at 1
words 0/0 0x200040/1 0x200040/0
buffer 0/0 0x200040/1 0x200040/0
grown 0 1
words 0/0 0x200040/1 0x200040/0
buffer 0/0 0x200040/1 0x200040/0
made 1 at 1
words 0/0 0x200040/1 0x200040/0
buffer 0/0 0x200040/1 0x200040/0
grown 1 1
words 0/0 0x200040/1 0x200040/0
buffer 0/0 0x200040/1 0x200040/0
"""

HIT_CONTROLS = {
    # the encoding left out of a new table's first words (the host's mirror and the cached buffer both)
    "table-drops-encoding": (VULKAN_RT, "words[SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_ENCODING] = rt.lightmap_encodings[slot];\n", "\n"),
    # the first words never made for the table the buffer is mapped as (the cached branch)
    "cached-forgets": (VULKAN_RT, "\t\tif (first)\n\t\t\trt_hit_words_first(dst);", "\t\tif (0)\n\t\t\trt_hit_words_first(dst);"),
    # ... or for the host's own copy
    "mirror-forgets": (VULKAN_RT, "\t\t\tif (first)\n\t\t\t\trt_hit_words_first(grown);", "\t\t\tif (0)\n\t\t\t\trt_hit_words_first(grown);"),
}


def hit_table(folder, fault=None):
    source = read(VULKAN_RT)
    if fault:
        source = mutated(source, *fault[1:])
    records = read("port/linux/vulkan/lt/scene_records.glsl")
    decls = "".join(re.findall(r"^#define SCENE_TEXTURE_(?:SLOTS|WORDS|LIGHTMAP_SIZE|LIGHTMAP_ENCODING)\b[^\n]*\n",
                               records, re.M))
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "decls.inc").write_text(decls, encoding="latin-1")
    (folder / "under_test.inc").write_text(function(source, "rt_hit_words_first") + "\n" + function(source, "rt_hit_room"),
                                           encoding="latin-1")
    (folder / "hit.c").write_text(HIT_PROGRAM)
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        pytest.skip("no C compiler")
    subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
                    f"-I{folder}", str(folder / "hit.c"), "-o", str(folder / "hit")], check=True)
    # (a fault may crash the program: its output then is not the wanted)
    return subprocess.run([str(folder / "hit")], capture_output=True, text=True).stdout


def test_hit_table(tmp_path):
    """a new hit table (the host's words, and the buffer's whichever way it is mapped) has each texture slot's
    lightmap size and encoding in its own words, and a grown one keeps them"""
    assert hit_table(tmp_path) == HIT_WANTED


@pytest.mark.parametrize("control", sorted(HIT_CONTROLS))
def test_hit_table_control(tmp_path, control):
    assert hit_table(tmp_path, HIT_CONTROLS[control]) != HIT_WANTED


# ---------- lt2's anchor (lt/lt2_still.glsl)

SHADER = """#version 460
#extension GL_EXT_nonuniform_qualifier : require
layout(set = 0, binding = 0) uniform Pass {{ uvec4 scene_at; }} pass;
layout(set = 0, binding = 1, std430) readonly buffer HitTable {{ uint words[]; }} table;
layout(set = 0, binding = 2) uniform sampler2D hit_textures[4];
layout(location = 0) out vec4 fragment_color;
{define}
void main()
{{
    uint slot = 1u;
    vec2 size = vec2(4.0), st = vec2(0.5);
{body}
}}
"""
ANCHOR_CONTROLS = {
    # an RGBM page's light clamped at white, or its alpha not read
    "clamped": ("vec3(0.0), vec3(LT2_LIGHTMAP_RGBM_RANGE)), vec3(2.2));", "vec3(0.0), vec3(1.0)), vec3(2.2));"),
    "no-alpha": ("t.rgb * (t.a * LT2_LIGHTMAP_RGBM_RANGE)", "t.rgb * (1.0 * LT2_LIGHTMAP_RGBM_RANGE)"),
    # the encoding's word another than the slot's own
    "other-word": ("slot * 2u + 1u]", "slot * 2u]"),
}


# the runner's own integer operations (the anchor's shader reads its table with them), at their boundaries: equal
# operands (OpULessThan is not <=), the larger one first and second (UMin is the smaller, not the larger), and a
# value past a signed integer's range
RUNNER_BODY = """    uint a = pass.scene_at.x, b = pass.scene_at.y;
    fragment_color = vec4(uintBitsToFloat(min(a, b) & 0xFFFFu), a < b ? 1.0 : 0.0, b < a ? 1.0 : 0.0, uintBitsToFloat(a >> 31u));
"""
# (the smaller operand's low bits and the top bit are read as bits: [min, a < b, b < a, a >> 31])
RUNNER_CASES = [((3, 3), [3, 0.0, 0.0, 0]), ((3, 7), [3, 1.0, 0.0, 0]), ((7, 3), [3, 0.0, 1.0, 0]),
                ((0, 0), [0, 0.0, 0.0, 0]), ((0x80000000, 5), [5, 0.0, 1.0, 1]),
                ((5, 0x80000000), [5, 1.0, 0.0, 0]), ((0xFFFFFFFF, 0xFFFFFFFE), [0xFFFE, 0.0, 1.0, 1])]


def runner(folder, fault=None):
    """the results of RUNNER_BODY run on the CPU for each of RUNNER_CASES, and what they should be"""
    compiler = shutil.which("glslangValidator")
    if not compiler:
        pytest.skip("needs glslangValidator")
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "runner.frag").write_text(SHADER.format(define="", body=RUNNER_BODY))
    subprocess.run([compiler, "-V", "--target-env", "vulkan1.1", str(folder / "runner.frag"), "-o",
                    str(folder / "runner.spv")], check=True, capture_output=True)
    data = (folder / "runner.spv").read_bytes()
    source = (ROOT / "tools" / "world_ao_light" / "spirv_run.py").read_text()
    namespace = {"__name__": "spirv_run_under_test"}
    if fault:
        source = mutated(source, *fault)
    exec(compile(source, "spirv_run.py", "exec"), namespace)
    module = namespace["Module"]([int.from_bytes(data[at:at + 4], "little") for at in range(0, len(data), 4)])
    return [(namespace["run"](module, {"pass": {0: [a, b, 0, 0]}, "table": {0: [0]}}, lambda name, st: [0.0] * 4)[:4],
             wanted) for (a, b), wanted in RUNNER_CASES]


def runner_right(results):
    def bits(x):
        return struct.unpack("I", struct.pack("f", x))[0]
    return all([bits(found[0]), found[1], found[2], bits(found[3])] == wanted for found, wanted in results)


RUNNER_CONTROLS = {
    "umin-as-max": ("r = _map(min, a[0], a[1])", "r = _map(max, a[0], a[1])"),
    "uless-as-lessequal": ("elif opcode == 176:  # OpULessThan\n            values[result] = _map(lambda x, y: x < y",
                           "elif opcode == 176:  # OpULessThan\n            values[result] = _map(lambda x, y: x <= y"),
    "shift-arithmetic": ("values[result] = _map(lambda x, y: (x & 0xffffffff) >> y, v[0], v[1])",
                         "values[result] = _map(lambda x, y: (x - (1 << 32) if x >> 31 else x) >> y, v[0], v[1])"),
}


def test_runner_integers(tmp_path):
    assert runner_right(runner(tmp_path))


@pytest.mark.parametrize("control", sorted(RUNNER_CONTROLS))
def test_runner_integers_control(tmp_path, control):
    assert not runner_right(runner(tmp_path, RUNNER_CONTROLS[control]))


def anchor(folder, fault=None):
    """lt2_still_lightmap_sample's body as a fragment shader's main (its result the colour), run on the CPU"""
    compiler = shutil.which("glslangValidator")
    if not compiler:
        pytest.skip("needs glslangValidator")
    source = read("port/linux/vulkan/lt/lt2_still.glsl")
    if fault:
        source = mutated(source, *fault)
    define = re.search(r"^#define LT2_LIGHTMAP_RGBM_RANGE[^\n]*\n", source, re.M).group(0)
    body = function(source, "lt2_still_lightmap_sample")
    body = re.sub(r"\breturn ([^;]+);", r"{ fragment_color = vec4(\1, 1.0); return; }", body[body.index("{"):])
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "anchor.frag").write_text(SHADER.format(define=define, body=body))
    subprocess.run([compiler, "-V", "--target-env", "vulkan1.1", str(folder / "anchor.frag"), "-o",
                    str(folder / "anchor.spv")], check=True, capture_output=True)
    data = (folder / "anchor.spv").read_bytes()
    return spirv_run.Module([int.from_bytes(data[at:at + 4], "little") for at in range(0, len(data), 4)])


def anchored(module, texel, encoding):
    """the light at slot 1 whose encoding word (the hit table's, at the scene's texture records:
    scene_records.glsl's SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_ENCODING) is given"""
    records = read("port/linux/vulkan/lt/scene_records.glsl")
    words_per = int(re.search(r"#define SCENE_TEXTURE_WORDS (\d+)u", records).group(1))
    encoding_word = int(re.search(r"#define SCENE_TEXTURE_LIGHTMAP_ENCODING (\d+)u", records).group(1))
    at = 16
    table = [0] * (at + 4 * words_per)
    table[at + 1 * words_per + encoding_word] = encoding
    return spirv_run.run(module, {"pass": {0: [at, 0, 0, 0]}, "table": {0: table}}, lambda name, st: list(texel))[:3]


TEXELS = [(0.5, 0.25, 0.125, 1.0), (1.0, 1.0, 1.0, 1.0), (0.9, 0.3, 0.1, 0.5)]


def anchor_wanted(texel, encoding):
    if encoding:
        return [min(c * texel[3] * 4.0, 4.0) ** 2.2 for c in texel[:3]]
    return [min(c, 1.0) ** 2.2 for c in texel[:3]]


def anchor_right(module):
    return all(all(abs(f - w) <= 1e-4 * max(1.0, w) for f, w in zip(anchored(module, texel, encoding),
                                                                     anchor_wanted(texel, encoding)))
               for texel in TEXELS for encoding in (0, 1))


def test_anchor(tmp_path):
    """an RGBM page's light past white (its colour times its alpha times 4, ^2.2), a plain page's held at white"""
    assert anchor_right(anchor(tmp_path))


@pytest.mark.parametrize("control", sorted(ANCHOR_CONTROLS))
def test_anchor_control(tmp_path, control):
    assert not anchor_right(anchor(tmp_path, ANCHOR_CONTROLS[control]))
