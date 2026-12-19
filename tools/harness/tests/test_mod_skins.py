"""A mod's model skin (port/linux/game/mod_skins.c, docs/mods.md): the real mod_skins.c reading skin files (four
joints and weights a vertex) and refusing those that are not the model's parts' or the rig's bones', and the tests'
CPU skinning of compressed vertices (mod_skin_reference.h), the reference a renderer's skinning of the same vertices
is checked against.

- read: a skin of two parts taken, each part's vertices found, and no part outside them;
- refused: a skin of other parts, other vertices, another magic, a short or long file (cut inside a part's count, a
  middle part claiming a vertex more than the file holds), a joint past the rig's bones, a joint of no
  weight not 0 (an exporter's stray index), weights not summing to 255, another version, or its 2 bytes of 0 not 0;
- size: the memory a skin is counted as taking (against the mods') is what was allocated for it;
- skin: vertices blended by the palette (positions by the whole matrices, directions by their rotations, of unit
  length), their texture coordinates kept, drawn with node 0 alone."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run  # noqa: E402

CASES = ["read", "refused", "size", "skin"]
NEGATIVE_CONTROLS = {
    # weights not checked: a vertex weighing less than a whole is taken
    "weights-unchecked": (("\t\t\tif (sum != 255)", "\t\t\tif (0)"), "refused"),
    # the normal skinned by the whole matrix's translation too: not a direction
    "normal-translated": (("r[row] = m[row * 4 + 0] * v[0] + m[row * 4 + 1] * v[1] + m[row * 4 + 2] * v[2];",
                           "r[row] = m[row * 4 + 0] * v[0] + m[row * 4 + 1] * v[1] + m[row * 4 + 2] * v[2] + "
                           "m[row * 4 + 3];"), "skin"),
    # a joint past the rig's bones taken: read past the palette
    "joints-unchecked": (("? vertex->joints[joint] >= bone_count :", "? 0 :"), "refused"),
    # a joint one past the rig's last bone taken
    "joints-off-by-one": (("? vertex->joints[joint] >= bone_count :", "? vertex->joints[joint] > bone_count :"),
                          "refused"),
    # a joint of no weight not checked: an exporter's stray index taken
    "zero-weight-unchecked": ((": vertex->joints[joint] != 0)", ": 0)"), "refused"),
    # the 2 bytes after the version not checked
    "reserved-unchecked": ((" ||\n\t\tread_u16(bytes + 6) != 0)", ")"), "refused"),
    # the memory counted without the parts' tables
    "size-undercounted": (("(size_t)(skin->part_count + 1) * 2 * sizeof(long) +", ""), "size"),
    # a file longer than its parts taken
    "end-unchecked": (("\tif (cursor != size)\n\t\treturn NULL;", "\t(void)cursor;"), "refused"),
    # a part of other vertices taken
    "counts-unchecked": (("\t\tif ((long)count != part_vertex_counts[part])\n\t\t\treturn NULL;", "\t\t;"),
                         "refused"),
    # another version taken
    "version-unchecked": (("read_u16(bytes + 4) != MOD_SKIN_VERSION ||", ""), "refused"),
    # its parts' count not the model's taken
    "parts-unchecked": (("if ((long)read_u32(bytes + 8) != part_count || part_count < 0)", "if (part_count < 0)"),
                        "refused"),
    # a direction left at the blended matrix's scale
    "unnormalized": (("\tr[0] /= length;\n\tr[1] /= length;\n\tr[2] /= length;\n", ""), "skin"),
    # the vertex left on its own nodes: drawn skinned twice
    "nodes-kept": (("\t\ttarget[28] = 0;\n\t\ttarget[29] = 0;\n\t\tmemcpy(target + 30, &weight, 2);", "\t\t(void)weight;"),
                   "skin"),
}


def generated(fault=None):
    code = read("port/linux/game/mod_skins.c")
    reference = read("tools/harness/tests/mod_skin_reference.h")
    if fault and fault[0] in reference:
        reference = mutated(reference, *fault)
    elif fault:
        code = mutated(code, *fault)
    return (("mod_skins.h", read("port/linux/game/mod_skins.h")), ("under_test.inc", code),
            ("mod_skin_reference.inc", reference))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("mod_skins", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("mod_skins", generated(fault)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
