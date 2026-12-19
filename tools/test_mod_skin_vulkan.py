"""A mod's model's parts skinned to its rig's bones by the Vulkan renderer (port/linux/vulkan/xgpu_vulkan_mod_skin.c,
lt/mod_skin.comp), without Vulkan or a GPU:

- kernel: lt/mod_skin.glsl, the kernel's arithmetic, built as C from its very text, against the CPU's reference
  (tools/harness/tests/mod_skin_reference.h's mod_skin_vertices), bit for bit, on fixtures
  (port/linux/vulkan/tests/mod_skin_kernel_test.c);
- plan: the records kept (a part's joints, the palette, the part drawn), which draws are a part's (its vertex
  stream in the part's vertices, by the mirror), and the rings the palettes and skinned vertices take
  (port/linux/vulkan/tests/mod_skin_plan_test.c over xgpu_vulkan_mod_skin_plan.c);
- glsl: lt/mod_skin.comp compiles;
- motion: the SPIR-V emitter's vertex shader of a skinned part's motion variant (xgpu_spirv_options'
  motion_previous_position; port/linux/vulkan/tests/mod_skin_motion_shader.c), run on the CPU
  (tools/world_ao_light/spirv_run.py): its vertices skinned now and by the frame before's palette, drawn with node 0
  the identity, have the motion a model's draw by its nodes has for the same change of pose; the stock variant (no
  input of its own) moves them with the camera alone;
- controls: each a fault in the kernel's, the plan's or the emitter's text the tests must catch.
"""

import os
from pathlib import Path
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parent.parent
VULKAN = ROOT / "port/linux/vulkan"
KERNEL = VULKAN / "lt/mod_skin.glsl"
PLAN = VULKAN / "xgpu_vulkan_mod_skin_plan.c"
SPIRV = ROOT / "port/linux/src/xgpu_spirv.c"
EMITTER = ["xgpu.h", "xgpu_backend.h", "xgpu_hdr.h", "xgpu_shader.h", "xgpu_spirv.h", "xgpu_stream.h", "nv2a_vsh.c",
           "nv2a_psh.c", "xgpu_text.c", "xgpu_spirv.c"]

