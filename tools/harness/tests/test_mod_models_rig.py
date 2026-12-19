"""A mod's model's rig as each draw poses it (port/linux/game/mod_models.c's mod_models_rig_pose, docs/mods.md):
mod_models.c's own glue over the real mod_rigs.c, against a world of one object.

- none: a model with no rig (or whose rig was left out) has no bones, and nothing is kept for it;
- palette: a rigged model's draw has its bones' skin matrices, its nodes' as drawn;
- once: drawn again in a frame from another pose (a reflection, the legs alone), the object's own draw is the same
  bits: its springs step once a frame;
- object_pose: drawn only from other poses, its springs step from the object's own pose;
- first_person: a model not the object's own (its first-person model) steps from the pose drawn, and the object's
  nodes are not read for it;
- keys: the springs' state is per object and model, none for no object, and forgotten as the game state is
  rewritten (a checkpoint's revert);
- motion: the object's palette of the frame before sent beside its draw's where its motion is kept with a frame
  before (display.temporal_aa, the ray-traced lighting's guides), and none else.
No game data, GPU or game state."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import (CHECK_FAILED, ROOT, build, enum_with, function, inline, mutated, needs_32_bit_abi, read,  # noqa: E402
                     run, structure)

CASES = ["none", "palette", "once", "object_pose", "first_person", "keys", "queued", "pool", "many", "inputs",
         "short_object", "stream", "restart", "inverse", "motion"]
FUNCTIONS = ["rig_matrix_rows", "rig_object_pose", "rig_palette_new", "rig_palette_find", "mod_models_rig_pose",
             "mod_models_game_state_rewritten", "mod_models_rig_drawn", "mod_models_rig_copied",
             "mod_models_rig_palette", "mod_models_rig_pool_released", "rig_motion_previous", "mod_models_rig_skinning",
             "mod_models_part_skin",
             "mod_models_rig_part"]
CONTROLS = {
    # stepped from the pose drawn, not the object's own: another draw first steps the springs from its pose
    "draw-pose-steps": (("\t\tif (!rig_object_pose(override->model, model_index, object_index, node_count, nodes))",
                         "\t\tif (TRUE)"), "object_pose"),
    # the object's pose read for a model not its own (its first-person model's nodes are not the object's)
    "model-unchecked": (("if (!definition || definition->object.model.index != model_index ||",
                         "if (!definition ||"), "first_person"),
    # the springs' state per object alone: the object's model and its first-person model share it
    "key-without-model": (("((unsigned long long)(unsigned long)model_index & 0xffffffffULL);", "0;"), "keys"),
    # stepped by every draw: the evaluation of each draw steps (as before), another pose disturbs the springs
    "draw-steps": (("mod_rig_evaluate(rig, mod_models_globals.rig_states, &instance, palette->matrices, NULL)",
                    "mod_rig_step(rig, mod_models_globals.rig_states, &instance, palette->matrices, NULL)"),
                   "once"),
    # the springs kept through a revert
    "rewritten-kept": (("\t\tmod_rig_states_clear(mod_models_globals.rig_states);\n\t}\n",
                        "\t}\n"), "keys"),
    # a draw's palette kept by its node matrices once it is over: a later draw at the same stack finds it
    "drawn-kept": (("\twhile ((entry = rig_palette_find(skin_matrices)) != NULL)\n\t{\n\t\tentry->key = NULL;",
                    "\twhile ((entry = rig_palette_find(skin_matrices)) != NULL)\n\t{\n\t\tbreak;"), "palette"),
    # a queued draw's copy not given the palette
    "copy-unfound": (("\tcopied = rig_palette_new(copy, bone_count);", "\tcopied = NULL;"), "queued"),
    # the palettes of the frame before found
    "frame-kept": (("mod_models_globals.rig_palette_frame != render.frame_index)\n\t\treturn NULL;",
                    "0)\n\t\treturn NULL;"), "queued"),
    # a copy's place in the pool taken as a new draw's without forgetting what was copied there before
    "copy-place-kept": (("\tmod_models_rig_drawn(copy);\n\tentry = rig_palette_find(skin_matrices);",
                         "\tentry = rig_palette_find(skin_matrices);"), "pool"),
    # the pool's copies found after it is released
    "pool-unreleased": (("\t\tif (entry->copy == RIG_COPY_QUEUED || (window_too && entry->copy == RIG_COPY_WINDOW))",
                         "\t\tif (0)"), "pool"),
    # the window's copies released with the queue's
    "window-released": (("(window_too && entry->copy == RIG_COPY_WINDOW)", "(entry->copy == RIG_COPY_WINDOW)"),
                        "pool"),
    # an object of fewer nodes than its model read as its pose
    "size-unchecked": (("||\n\t\tobject->object.node_matrices.size < node_count * (long)sizeof(real_matrix4x3))", ")"),
                       "short_object"),
    # the clock at the tick, not drawn between the ticks
    "no-interpolation": (("ticks = (double)game_time_get() - (double)render_interpolation_ticks_behind();",
                          "ticks = (double)game_time_get();"), "inputs"),
    # each frame's table kept growing
    "frame-not-reset": (("\t\tmod_models_globals.rig_palette_count = 0;\n\t}\n\tif (mod_models_globals.rig_palette_count == "
                         "mod_models_globals.rig_palette_capacity)",
                         "\t}\n\tif (mod_models_globals.rig_palette_count == mod_models_globals.rig_palette_capacity)"),
                        "many"),
    # a pose that could not be worked out left found
    "failed-found": (("\t\tpalette->key = NULL;\n\t\treturn 0;", "\t\treturn 0;"), "none"),
    # a table entry a copy had kept as a copy for a draw's own palette
    "new-not-unmarked": (("\tentry->copy = RIG_COPY_NONE;\n", ""), "pool"),
    # a part's joints sent every draw
    "joints-every-draw": (("\t\t\tmade->skin_sent[index] = TRUE;\n", "\t\t\t;\n"), "stream"),
    # the palette's end not sent: a rigless model's draws skinned by the last
    "palette-kept": (("\t\txgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_PALETTE, 0, NULL, 0, -1, 0);\n", ""), "stream"),
    # a part with no skin left named as the last one
    "part-kept": (("\tif (key != mod_models_globals.rig_part_sent ||", "\tif ((key && key != mod_models_globals.rig_part_sent) ||"),
                  "stream"),
    # a part's joints not sent again once the renderer's stream begins again
    "restart-joints-kept": (("\t\tmemset(made->skin_sent, 0, (size_t)made->part_count);\n", "\t\t;\n"), "restart"),
    # the part's name not sent again then (the last one's)
    "restart-name-kept": (("key != mod_models_globals.rig_part_sent || serial != mod_models_globals.rig_sent_serial",
                           "key != mod_models_globals.rig_part_sent"), "restart"),
    # a part's draws named without the place of its vertices
    "place-left-out": (("\t\tif (key && !d3d8_vertex_buffer_place(", "\t\tif (key || !d3d8_vertex_buffer_place("),
                       "stream"),
    # the part's place looked for by other bytes than its vertices'
    "place-size": (("(unsigned long)count * sizeof(struct model_vertex_compressed), &segment", "(unsigned long)count, &segment"),
                   "stream"),
    # a rig without a skin posed (its palette worked out, which nothing reads)
    "skinless-posed": ((" || !override->model->skin || !skin_matrices)", " || !skin_matrices)"), "stream"),
    # a queued draw's copy not of its model: not skinned
    "copy-model-lost": (("\t\tcopied->model = model;", "\t\tcopied->model = NULL;"), "stream"),
    # a palette sent without the part named again: a second instance's draws not named
    "palette-part-kept": (("\t\tmod_models_globals.rig_model = entry->model;\n\t\tmod_models_globals.rig_part_sent = 0;",
                           "\t\tmod_models_globals.rig_model = entry->model;"), "stream"),
    # a part's joints counted as sent though they were not
    "unsent-counted": (("\t\tif (made->skin_sent && made->skin_sent[index])\n\t\t\tkey = (unsigned long)joints;",
                        "\t\tkey = (unsigned long)joints;"), "restart"),
    # a part's name counted as sent though it was not
    "unsent-name-counted": (("\t\tif (xgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_DRAW, key, NULL, key ? (unsigned long)count : 0, "
                             "segment,\n\t\t\toffset))", "\t\txgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_DRAW, key, NULL, "
                             "key ? (unsigned long)count : 0, segment,\n\t\t\toffset);"), "stream"),
    # the object's nodes taken as its skin matrices, without their default inverses
    "object-uninverted": (("\t\tmatrix4x3_multiply(&node_matrices[node_index], &node->runtime_default_inverse_matrix, &skin);",
                           "\t\tskin = node_matrices[node_index];"), "inverse"),
    # the object's functions not given to its rig
    "functions-zero": (("instance.functions[node_index] = function_values ? function_values[node_index] : 0.f;",
                        "instance.functions[node_index] = 0.f;"), "inputs"),
    # the camera not given to its rig
    "camera-zero": (("\tinstance.camera[0] = render.camera.position.x;", "\tinstance.camera[0] = 0.f;"), "inputs"),
    # the frame before's sent where the object's motion has none (a teleport)
    "previous-without-history": (("\treturn history && motion->history && motion->bone_count == entry->bone_count;",
                                  "\treturn motion->history && motion->bone_count == entry->bone_count;"), "motion"),
    # the object's palette of the frame kept from its last draw, not its first
    "previous-each-draw": (("\tif (motion->key != entry->object_key || motion->frame != render.frame_index)\n\t{\n\t\tfloat",
                            "\tif (1)\n\t{\n\t\tfloat"), "motion"),
    # a frame before taken across a gap
    "previous-across-gap": (("motion->frame + 1 == render.frame_index &&", "motion->frame < render.frame_index &&"),
                            "motion"),
    # the frame before's kept through a revert
    "previous-rewritten-kept": (("\tmod_models_globals.rig_motion_count = 0;\n", ""), "motion"),
    # a draw whose motion is not kept (a reflection) sent the frame before's
    "previous-unnamed": (("\tif (!entry->object_key || !motion_vectors_skinning_drawn((real_matrix4x3 const *)key, &history))",
                          "\t(void)motion_vectors_skinning_drawn((real_matrix4x3 const *)key, &history);\n\thistory = TRUE;\n"
                          "\tif (!entry->object_key)"), "motion"),
    # another object's palette taken for the object's
    "previous-other-object": (("\t\tif (mod_models_globals.rig_motions[index].key == entry->object_key)",
                               "\t\tif (1)"), "motion"),
    # the frame's palette not kept for the next (the frame before's the one before it)
    "previous-not-rolled": (("\t\tmotion->previous = motion->current;\n", ""), "motion"),
    # an object of no rig state given one
    "previous-no-object": (("palette->object_key = object_index != NONE ? object_key : 0;", "palette->object_key = object_key;"),
                           "motion"),
}


def generated(fault=None):
    math = read("source/math/real_math.h")
    code = read("port/linux/game/mod_models.c")
    rigs = read("port/linux/game/mod_rigs.c").replace(
        '#include "../../third_party/jsmn/jsmn.h"', '#include "%s"' % (ROOT / "port/third_party/jsmn/jsmn.h"))
    types = "\n".join([structure(math, "real_matrix4x3"), "typedef struct real_matrix4x3 real_matrix4x3;"])
    palette = structure(code, "rig_palette") + "\n" + structure(code, "rig_motion") + "\n" + enum_with(code, "RIG_COPY_NONE")
    layouts = structure(read("source/render/render.h"), "render_skinning")
    text = "\n".join([inline(math, "matrix4x3_multiply")] + [function(code, name) for name in FUNCTIONS])
    if fault:
        text = mutated(text, *fault)
    return (("types.inc", types + "\n"), ("palette.inc", palette + "\n"), ("layouts.inc", layouts + "\n"), ("mod_rigs.h", read("port/linux/game/mod_rigs.h")),
            ("mod_rigs.inc", rigs), ("mod_skins.h", read("port/linux/game/mod_skins.h")),
            ("mod_skins.inc", read("port/linux/game/mod_skins.c")), ("under_test.inc", text))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("mod_models_rig", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", CONTROLS)
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("mod_models_rig", generated(fault)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) did not fail '{case}': {output}"


@needs_32_bit_abi("the draw's skinning's size with the game's 32-bit pointers")
def test_stock_layouts():
    # the rig's palette is kept beside the draw: the skinning and the model's parameters keep the Xbox's layouts
    status, output = run(build("mod_models_rig", generated()), "layout")
    assert status == 0 and "render_skinning 8" in output, output
    sources = {path: read(path) for path in ["source/rasterizer/rasterizer_model_types.h", "source/models/models.c",
                                             "source/rasterizer/xbox/rasterizer_xbox_shadows.c",
                                             "source/game/game_engine_king.c"]}
    assert "sizeof(struct render_skinning) == 0x08" in sources["source/rasterizer/rasterizer_model_types.h"]
    for path, text in sources.items():
        assert "sizeof(struct rasterizer_model_begin_parameters) == 0xCC" in text, path


def test_stream_kinds():
    # mod_models.c's MOD_SKIN kinds are the stream's (port/linux/src/xgpu_stream.h)
    code, stream = read("port/linux/game/mod_models.c"), read("port/linux/src/xgpu_stream.h")
    for kind in ("PART", "PALETTE", "DRAW"):
        name = f"XGPU_STREAM_MOD_SKIN_{kind}"
        pattern = r"#define %s (\d+)u\b" % name
        assert re.search(pattern, code).group(1) == re.search(pattern, stream).group(1), name
