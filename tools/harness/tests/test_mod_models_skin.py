"""A mod's model's skin as the model is made or read again (port/linux/game/mod_models.c's model_skin_update and
mod_models_part_skin, docs/mods.md): mod_models.c's own code over the real mod_skins.c, against stubs of the mods'
files.

- taken: a skin beside a model with a rig is taken, kept while its file is unchanged (not read again), read again
  when it changes or is another path, let go when it goes; a part's joints and weights found by its vertex buffer, none for another
  buffer or model;
- refused: a skin naming a joint past the rig's bones is left out with a warning, and still counted as left out
  (not read again) while its file is unchanged;
- no_rig: a model with no rig has its skin left out, taken once its rig comes, and read again for a rig of other
  bones;
- other_mod: a skin of another mod than the model's is not the model's;
- memory: its memory is the mods' (taken, given back as it goes), and a skin past what is left is left out;
- forget: as a skin goes (read again or gone), the parts' joints the renderer keeps are let go (a PART of none),
  unless its stream began again since, and what was sent, the draws and the frame's palettes are no longer of it.
No game data, GPU or game state."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["taken", "refused", "no_rig", "other_mod", "memory", "forget"]
FUNCTIONS = ["model_skin_forget", "model_skin_update", "mod_models_part_skin"]
CONTROLS = {
    # a skin taken without the rig its joints name
    "rig-not-needed": (("\tif (!made->rig)\n\t{\n\t\treason = \"the model has no rig\";\n\t}\n\telse if",
                        "\tif (0)\n\t{\n\t}\n\telse if"), "no_rig"),
    # another mod's skin taken for the model
    "any-mod": (("\tif (file != NONE && strcmp(port_mods_file_mod(file), port_mods_file_mod(made->file)))\n"
                 "\t\tfile = NONE;\n", ""), "other_mod"),
    # an unchanged skin left out counted as taken
    "unchanged-taken": (("\t\t*refused = made->skin == NULL;\n\t\treturn;", "\t\treturn;"), "refused"),
    # not read again for another rig
    "rig-unminded": (("\t\tmade->skin_bones == bones)", "\t\t1)"), "no_rig"),
    # read again every time
    "always-read": (("made->skin_stamp[1] == stamp[1] &&", "made->skin_stamp[1] == stamp[1] + 1 &&"), "taken"),
    # a part found by the wrong buffer (the first part's for any)
    "any-part": (("\t\t\tif (&made->parts[index].vertex_buffer == vertex_buffer)", "\t\t\tif (1)"), "taken"),
    # its memory not the mods'
    "memory-free": (("\t\tif (made->skin && !mods_memory_take((unsigned long)mod_skin_size(made->skin)))", "\t\tif (0)"),
                    "memory"),
    # its memory not given back
    "memory-kept": (("\tmods_memory_give(made->skin_bytes);\n", ""), "taken"),
    # the parts' joints the renderer keeps not let go as the skin goes
    "forget-unsent": (("\t\t\t\txgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_PART, (unsigned long)joints, NULL, 0, -1, 0);\n",
                       "\t\t\t\t;\n"), "forget"),
    # let go though the renderer's stream began again since
    "forget-any-serial": ((" && made->skin_sent_serial == xgpu_backend_sent_serial())", ")"), "forget"),
    # what was sent kept as the skin goes (its memory used after it is freed)
    "sent-kept": (("\tmade->skin_sent = NULL;\n\tif (mod_models_globals.rig_model == made)",
                   "\tif (mod_models_globals.rig_model == made)"), "forget"),
    # the draws that follow left the model's
    "draws-kept": (("\t\tmod_models_globals.rig_model = NULL;\n\t\tmod_models_globals.rig_part_sent = 0;\n", ""),
                   "forget"),
    # this frame's palettes left the model's
    "palettes-kept": (("\t\t\tmod_models_globals.rig_palettes[index].model = NULL;\n", "\t\t\t;\n"), "forget"),
}


def generated(fault=None):
    code = read("port/linux/game/mod_models.c")
    text = "\n".join(function(code, name) for name in FUNCTIONS)
    if fault:
        text = mutated(text, *fault)
    return (("mod_skins.h", read("port/linux/game/mod_skins.h")), ("mod_skins.inc", read("port/linux/game/mod_skins.c")),
            ("under_test.inc", text))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("mod_models_skin", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", CONTROLS)
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("mod_models_skin", generated(fault)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) did not fail '{case}': {output}"
