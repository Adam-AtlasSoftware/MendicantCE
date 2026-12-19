"""A mod's model's rig as the model is made or read again (port/linux/game/mod_models.c's model_rig_update,
docs/mods.md): mod_models.c's own code over the real mod_rigs.c, against stubs of the mods' files.

- taken: a rig beside the model is taken, its memory the mods' (counted once, given back as it goes), kept while its
  file is unchanged (not read again), read again when it changes or is another path, let go when it goes;
- refused: a rig naming a bone the model has not is left out with a warning, and still counted as left out (not read
  again) while its file is unchanged;
- memory: a rig past the mods' memory left is left out;
- other_mod: a rig of another mod than the model's is not the model's.
No game data, GPU or game state."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, ROOT, build, function, mutated, read, run  # noqa: E402

CASES = ["taken", "refused", "memory", "other_mod", "springs"]
CONTROLS = {
    # an unchanged rig left out counted as taken
    "unchanged-taken": (("\t\t*refused = made->rig == NULL;\n\t\treturn;", "\t\treturn;"), "refused"),
    # another mod's rig taken
    "any-mod": (("\tif (file != NONE && strcmp(port_mods_file_mod(file), port_mods_file_mod(made->file)))\n"
                 "\t\tfile = NONE;\n", ""), "other_mod"),
    # its memory not the mods'
    "memory-free": (("\tif (made->rig && !mods_memory_take(mod_rig_size(made->rig)))", "\tif (0)"), "memory"),
    # its memory not given back as it is read again or goes
    "memory-kept": (("\tmods_memory_give(made->rig_bytes);\n", ""), "taken"),
    # read again every time
    "always-read": (("made->rig_stamp[1] == stamp[1] &&", "made->rig_stamp[1] == stamp[1] + 1 &&"), "taken"),
    # its objects' springs kept as it is read again
    "springs-kept": (("\tif (mod_models_globals.rig_states)\n\t\tmod_rig_states_forget(mod_models_globals.rig_states, "
                      "(unsigned long)made->tag_index);\n", ""), "springs"),
}


def generated(fault=None):
    code = read("port/linux/game/mod_models.c")
    assert '#define RIG_FILE_EXTENSION ".rig.json"' in code
    text = function(code, "model_rig_update")
    if fault:
        text = mutated(text, *fault)
    rigs = read("port/linux/game/mod_rigs.c").replace(
        '#include "../../third_party/jsmn/jsmn.h"', '#include "%s"' % (ROOT / "port/third_party/jsmn/jsmn.h"))
    return (("mod_rigs.h", read("port/linux/game/mod_rigs.h")), ("mod_rigs.inc", rigs), ("under_test.inc", text))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("mod_models_rig_load", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", CONTROLS)
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("mod_models_rig_load", generated(fault)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) did not fail '{case}': {output}"