# (a fault in a file's text, the test that must fail)
CONTROLS = {
    # a joint's weight out of 256, not 255
    "weight-256": (KERNEL, "MOD_SKIN_FLOAT(weight) * (1.0f / 255.0f)", "MOD_SKIN_FLOAT(weight) * (1.0f / 256.0f)",
                   "kernel"),
    # a joint past the palette's bones read
    "bones-unchecked": (KERNEL, "if (weight == 0u || bone >= bones)", "if (weight == 0u || bone >= bones + 4u)", "kernel"),
    # the rows read as columns
    "transposed": (KERNEL, "q[row] = m[row * 4 + 0] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3];",
                   "q[row] = m[0 * 4 + row] * p[0] + m[1 * 4 + row] * p[1] + m[2 * 4 + row] * p[2] + m[row * 4 + 3];",
                   "kernel"),
    # the directions not sign-extended
    "unsigned-directions": (KERNEL, "\tif (i >= 0x400)\n\t\ti -= 0x800;\n", "", "kernel"),
    # the directions not of unit length
    "unnormalized": (KERNEL, "\tr[0] /= length;\n", "", "kernel"),
    # the second joint's bone read from the first's half
    "joint-halves": (KERNEL, ">> (16 * (joint % 2))) & 0xffffu;", ">> 0) & 0xffffu;", "kernel"),
    # the node weight not all the first's
    "node-weight": (KERNEL, "MOD_SKIN_OUT(at + 7u) = 0x7fff0000u;", "MOD_SKIN_OUT(at + 7u) = 0x3fff0000u;", "kernel"),
    # a draw found past its part's vertices
    "plan-past": (PLAN, "\t\tbytes > (plan->draw_count - into / MOD_SKIN_PLAN_VERTEX_BYTES) * MOD_SKIN_PLAN_VERTEX_BYTES)",
                  "\t\t0)", "plan"),
    # a draw of another segment found
    "plan-segment": (PLAN, "segment != plan->draw_segment ||", "(segment != plan->draw_segment && segment != 4) ||", "plan"),
    # a draw between the part's vertices found
    "plan-between": (PLAN, "\tif (into % MOD_SKIN_PLAN_VERTEX_BYTES || ", "\tif (", "plan"),
    # a part named of another count found
    "plan-count": (PLAN, "\tif (!part || part->count != plan->draw_count)", "\tif (!part)", "plan"),
    # a draw found with no palette
    "plan-no-palette": (PLAN, "\tif (!plan->bones || !plan->draw_key", "\tif (!plan->draw_key", "plan"),
    # joints sent again alike replaced (the renderer's made again each time)
    "plan-resent-replaced": (PLAN, "\tif (part && count && data && part->count == count &&", "\tif (0 && part && count && data && part->count == count &&", "plan"),
    # a part let go kept
    "plan-kept": (PLAN, "\tif (part)\n\t\tpart_release(plan, part);\n\t/* (count 0: let go) */\n\tif (!count || !data)",
                  "\tif (part && count)\n\t\tpart_release(plan, part);\n\t/* (count 0: let go) */\n\tif (!count || !data)", "plan"),
    # the most recently drawn put out
    "plan-newest-out": (PLAN, "if (plan->parts[index].used < oldest->used)", "if (plan->parts[index].used > oldest->used)", "plan"),
    # a ring's range taken up to the tail (taken for an empty ring)
    "ring-up-to-tail": (PLAN, "\telse if (start < ring->tail && bytes < ring->tail - start)", "\telse if (start < ring->tail && bytes <= ring->tail - start)", "plan"),
    # ranges free before the GPU is past them
    "ring-early": (PLAN, "ring->mark_serial[ring->mark_first] <= completed)", "ring->mark_serial[ring->mark_first] <= completed + 1)", "plan"),
    # more submissions than the marks hold
    "ring-marks": (PLAN, "\t\t(ring->mark_count == MOD_SKIN_PLAN_RING_MARKS && ring->mark_serial[last] != serial))", "\t\t0)", "plan"),
    # the texture coordinates not kept
    "texcoords-lost": (KERNEL, "MOD_SKIN_OUT(at + 6u) = MOD_SKIN_PART(at + 6u);", "MOD_SKIN_OUT(at + 6u) = 0u;", "kernel"),
    # the frame before's palette of other bones than the palette's taken
    "previous-other-bones": (PLAN, "data && count && count == plan->bones ? count : 0;", "data && count ? count : 0;",
                             "plan"),
    # the frame before's palette kept past the next palette (another object's)
    "previous-kept": (PLAN, "\t\t/* (the frame before's none until it is given) */\n\t\tplan->previous_bones = 0;\n", "",
                      "plan"),
    # never skinned by the frame before's palette
    "previous-unskinned": (PLAN, "uint32_t kinds = plan->previous_bones ? 2 : 1, kind, index;",
                           "uint32_t kinds = 1, kind, index;", "plan"),
    # skinned by this frame's palette for the frame before's
    "previous-palette": (PLAN, "job->palette = (const float (*)[12])(kind ? plan->previous : plan->palette);",
                         "job->palette = (const float (*)[12])plan->palette;", "plan"),
    # the frame before's palette found where this frame's is
    "previous-ring-place": (PLAN, "\t\t\tjob->palette_at = plan->previous_ring_at;", "\t\t\tjob->palette_at = plan->palette_ring_at;",
                            "plan"),
    # with no frame before's, its positions of the frame before none of the part's
    "previous-at-own": (PLAN, "\tif (kinds == 1)\n\t\ttaken.previous_at = taken.at;\n", "", "plan"),
    # a skinning counted that a ring had no room for the rest of
    "partial-counted": (PLAN, "\t\t*at = job->out_at;\n\t}", "\t\t*at = job->out_at;\n\t\tpart->skinned_serial = serial;\n"
                        "\t\tpart->skinned_palette = plan->palette_number;\n\t}", "plan"),
    # the motion variant run again from v0 (its own input declared, unread): the camera's motion alone
    "motion-from-v0": (SPIRV, "\tif (motion_previous_position)\n\t\tinitial.inputs[0] = load(&m, m.t_v4, motion_previous_position);\n",
                       "", "motion"),
    # the frame before's position read in this frame's place too
    "motion-both": (SPIRV, "\tinitial = state;\n\tif (motion_previous_position)\n\t\tinitial.inputs[0] = load(&m, m.t_v4, motion_previous_position);\n",
                    "\tif (motion_previous_position)\n\t\tstate.inputs[0] = load(&m, m.t_v4, motion_previous_position);\n"
                    "\tinitial = state;\n", "motion"),
}


def compiler():
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc:
        pytest.skip("needs a C compiler")
    return cc


