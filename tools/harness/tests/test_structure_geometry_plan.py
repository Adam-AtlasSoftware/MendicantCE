"""The structure geometry provider's plan (port/linux/game/structure_geometry.c), compiled from the source: a
material's runs (its sidecar parts', then its own triangle of each surface no part has, the identity's every
surface), each surface's material, the streams of a draw, the draws of a pass's triangles (runs that follow on in a
part in one draw, never across a surface the pass left out), each surface's level with each view's own hysteresis (two
cameras in a frame), a rasterizer window's passes by their dynamic triangles' index (grown, none of a window before),
the pages of the geometry drawn (first fit, none past a page, each aligned inside a mirror segment) and the
ray-traced lighting's gate. The draws themselves, and the identity's frames, are a GPU run's (docs: the v5 notes)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["runs", "two-parts-refused", "materials", "streams", "draws", "levels", "views", "passes", "pages", "rt-gate"]
FUNCTIONS = ["provided_material_cover", "provided_bsp_index_surfaces", "provided_material_of", "provided_streams",
             "provided_stream_buffer", "provided_levels", "provided_run_first", "provided_draws", "provided_page_place",
             "provided_page_alignment", "provided_passes_window", "provided_passes_add", "provided_passes_find",
             "provided_active"]
STRUCTURES = ["provided_run", "provided_part", "provided_cover", "provided_material", "provided_bsp", "provided_page",
              "provided_pass", "provided_passes"]

# a fault in the plan and the case that must catch it (P1 to P5 of the review, and more)
NEGATIVE_CONTROLS = {
    "P1-never-draws": (("surface_index >= bsp->surface_count || bsp->surface_materials[surface_index] == NONE)",
                        "1)"), "draws"),
    "P2-runs-merged-across-gaps": (("next->part_index != part_index ||\n\t\t\t\tnext_first != run_first + run_count)",
                                    "next->part_index != part_index)"), "draws"),
    "P3-surface-in-two-parts": (("\t\t\tif (run->part_index != NONE)\n\t\t\t{\n\t\t\t\treturn FALSE;\n\t\t\t}\n", ""),
                                "two-parts-refused"),
    "P4-lightmap-stream-the-vertices": (("stream == 0 || streams == 1 ?", "1 ?"), "streams"),
    "P5-identity-off-by-one": (("run->first_triangle = total++;",
                                "run->first_triangle = total ? total++ - 1 : total++;"), "runs"),
    "part-past-surfaces": (("cover->first_surface > provided->surface_count - cover->surface_count)", "0)"),
                           "two-parts-refused"),
    "coalesced-one-material": (("if (next_material != provided || next->part_index", "if (next->part_index"), "draws"),
    "other-lightmap-taken": (("if (vertex_buffer1 == provided->lightmap_vertices)", "if (vertex_buffer1)"), "streams"),
    "other-vertices-taken": (("if (vertex_buffer0 != provided->vertices)", "if (0)"), "streams"),
    "surface-of-two-materials": (("if (bsp->surface_materials[provided->first_surface_index + surface] != NONE)",
                                  "if (0)"), "materials"),
    "far-level-never-drawn": (("return run->far ? run->far_first_triangle : run->first_triangle;",
                               "return run->first_triangle;"), "levels"),
    "far-count-not-taken": (("*count = run->far ? run->far_triangle_count : run->triangle_count;",
                             "*count = run->triangle_count;"), "levels"),
    "far-runs-from-the-part-not-the-material": (("total + (long)cover->far_runs[2 * surface]",
                                                 "(long)cover->far_runs[2 * surface]"), "levels"),
    "level-chosen-each-pass": (("if (run->stamp != stamp)", "if (1)"), "levels"),
    "no-hysteresis": (("run->far_distance * (100 + FAR_HYSTERESIS_PERCENT) / 100.f", "run->far_distance"), "levels"),
    "hysteresis-backwards": (("((run->far_views & bit) ? run->far_distance :",
                              "(!(run->far_views & bit) ? run->far_distance :"), "levels"),
    "zoom-ignored": ((") * scale;", ");"), "levels"),
    "radius-ignored": ((" - run->sphere[3]) * scale", ") * scale"), "levels"),
    "stock-part-may-go-far": (("\t\t\trun->sphere[3] = -1.f;\n\t\t\trun->far_distance = 0.f;",
                               "\t\t\trun->sphere[3] = 0.f;\n\t\t\trun->far_distance = 0.f;"), "levels"),
    # SG-1: a level's hysteresis each view's own
    "hysteresis-shared-across-views": (("((run->far_views & bit) ? run->far_distance :", "(run->far ? run->far_distance :"),
                                       "views"),
    "views-levels-not-kept": (("run->far_views = run->far ? run->far_views | bit : run->far_views & ~bit;", ""),
                              "views"),
    "view-not-its-own-bit": (("unsigned long bit = 1UL << view;", "unsigned long bit = 1UL;"), "views"),
    # SG-2: the window's passes, grown, the last of an index, none of a window before
    "pass-of-the-window-before": (("passes->passes[dynamic_triangles_index].window == passes->window ?", "1 ?"),
                                  "passes"),
    "window-not-begun": (("\tpasses->window++;\n", ""), "passes"),
    "pass-first-kept": (("\tpass = &passes->passes[dynamic_triangles_index];\n",
                         "\tpass = &passes->passes[dynamic_triangles_index];\n"
                         "\tif (pass->window == passes->window)\n\t\treturn TRUE;\n"), "passes"),
    "a-fixed-table-of-passes": (("if (dynamic_triangles_index < 0 || surface_count <= 0)",
                                 "if (dynamic_triangles_index < 0 || dynamic_triangles_index >= 64 || surface_count <= 0)"),
                                "passes"),
    "pass-bound-dropped": (("first_triangle_index >= 0 && triangle_count > 0 && first_triangle_index <= pass->count - "
                            "triangle_count ?", "first_triangle_index >= 0 ?"), "passes"),
    # SG-6: no array past a page, first fit, each page inside a segment
    "page-past-a-segment": (("\tif (size > PROVIDED_PAGE_BYTES)\n\t{\n\t\treturn NONE;\n\t}\n", ""), "pages"),
    "page-not-first-fit": (("if (pages[index].size - pages[index].used >= size)", "if (0)"), "pages"),
    "page-unaligned": (("\twhile (alignment < size && alignment < PROVIDED_PAGE_BYTES)\n\t{\n\t\talignment <<= 1;"
                        "\n\t}\n", ""), "pages"),
    # the ray-traced lighting's gate
    "rt-gate-off": (("*traced = provider == _provider_sidecar && lights_traced;", "*traced = FALSE;"), "rt-gate"),
    "rt-gate-identity-too": (("*traced = provider == _provider_sidecar && lights_traced;", "*traced = lights_traced;"),
                             "rt-gate"),
    "active-with-no-bsp": (("return provided && !*traced;", "return !*traced;"), "rt-gate"),
}


def generated(fault=None):
    source = read("port/linux/game/structure_geometry.c")
    code = enum_with(source, "_provider_sidecar") + "\n"
    code += re.search(r"^#define PROVIDED_PAGE_BYTES .*$", source, re.M).group(0) + "\n"
    code += "\n".join(structure(source, name) for name in STRUCTURES) + "\n"
    code += "\n".join(function(source, name) for name in FUNCTIONS) + "\n"
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("structure_geometry_plan", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("structure_geometry_plan", generated(fault)), case)
    assert status == CHECK_FAILED, f"the plan with a fault ({control}) passed '{case}': the test cannot see it"
