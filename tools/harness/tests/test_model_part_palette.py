"""A model part's vertices' nodes as the raster skins them (port/linux/game/model_part_palette.c): a part of a model of
44 nodes or more (a Custom Edition map's, a mod's or an MCC map's) names its nodes through its palette, which the
loaders keep by its vertex buffer and say nothing of in the part's flags (custom_edition_geometry.c, mod_models.c and
mcc_geometry.c clear the local nodes flag). The raster takes it by the vertex buffer, an MCC map's first
(rasterizer_model_part_skinning); so must every reader of a part's posed vertices, else they follow the model's first
nodes: the ray-traced lighting's mesh (world_rt_game.c's model_part_add), debug.rt_export's (rt_export.c's
model_part_append), an object's drawn surface, whose vertices' nodes first_person_legs.c reads (object_mesh.c's
object_mesh_add_part), and the loading screen's scene (loading_scene.c's loading_scene_add_part, a vertex's first node).
A transparent part's bounds against planar glass take them so too (rasterizer_xbox_transparent_geometry.c's
transparent_model_world_bounds). A model of fewer nodes than RASTERIZER_MAXIMUM_NODES_PER_MODEL is skinned whole, as the raster skins it: its parts'
palettes are not asked for."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run, structure  # noqa: E402

HELPERS = "port/linux/game/model_part_palette.c"
WORLD_RT = "port/linux/game/world_rt_game.c"
RT_EXPORT = "port/linux/game/rt_export.c"
OBJECT_MESH = "port/linux/game/object_mesh.c"
LOADING_SCENE = "port/linux/game/loading_scene.c"
TRANSPARENT = "source/rasterizer/xbox/rasterizer_xbox_transparent_geometry.c"
READERS = (("world_rt", WORLD_RT), ("rt_export", RT_EXPORT), ("object_mesh", OBJECT_MESH),
           ("loading_scene", LOADING_SCENE), ("transparent", TRANSPARENT))

HELPER_CASES = ["custom_edition", "mcc", "mcc_first", "mcc_miss", "no_nodes", "none", "few", "vertex_palette",
                "vertex_one_node", "vertex_model", "vertex_centroid"]
SITES = [name for name, _ in READERS]
SITE_CASES = ["palette", "compressed", "one_node", "mcc", "stock", "few", "past", "weight", "centroid"]

# each reader's lookup, once a part: a fault there is the reader's
LOOKUP = "palette_count = model_part_palette(vertex_buffer, model->nodes.count, &palette);"
LOOKUPS = {site: LOOKUP for site, _ in READERS}
LOOKUPS["transparent"] = "palette_count = model_part_palette(vertices, group->node_matrix_count, &palette);"
LOCAL_NODES_BIT = {"world_rt": "_world_rt_model_part_local_nodes_bit", "rt_export": "_rt_export_part_local_nodes_bit",
                   "object_mesh": "_object_mesh_part_local_nodes_bit", "loading_scene": "_loading_scene_part_stripped_bit",
                   "transparent": "_rasterizer_geometry_parts_define_local_nodes_bit"}

HELPER_CONTROLS = {
    # an MCC map's palette ignored: its parts traced with their palette's indices as the model's nodes
    "mcc-ignored": ((HELPERS, "\tcount = mcc_cache_part_palette(vertex_buffer, nodes);\n\tif (count > 0 && *nodes)\n"
                     "\t\treturn count;\n", ""), "mcc"),
    # ... or a Custom Edition map's (or a mod's)
    "custom-edition-ignored": ((HELPERS, "\tcount = custom_edition_part_palette(vertex_buffer, nodes);\n"
                                "\tif (count > 0 && *nodes)\n\t\treturn count;\n", ""), "custom_edition"),
    # the Custom Edition map's taken over the MCC map's
    "custom-edition-first": ((HELPERS, "\tcount = mcc_cache_part_palette(vertex_buffer, nodes);\n"
                              "\tif (count > 0 && *nodes)\n\t\treturn count;\n"
                              "\t/* (a Custom Edition map's, or a mod's: custom_edition_geometry.c) */\n"
                              "\tcount = custom_edition_part_palette(vertex_buffer, nodes);\n",
                              "\tcount = custom_edition_part_palette(vertex_buffer, nodes);\n"
                              "\tif (count > 0 && *nodes)\n\t\treturn count;\n"
                              "\tcount = mcc_cache_part_palette(vertex_buffer, nodes);\n"), "mcc_first"),
    # an MCC map's miss taken as the answer: the mod's count with no nodes (the raster's shape)
    "mcc-miss-kept": ((HELPERS, "\tif (count > 0 && *nodes)\n\t\treturn count;\n\t/* (a Custom Edition",
                       "\tif (count > 0)\n\t\treturn count;\n\t{\n\t\tshort mcc = count;\n"
                       "\t\tcount = custom_edition_part_palette(vertex_buffer, nodes);\n"
                       "\t\tmcc_cache_part_palette(vertex_buffer, nodes);\n\t\treturn mcc ? mcc : count;\n\t}\n"
                       "\t/* (a Custom Edition"), "mcc_miss"),
    # a model of few nodes asked for its parts' palettes (or one of as many as the raster's not)
    "few-asked": ((HELPERS, "\tif (node_count < RASTERIZER_MAXIMUM_NODES_PER_MODEL)\n", "\tif (0)\n"), "few"),
    "many-not-asked": ((HELPERS, "\tif (node_count < RASTERIZER_MAXIMUM_NODES_PER_MODEL)\n",
                        "\tif (node_count <= RASTERIZER_MAXIMUM_NODES_PER_MODEL)\n"), "few"),
    # a palette's index at its count read
    "node0-at-count": ((HELPERS, "VALID_INDEX(*node0, palette_count) ?", "VALID_INDEX(*node0, palette_count + 1) ?"),
                       "vertex_palette"),
    "node1-at-count": ((HELPERS, "VALID_INDEX(*node1, palette_count) ?", "VALID_INDEX(*node1, palette_count + 1) ?"),
                       "vertex_palette"),
    # a palette of one node ignored
    "one-node-ignored": ((HELPERS, "if (palette && palette_count > 0)", "if (palette && palette_count > 1)"),
                         "vertex_one_node"),
    # a count without nodes taken
    "no-nodes-taken": ((HELPERS, "\tcount = custom_edition_part_palette(vertex_buffer, nodes);\n\tif (count > 0 && *nodes)",
                        "\tcount = custom_edition_part_palette(vertex_buffer, nodes);\n\tif (count > 0)"), "no_nodes"),
    # the palette taken only when the part's flag says so: the loaders' parts traced with its indices as the model's
    "palette-by-flag": ((HELPERS, "\tif (palette && palette_count > 0)", "\tif (local_nodes && palette && palette_count > 0)"),
                        "vertex_palette"),
    # node1's index past the palette taken as the model's node of that index
    "node1-past-palette": ((HELPERS, "(long)palette[*node1] : *node0;", "(long)palette[*node1] : *node1;"),
                           "vertex_palette"),
    # node0's
    "node0-past-palette": ((HELPERS, "(long)palette[*node0] : 0;", "(long)palette[*node0] : *node0;"),
                           "vertex_palette"),
    # a node past the model's kept
    "node0-past-model": ((HELPERS, "\tif (!VALID_INDEX(*node0, node_count))\n\t\t*node0 = 0;\n", ""), "vertex_model"),
    # a part flagged with no palette not held to its centroid's node
    "centroid-ignored": ((HELPERS, "\t\t*node0 = *node1 = centroid_node;\n", ""), "vertex_centroid"),
}


PART = {"world_rt": "part->flags", "rt_export": "part->flags", "object_mesh": "part->flags",
        "loading_scene": "source->flags", "transparent": "group->geometry_flags"}
READER_NODES = {"world_rt": "\tnode_count, &node0", "rt_export": "\tnode_count, &node0",
                "object_mesh": "\tmesh->node_count, &node0", "loading_scene": "NONE, node_count,",
                "transparent": "\tgroup->node_matrix_count, &node0"}
FIRST_NODE = {"world_rt": "node0 = in->nodes[0] / 3;", "rt_export": "node0 = in->nodes[0] / 3;",
              "object_mesh": "node0 = in->nodes[0] / 3;", "loading_scene": "node = in->nodes[0] / 3;",
              "transparent": "nodes[0] = vertex->nodes[0] / 3;"}


def site_controls(site, path):
    bit, part, nodes, first = LOCAL_NODES_BIT[site], PART[site], READER_NODES[site], FIRST_NODE[site]
    tab = "\t\t" if site in ("world_rt", "loading_scene") else "\t"
    lookup = LOOKUPS[site]
    controls = {
        # the reader's lookup only for a part whose flag says it names its own nodes (the bug: the loaders clear it)
        f"{site}-lookup-by-flag": ((path, lookup, f"palette = NULL;\n{tab}palette_count = 0;\n{tab}if (TEST_FLAG({part}, "
                                    f"{bit}))\n{tab}\t{lookup}"), "palette"),
        # ... or none at all
        f"{site}-no-lookup": ((path, lookup, f"palette = NULL;\n{tab}palette_count = 0;"), "palette"),
        # ... or for every model, however few its nodes
        f"{site}-lookup-for-few": ((path, lookup, lookup.replace("model->nodes.count", "64").replace(
            "group->node_matrix_count", "64")), "few"),
        # ... or the part's nodes not read through it
        f"{site}-palette-unused": ((path, "model_part_palette_vertex_nodes(palette, palette_count,",
                                    "model_part_palette_vertex_nodes(NULL, 0,"), "mcc"),
        # a compressed vertex's nodes taken as their indices (not three times them)
        f"{site}-compressed-index": ((path, first, first.replace(" / 3", "")), "compressed"),
        # a node past what the reader holds kept (its frame's, rt_export.c's; object_mesh.c's 64)
        f"{site}-reader-nodes": ((path, nodes, nodes.replace("mesh->node_count,", "64,").replace(
            "group->node_matrix_count,", "64,").replace("node_count,", "64,")), "past"),
    }
    if site not in ("loading_scene", "transparent"):
        # its flag lost (a flagged part without a palette not on its centroid's node)
        controls[f"{site}-flag-unused"] = ((path, f"TEST_FLAG(part->flags, {bit}), part->centroid_primary_node_index,",
                                            "FALSE, part->centroid_primary_node_index,"), "centroid")
    if site != "loading_scene":
        # its nodes swapped
        controls[f"{site}-nodes-swapped"] = ((path, "&node0, &node1, &weight);", "&node1, &node0, &weight);"),
                                             "palette")
    return controls


CONTROLS = dict(HELPER_CONTROLS)
for _site, _path in READERS:
    CONTROLS.update(site_controls(_site, _path))


def source(path, fault):
    text = read(path)
    if fault and fault[0] == path:
        text = mutated(text, fault[1], fault[2])
    return text


def generated(site=None, fault=None):
    geometry = read("source/rasterizer/rasterizer_geometry.h")
    types = read("source/rasterizer/rasterizer_model_types.h")
    helpers = source(HELPERS, fault)
    world = "\n".join([
        f"#define RASTERIZER_MAXIMUM_NODES_PER_MODEL "
        f"{constant(read('source/rasterizer/rasterizer.h'), 'RASTERIZER_MAXIMUM_NODES_PER_MODEL')}",
        enum_with(geometry, "_rasterizer_vertex_type_model_compressed"),
        enum_with(geometry, "_triangle_buffer_type_precompiled_strip"),
        structure(geometry, "vertex_buffer"), structure(geometry, "triangle_buffer"),
        structure(types, "model_vertex_uncompressed"), structure(types, "model_vertex_compressed"),
        function(helpers, "model_part_palette"), function(helpers, "model_part_palette_vertex_nodes")]) + "\n"
    if site == "world_rt":
        game = source(WORLD_RT, fault)
        header = read("port/linux/include/world_rt.h")
        code = [enum_with(header, "WORLD_RT_SURFACES_OPAQUE")] + \
            [structure(header, name) for name in ("world_rt_source_vertex", "world_rt_source_map",
                                                  "world_rt_source_material", "world_rt_source_mesh")] + \
            [enum_with(game, "_world_rt_shader_type_environment"), enum_with(game, "_world_rt_model_part_local_nodes_bit"),
             structure(game, "world_rt_model_part"), structure(game, "world_rt_model_shader_reference"),
             function(game, "model_part_add")]
    elif site == "rt_export":
        game = source(RT_EXPORT, fault)
        code = [enum_with(game, "_rt_export_part_local_nodes_bit"),
                f"#define RT_EXPORT_VERTEX_FLOATS {constant(game, 'RT_EXPORT_VERTEX_FLOATS')}",
                structure(game, "rt_export_mesh"), structure(game, "rt_export_model_part"),
                structure(game, "rt_export_model_shader_reference")] + \
            [function(game, name) for name in ("mesh_vertex", "mesh_face", "apply", "model_part_append")]
    elif site == "object_mesh":
        game = source(OBJECT_MESH, fault)
        header = read("port/linux/game/object_mesh.h")
        code = [enum_with(header, "OBJECT_MESH_MAXIMUM_NODES"), structure(header, "object_mesh_vertex"),
                structure(header, "object_mesh"), enum_with(game, "_object_mesh_part_local_nodes_bit"),
                structure(game, "object_mesh_model_geometry_part"),
                structure(game, "object_mesh_model_shader_reference"), function(game, "object_mesh_add_part")]
    elif site == "loading_scene":
        game = source(LOADING_SCENE, fault)
        header = ("loading_scene.h", read("port/linux/src/loading_scene.h"))
        code = ['#include "loading_scene.h"', enum_with(game, "_loading_scene_part_stripped_bit"),
                structure(game, "loading_scene_builder"), structure(game, "loading_scene_model_geometry_part"),
                structure(game, "loading_scene_model_shader_reference")] + \
            [function(game, name) for name in ("loading_scene_reserve", "loading_scene_add_part")]
    elif site == "transparent":
        game = source(TRANSPARENT, fault)
        code = [function(game, "transparent_model_world_bounds")]
    else:
        code = []
    site_define = f"#define SITE_{site.upper()} 1\n" if site else ""
    files = (("site.inc", site_define), ("palette_world.inc", world), ("under_test.inc", "\n".join(code) + "\n"))
    return files + ((header,) if site == "loading_scene" else ())


@pytest.mark.parametrize("case", HELPER_CASES)
def test_helpers(case):
    status, output = run(build("model_part_palette", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("site", SITES)
@pytest.mark.parametrize("case", SITE_CASES)
def test_reader(site, case):
    status, output = run(build("model_part_palette", generated(site)), case)
    assert status == 0, output


def test_readers_take_the_helpers():
    """Every reader of a part's posed vertices asks for its palette once a part, by its vertex buffer, and reads each
    vertex's nodes through it; none asks a loader on its own (the raster's own lookup aside)."""
    for site, path in READERS:
        text = read(path)
        assert text.count(LOOKUPS[site]) == 1, path
        assert text.count("model_part_palette_vertex_nodes(palette, palette_count,") == 1, path
        assert not re.search(r"\b(custom_edition_part_palette|mcc_cache_part_palette)\(", text), path


@pytest.mark.parametrize("control", CONTROLS)
def test_negative_control(control):
    fault, case = CONTROLS[control]
    site = next((name for name in SITES if control.startswith(name + "-")), None)
    status, output = run(build("model_part_palette", generated(site, fault)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it\n{output}"