def build_and_run(tmp_path, test, sources, replaced=None):
    """the test built (its sources copied, one with a fault when replaced: (file, old, new)) and run"""
    folder = tmp_path / "tree"
    (folder / "lt").mkdir(parents=True, exist_ok=True)
    (folder / "tests").mkdir(exist_ok=True)
    (folder / "game").mkdir(exist_ok=True)
    copies = {KERNEL: folder / "lt/mod_skin.glsl", PLAN: folder / PLAN.name,
              VULKAN / "xgpu_vulkan_mod_skin_plan.h": folder / "xgpu_vulkan_mod_skin_plan.h",
              ROOT / "port/linux/game/mod_skins.h": folder / "game/mod_skins.h",
              ROOT / "tools/harness/tests/mod_skin_reference.h": folder / "tests/mod_skin_reference.h",
              VULKAN / "tests" / test: folder / "tests" / test}
    for source, copy in copies.items():
        text = source.read_text()
        if replaced and replaced[0] == source:
            assert text.count(replaced[1]) == 1, replaced[1]
            text = text.replace(replaced[1], replaced[2])
        copy.write_text(text)
    # (the tree's layout as the tests include it: ../lt, ../../game)
    (tmp_path / "game").mkdir(exist_ok=True)
    shutil.copy(folder / "game/mod_skins.h", tmp_path / "game/mod_skins.h")
    binary = tmp_path / test.replace(".c", "")
    subprocess.run([compiler(), "-std=gnu11", "-O1", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", f"-I{folder}", str(folder / "tests" / test),
                    *[str(folder / source) for source in sources], "-o", str(binary), "-lm"], check=True)
    return subprocess.run([str(binary)], capture_output=True, text=True)


def test_kernel(tmp_path):
    run = build_and_run(tmp_path, "mod_skin_kernel_test.c", [])
    assert run.returncode == 0, run.stdout + run.stderr


def test_plan(tmp_path):
    run = build_and_run(tmp_path, "mod_skin_plan_test.c", [PLAN.name])
    assert run.returncode == 0, run.stdout + run.stderr


def test_glsl(tmp_path):
    glslang = os.environ.get("GLSLANG_VALIDATOR") or shutil.which("glslangValidator")
    pinned = ROOT / "build/glslang-16.6.0/StandAlone/glslang"
    if not glslang and pinned.is_file():
        glslang = str(pinned)
    if not glslang:
        pytest.skip("needs glslangValidator")
    made = subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", f"-I{VULKAN / 'lt'}",
                           str(VULKAN / "lt/mod_skin.comp"), "-o", str(tmp_path / "mod_skin.spv")],
                          capture_output=True, text=True)
    assert made.returncode == 0, made.stdout + made.stderr


def motion_modules(tmp_path, replaced=None):
    """mod_skin_motion_shader.c's modules (stock.spv, skinned.spv), the emitter's text with a fault when replaced"""
    source = tmp_path / "src"
    source.mkdir(parents=True, exist_ok=True)
    for name in EMITTER:
        text = (ROOT / "port/linux/src" / name).read_text()
        if replaced and replaced[0].name == name:
            assert text.count(replaced[1]) == 1, replaced[1]
            text = text.replace(replaced[1], replaced[2])
        (source / name).write_text(text)
    pdb = (ROOT / "port/include/xdk/xdk_pdb.h").read_text()
    enums = pdb.split("/* ---------- enumerations", 1)[1].split("/* ---------- structures and unions", 1)[0]
    (tmp_path / "xdk_enums.h").write_text("/* ---------- enumerations" + enums)
    binary = tmp_path / "mod_skin_motion_shader"
    subprocess.run([compiler(), "-std=gnu99", "-O1", "-w", f"-I{tmp_path}", f"-I{ROOT / 'tools/msl_corpus/stub'}",
                    f"-I{source}", str(VULKAN / "tests/mod_skin_motion_shader.c"),
                    *[str(source / name) for name in EMITTER if name.endswith(".c")], "-o", str(binary), "-lm"],
                   check=True)
    subprocess.run([str(binary), str(tmp_path)], check=True)
    validator = shutil.which("spirv-val")
    if validator:
        for name in ("stock", "skinned"):
            subprocess.run([validator, "--target-env", "vulkan1.1", str(tmp_path / f"{name}.spv")], check=True)
    return tmp_path / "stock.spv", tmp_path / "skinned.spv"


def run_vertex(path, inputs):
    """a vertex shader run on the CPU: its motion's positions (xMotionCurrent, xMotionPrevious)"""
    import struct
    import sys
    sys.path.insert(0, str(ROOT / "tools/world_ao_light"))
    import spirv_run
    data = path.read_bytes()
    words = list(struct.unpack(f"{len(data) // 4}I", data))
    outputs = []
    for name in ("xMotionCurrent", "xMotionPrevious"):
        module = spirv_run.Module(words)
        # (spirv_run hands back what is stored to "fragment_color": the output asked for)
        for identifier, variable in list(module.names.items()):
            if variable == "fragment_color":
                module.names[identifier] = "_"
            if variable == name:
                module.names[identifier] = "fragment_color"
        outputs.append(spirv_run.run(module, inputs, None))
    return outputs


