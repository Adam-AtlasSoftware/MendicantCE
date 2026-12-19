"""A mod model's geometry is allocated at the alignment its layout asks for: geometry_allocate (mod_models.c) gives it to
XPhysicalAlloc, which places the block's first page at that alignment from the window's base (xbox_memory.c's
platform_contiguous_alloc), the base the mirror's segments are counted from (port/linux/game/mod_models_layout.h). The
sources' own functions are compiled; the negative control is a geometry_allocate that asks for no alignment."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import build, read, run, function, structure, mutated, CHECK_FAILED

MODELS = "port/linux/game/mod_models.c"
MEMORY = "port/linux/src/xbox_memory.c"
LAYOUT = "port/linux/game/mod_models_layout.h"
BACKEND = "port/linux/src/xgpu_backend.h"
DEVICE = "port/linux/src/d3d8_device.c"


def generated(fault=None):
    memory, models = read(MEMORY), read(MODELS)
    types = "\n".join(structure(models, name) for name in (
        "model_geometry", "model_geometry_part", "model_shader_reference", "file_part", "model_file",
        "mod_model_palette", "mod_model"))
    layout = read(LAYOUT)
    code = "\n".join(function(memory, name) for name in (
        "protection_to_host", "pages_free", "pages_used_highest", "platform_contiguous_alloc", "XPhysicalAlloc"))
    code += "\n" + "\n".join(function(models, name) for name in ("geometry_allocate", "part_link", "geometries_make")) + "\n"
    code += "static int platform_is_in_window(const void *address)\n{\n\treturn (unsigned long)address >= " \
        "PLATFORM_CONTIGUOUS_BASE && (unsigned long)address < PLATFORM_CONTIGUOUS_BASE + PLATFORM_CONTIGUOUS_SIZE;\n}\n"
    if fault == "no_alignment":
        # (geometry_allocate as it was, asking for none)
        code = mutated(code, "XPhysicalAlloc(size, (unsigned long)-1, alignment, PAGE_READWRITE)",
                       "XPhysicalAlloc(size, (unsigned long)-1, 0, PAGE_READWRITE)")
    if fault == "alignment_dropped":
        # (geometries_make asking for none, whatever its layout says)
        code = mutated(code, "geometry_allocate(made->geometry_size, alignment,", "geometry_allocate(made->geometry_size, 0,")
    if fault == "scratch_small":
        # (the layout's offsets past the block they are kept in)
        code = mutated(code, "(sizeof(*layout_parts) + 2 * sizeof(unsigned long)) + 1);",
                       "(sizeof(*layout_parts) + 1 * sizeof(unsigned long)) + 1);")
    if fault == "whole_segment_left":
        # (a block of exactly a segment left where it spans two)
        layout = mutated(layout, "if (bytes && bytes <= MOD_MODELS_SEGMENT_BYTES &&",
                         "if (bytes && bytes < MOD_MODELS_SEGMENT_BYTES &&")
    if fault == "vertices_by_part":
        # (a part's vertices put where its strip is)
        code = mutated(code, "made->geometry + vertex_offsets[first + part_index]", "made->geometry + strip_offsets[first + part_index]")
    return (("types.inc", layout + "\n" + types), ("alignment.inc", code))


@pytest.mark.parametrize("case", ["aligned", "heap", "geometries"])
def test_geometry_alignment(case):
    status, output = run(build("mod_model_alignment", generated()), case)
    assert status == 0, output


def test_negative_no_alignment():
    """a geometry_allocate that asks for no alignment places a segment-long geometry where the first fit does"""
    status, output = run(build("mod_model_alignment", generated("no_alignment")), "aligned")
    assert status == CHECK_FAILED, output


@pytest.mark.parametrize("fault", ["alignment_dropped", "scratch_small", "whole_segment_left", "vertices_by_part"])
def test_negative_geometries(fault):
    """the model made with its alignment dropped, its layout's offsets past their block, a block of exactly a segment
    left across two, or a part's vertices put by another's number: each is found"""
    status, output = run(build("mod_model_alignment", generated(fault)), "geometries")
    # (a check fails, or the write past the geometry faults: either way it is found)
    assert status != 0, output


def test_segment_is_the_mirrors():
    """the layout's segment is the renderer's mirror's (xgpu_backend.h), which the layout's alignment is counted in"""
    layout, backend = read(LAYOUT), read(BACKEND)
    ours = int(re.search(r"#define MOD_MODELS_SEGMENT_BYTES (0x[0-9A-Fa-f]+)UL", layout).group(1), 16)
    theirs = int(re.search(r"#define XGPU_MIRROR_SEGMENT_SIZE (0x[0-9A-Fa-f]+)UL", backend).group(1), 16)
    assert ours == theirs
    # and the build stops where they differ
    device = read(DEVICE)
    assert '#include "../game/mod_models_layout.h"' in device
    assert re.search(r"typedef char mod_models_segment_is_the_mirrors\[MOD_MODELS_SEGMENT_BYTES == "
                     r"MIRROR_SEGMENT_SIZE \? 1 : -1\];", device)
