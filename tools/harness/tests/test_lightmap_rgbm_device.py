"""A mod's RGBM lightmap pages as the device tells them (port/linux/src/d3d8_device.c's halo_lightmap_page,
material_modes_told; xgpu.h's XGPU_TEXTURE_MODES_LIGHTMAP_RGBM): the bit only where the stage's texture is the page
told there, forgotten as the stage is set again and as the texture cache lets its textures go
(source/cache/xbox_texture_cache.c), so that no other bitmap taking a page's cache entry is ever read as RGBM; the
records' material twins keep their RGBM bits and the material maps are not sent for them alone."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

DEVICE = "port/linux/src/d3d8_device.c"
CACHE = "source/cache/xbox_texture_cache.c"
CASES = ["told", "per-stage", "entry-taken", "flushed", "mcc-unbound", "material", "journal-twin", "passes"]
PASSES = "source/rasterizer/xbox/rasterizer_xbox_environment.c"
PASS_FUNCTIONS = ["_rasterizer_environment_lightmap_begin", "_rasterizer_environment_specular_lightmap_begin",
                  "_rasterizer_environment_reflection_lightmap_mask_begin"]
DEVICE_FUNCTIONS = ["halo_lightmap_page", "lightmap_page_unbound", "halo_lightmap_pages_forget", "D3DDevice_SetTexture",
                    "xgpu_mcc_texture_unbind", "material_modes_told", "material_modes", "material_send",
                    "journal_material_twin"]

CONTROLS = {
    # the page's stage not compared with the told page (any texture there read as RGBM)
    "any-texture": ((DEVICE, "if (lightmap_rgbm_pages[stage] && device.textures[stage] == lightmap_rgbm_pages[stage] &&",
                     "if (lightmap_rgbm_pages[stage] &&"), "per-stage"),
    # setting a stage's texture keeps what was told (the leak: another bitmap in the page's cache entry)
    "set-keeps": ((DEVICE, "\t\tdevice.textures[stage] = texture;\n\t\tlightmap_page_unbound(stage);",
                   "\t\tdevice.textures[stage] = texture;"), "entry-taken"),
    # the cache's flush keeps what was told
    "flush-keeps": ((CACHE, "\t\thalo_lightmap_pages_forget();\n", "\n"), "flushed"),
    # the freed MCC header's stage keeps what was told
    "mcc-keeps": ((DEVICE, "\t\t\tdevice.textures[stage] = NULL;\n\t\t\tlightmap_page_unbound(stage);",
                   "\t\t\tdevice.textures[stage] = NULL;"), "mcc-unbound"),
    # the maps sent on any material bit (an RGBM page's alone)
    "send-any": ((DEVICE, "if (!(material_modes() & XGPU_TEXTURE_MODES_MATERIAL))\n\t\treturn;",
                  "if (!material_modes())\n\t\treturn;"), "material"),
    # the twin refused for a draw with any bit (an RGBM page's)
    "twin-any": ((DEVICE, "if ((state->inputs.material_modes & XGPU_TEXTURE_MODES_MATERIAL) || state->textures[0].kind",
                  "if (state->inputs.material_modes || state->textures[0].kind"), "journal-twin"),
    # a pass's page not told: the lightmap's, the specular lightmap's, the reflection mask's
    "lightmap-untold": ((PASSES, "\t\t\thalo_lightmap_page(2, mod_bitmaps_lightmap_encoding(lightmap_bitmap));", "\t\t\t;"),
                        "passes"),
    "specular-untold": ((PASSES, "\t\t\thalo_lightmap_page(1, mod_bitmaps_lightmap_encoding(lightmap_bitmap));", "\t\t\t;"),
                        "passes"),
    "mask-untold": ((PASSES, "\t\t\thalo_lightmap_page(0, mod_bitmaps_lightmap_encoding(lightmap_bitmap));", "\t\t\t;"),
                    "passes"),
    # the twin's bits replace the record's
    "twin-replaces": ((DEVICE, "return state->inputs.material_modes | ((maps & HALO_GPU_JOURNAL_NORMAL_MAP)",
                       "return ((maps & HALO_GPU_JOURNAL_NORMAL_MAP)"), "journal-twin"),
}


def generated(fault=None):
    device, cache, passes = read(DEVICE), read(CACHE), read(PASSES)
    if fault and fault[0] == DEVICE:
        device = mutated(device, *fault[1:])
    if fault and fault[0] == CACHE:
        cache = mutated(cache, *fault[1:])
    if fault and fault[0] == PASSES:
        passes = mutated(passes, *fault[1:])
    xgpu = read("port/linux/src/xgpu.h")
    backend = read("port/linux/src/xgpu_backend.h")
    fixups = read("port/linux/include/halo_linux_source_fixups.h")
    decls = "".join(re.findall(r"^#define XGPU_TEXTURE_MODES_(?:NORMAL_MAP|ORM_MAP|MATERIAL|LIGHTMAP_RGBM)\b[^\n]*\n",
                               xgpu, re.M))
    decls += "".join(re.findall(r"^#define HALO_GPU_JOURNAL_(?:NORMAL|ORM)_MAP\b[^\n]*\n", fixups, re.M))
    decls += re.search(r"^enum\s*\{\s*XGPU_FILTER_NONE[^}]*\};", backend, re.M).group(0) + "\n"
    decls += re.search(r"^enum\s*\{\s*XGPU_ADDRESS_WRAP[^}]*\};", backend, re.M).group(0) + "\n"
    decls += re.search(r"^struct xgpu_sampler\n\{.*?\n\};", backend, re.M | re.S).group(0) + "\n"
    code = "".join(re.findall(r"^static const D3DBaseTexture \*lightmap_\w+(?:\[4\])?;\n", device, re.M))
    code += "static void lightmap_page_unbound(DWORD stage);\n"
    code += "\n".join(function(device, name) for name in DEVICE_FUNCTIONS) + "\n"
    code += "\n".join(function(cache, name) for name in ("texture_cache_flush", "texture_cache_close")) + "\n"
    code += "\n".join(function(passes, name) for name in PASS_FUNCTIONS) + "\n"
    return (("decls.inc", decls), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("lightmap_rgbm_device", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", sorted(CONTROLS))
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("lightmap_rgbm_device", generated(fault)), case)
    assert status == CHECK_FAILED, output


def test_every_lightmap_page_set_is_told():
    """every texture the game's rasterizer sets to a lightmap bitmap (the structure's passes, and the transparent
    geometry's effects and glass, which no case above runs) tells the renderer its encoding at once"""
    sets = 0
    for path in sorted((Path(__file__).resolve().parents[3] / "source" / "rasterizer").rglob("*.c")):
        text = path.read_text(encoding="latin-1")
        for match in re.finditer(r"rasterizer_set_texture_bitmap_data\((\d), ([^;]*lightmap[^;]*)\);\n", text):
            sets += 1
            told = f"halo_lightmap_page({match.group(1)}, mod_bitmaps_lightmap_encoding({match.group(2)}));"
            following = text[match.end():].lstrip()
            assert following.startswith(told), f"{path.name}: {match.group(0).strip()} not told"
    assert sets == 5, sets