def f32(value):
    import struct
    return struct.unpack("f", struct.pack("f", value))[0]


def transform(rows, point):
    """a 3x4 node's rows on a point, in floats as a GPU sums them"""
    out = []
    for row in rows:
        total = 0.0
        for a, b in zip(row, list(point) + [1.0]):
            total = f32(total + f32(a * b))
        out.append(total)
    return out


# the world to the clip, this frame and the frame before (the camera turned and moved); a node posed this frame and
# the frame before (the forearm turned 20 degrees and the object moved: the pose's change)
CLIP_NOW = [[1.2, 0.0, 0.1, 0.3], [0.0, 1.6, 0.2, -0.1], [0.0, 0.0, 1.0, -0.2], [0.0, 0.05, 1.0, 2.0]]
CLIP_BEFORE = [[1.19, 0.0, 0.14, 0.25], [0.0, 1.6, 0.21, -0.12], [0.0, 0.0, 1.0, -0.2], [0.0, 0.05, 1.0, 2.1]]
NODE_NOW = [[0.9397, -0.3420, 0.0, 0.31], [0.3420, 0.9397, 0.0, -0.4], [0.0, 0.0, 1.0, 1.2]]
NODE_BEFORE = [[1.0, 0.0, 0.0, 0.25], [0.0, 1.0, 0.0, -0.42], [0.0, 0.0, 1.0, 1.21]]
IDENTITY = [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0]]
POINTS = [(0.1, 0.2, 0.3), (-0.4, 0.05, 0.9), (0.33, -0.21, -0.6), (0.0, 0.0, 0.0)]


def registers(node_now, node_before):
    """the constants' block: this frame's registers, then the frame before's (xgpu_spirv.c's motion)"""
    c = [[0.0] * 4 for _ in range(384)]
    for row in range(4):
        c[row], c[192 + row] = CLIP_NOW[row], CLIP_BEFORE[row]
    for row in range(3):
        c[60 + row], c[192 + 60 + row] = node_now[row], node_before[row]
    return [c]


def motion_of(modules):
    """for each point: the motion's positions drawn by its node (stock), and skinned (its vertices skinned now and
    by the frame before's palette, node 0 the identity) by the stock variant and the skinned part's"""
    stock, skinned = modules
    found = []
    for point in POINTS:
        by_node = run_vertex(stock, {"c": registers(NODE_NOW, NODE_BEFORE), "v0": list(point) + [1.0]})
        now, before = transform(NODE_NOW, point), transform(NODE_BEFORE, point)
        inputs = {"c": registers(IDENTITY, IDENTITY), "v0": now + [1.0], "xPreviousPosition": before + [1.0]}
        found.append((by_node, run_vertex(stock, inputs), run_vertex(skinned, inputs)))
    return found


def close(a, b):
    return all(abs(x - y) <= 1e-5 * max(1.0, abs(x), abs(y)) for x, y in zip(a, b))


def test_motion(tmp_path):
    for by_node, stock_variant, skinned_variant in motion_of(motion_modules(tmp_path)):
        # (this frame's position: the same, whichever variant)
        assert close(skinned_variant[0], by_node[0]) and close(stock_variant[0], by_node[0])
        # the frame before's: the skinned part's variant's as its nodes have it ...
        assert close(skinned_variant[1], by_node[1]), (skinned_variant, by_node)
        # ... the stock variant's the camera's alone (the ghost the variant takes away)
        assert not close(stock_variant[1], by_node[1])
    # (the stock variant has no input of its own: its module as before)
    assert b"xPreviousPosition" not in (tmp_path / "stock.spv").read_bytes()
    assert b"xPreviousPosition" in (tmp_path / "skinned.spv").read_bytes()


@pytest.mark.parametrize("control", CONTROLS)
def test_negative_control(tmp_path, control):
    file, old, new, which = CONTROLS[control]
    if which == "motion":
        try:
            found = motion_of(motion_modules(tmp_path, (file, old, new)))
        except subprocess.CalledProcessError:
            return
        assert not all(close(skinned[1], by_node[1]) and close(skinned[0], by_node[0])
                       for by_node, _, skinned in found), f"the fault ({control}) was not caught"
        return
    if which == "kernel":
        run = build_and_run(tmp_path, "mod_skin_kernel_test.c", [], (file, old, new))
    else:
        run = build_and_run(tmp_path, "mod_skin_plan_test.c", [PLAN.name], (file, old, new))
    assert run.returncode != 0, f"the fault ({control}) was not caught: {run.stdout}"
