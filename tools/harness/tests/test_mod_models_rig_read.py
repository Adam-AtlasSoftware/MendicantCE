"""A mod's model's rig read against the map's nodes (port/linux/game/mod_models.c's model_rig_read and
rig_matrix_rows, docs/mods.md): mod_models.c's own code over the real mod_rigs.c, with a stub node block.

- parent: a node whose parent is out of range (past the block, or itself) is taken as a root, not passed on to
  refuse the rig;
- matrix: a node's bind is its default inverse's inverse, in the rig's rows: scaled and turned, each element where
  the rig reads it;
- cap: a rig of the cap's size (1 MB) is read; one of a byte more is refused unread.
No game data, GPU or game state."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, ROOT, build, function, mutated, read, run  # noqa: E402

CASES = ["parent", "matrix", "cap"]
CONTROLS = {
    # a node's parent passed on as the tag has it
    "parent-raw": (("VALID_INDEX(node->parent_node_index, node_index) ? node->parent_node_index : -1",
                    "node->parent_node_index"), "parent"),
    # the rows transposed
    "rows-transposed": (("\trows[1] = scale * matrix->left.i;", "\trows[1] = scale * matrix->forward.j;"), "matrix"),
    # the scale left out
    "rows-unscaled": (("\treal scale = matrix->scale;", "\treal scale = 1.0f;"), "matrix"),
    # no cap
    "no-cap": (("\tif (size > MOD_RIG_FILE_MAXIMUM_SIZE)\n\t{", "\tif (0)\n\t{"), "cap"),
}


def generated(fault=None):
    code = read("port/linux/game/mod_models.c")
    text = function(code, "rig_matrix_rows") + "\n\n" + function(code, "model_rig_read") + "\n"
    if fault:
        text = mutated(text, *fault)
    rigs = read("port/linux/game/mod_rigs.c").replace(
        '#include "../../third_party/jsmn/jsmn.h"', '#include "%s"' % (ROOT / "port/third_party/jsmn/jsmn.h"))
    return (("mod_rigs.h", read("port/linux/game/mod_rigs.h")), ("mod_rigs.inc", rigs), ("under_test.inc", text))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("mod_models_rig_read", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", CONTROLS)
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("mod_models_rig_read", generated(fault)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) did not fail '{case}': {output}"
