"""The structure geometry provider's decodes (port/linux/game/structure_geometry.c), compiled from the source with a
decode of the test's own: the slots' state machine and the thread that decodes ahead of a switch (the highest priority
first, one asked for now the caller's), a slot waited for (its decode cancelled and waited for; one asked for and not
begun not made), a BSP's unload (the decode that reads it where it loads waited for and let go of), the decodes let
go of past half the budget (the oldest first, never the current or a wanted one), every other decode let go of when
the current one had no room, and the thread's stop. Each case is
run as well under ThreadSanitizer, natively (it has no 32-bit x86), where the compiler has it: no data race between
the game's thread and the decoding thread."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import (CHECK_FAILED, build, enum_with, function, mutated, read, run, sanitizer_available,  # noqa: E402
                     structure)

SOURCE = "port/linux/game/structure_geometry.c"
CASES = ["ahead", "wait-cancels", "unload-waits", "let-go", "make-room", "stop", "churn"]
FUNCTIONS = ["slot_state", "slots_budget_take", "slots_budget_give", "slots_budget_used", "slot_wait", "slot_empty",
             "slot_ask", "slot_prefer", "slots_decode", "slots_stop", "slots_let_go", "slots_make_room", "slots_unload"]
STRUCTURES = ["geometry_slot", "geometry_slots"]

# a fault in the decodes and the case that must catch it
NEGATIVE_CONTROLS = {
    "wait-does-not-cancel": (("\tif (slot->state == _slot_decoding)\n\t{\n\t\t__atomic_store_n(&slot->cancel, 1, "
                              "__ATOMIC_RELEASE);\n\t}\n", ""), "wait-cancels"),
    "wait-does-not-wait": (("\twhile (slot->state == _slot_decoding)\n\t{\n\t\tpthread_cond_wait(&slots->changed, "
                            "&slots->lock);\n\t}\n", ""), "wait-cancels"),
    "not-begun-still-made": (("\tif (slot->state == _slot_wanted)\n\t{\n\t\tslot->state = _slot_empty;\n\t}\n", ""),
                             "wait-cancels"),
    "unload-does-not-wait": (("if (slot->from_loaded && slot_state(slots, slot) != _slot_empty)", "if (0)"),
                             "unload-waits"),
    "lowest-priority-first": (("slot->priority > slots->slots[best].priority", "slot->priority < slots->slots[best].priority"),
                              "ahead"),
    "now-left-to-the-thread": (("slot->state = now ? _slot_decoding : _slot_wanted;", "slot->state = _slot_wanted;"),
                               "ahead"),
    "keep-the-whole-budget": (("slots_budget_used(slots) <= MAXIMUM_STRUCTURE_GEOMETRY_BYTES / 2",
                               "slots_budget_used(slots) <= MAXIMUM_STRUCTURE_GEOMETRY_BYTES"), "let-go"),
    "newest-let-go-first": (("slot->priority < slots->slots[oldest].priority", "slot->priority > slots->slots[oldest].priority"),
                            "let-go"),
    "wanted-let-go": (("if (index != current && !wanted[index] && slot->state == _slot_ready &&",
                       "if (index != current && slot->state == _slot_ready &&"), "let-go"),
    "room-not-made": (("\t\tif (index != current && slot_state(slots, slot) != _slot_empty)",
                       "\t\tif (index != current && slot_state(slots, slot) == _slot_ready)"), "make-room"),
    "room-made-of-the-current": (("\t\tif (index != current && slot_state(slots, slot) != _slot_empty)",
                                  "\t\tif (slot_state(slots, slot) != _slot_empty)"), "make-room"),
    "room-always-made": (("\t\t\tany = TRUE;", "\t\t\t;"), "make-room"),
    "stop-does-not-cancel": (("\t\t__atomic_store_n(&slots->slots[index].cancel, 1, __ATOMIC_RELEASE);\n", ""), "stop"),
    "budget-not-given-back": (("\tslots->budget_bytes -= size;\n", ""), "ahead"),
}

# a race (SG-5's) and the case whose ThreadSanitizer build must report it
RACE_CONTROLS = {
    "empty-unlocked": (("\tpthread_mutex_lock(&slots->lock);\n\tgeometry = slot->geometry;\n\tcsmemset(slot, 0, sizeof("
                        "*slot));\n\tslot->state = _slot_empty;\n\tpthread_mutex_unlock(&slots->lock);\n",
                        "\tgeometry = slot->geometry;\n\tcsmemset(slot, 0, sizeof(*slot));\n\tslot->state = _slot_empty;"
                        "\n"), "churn"),
    "state-read-unlocked": (("\tpthread_mutex_lock(&slots->lock);\n\tstate = slot->state;\n\tpthread_mutex_unlock("
                             "&slots->lock);\n", "\tstate = slot->state;\n"), "ahead"),
    "cancel-not-atomic": (("\t\t__atomic_store_n(&slot->cancel, 1, __ATOMIC_RELEASE);", "\t\tslot->cancel = 1;"),
                          "wait-cancels"),
}


def generated(fault=None):
    source = read(SOURCE)
    decode = read("port/linux/src/structure_geometry_decode.h")
    code = enum_with(decode, "STRUCTURE_GEOMETRY_ERROR_CANCELLED") + "\n" + structure(decode, "structure_geometry") + "\n"
    code += enum_with(source, "_slot_decoding") + "\n"
    code += "\n".join(structure(source, name) for name in STRUCTURES) + "\n"
    code += "\n".join(function(source, name) for name in FUNCTIONS) + "\n"
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("structure_geometry_slots", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("case", CASES)
def test_case_has_no_data_race(case):
    if not sanitizer_available("thread"):
        pytest.skip("the compiler here has no ThreadSanitizer")
    status, output = run(build("structure_geometry_slots", generated(), sanitizer="thread"), case)
    assert status == 0 and "ThreadSanitizer" not in output, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("structure_geometry_slots", generated(fault)), case)
    assert status == CHECK_FAILED, f"the decodes with a fault ({control}) passed '{case}': the test cannot see it"


@pytest.mark.parametrize("control", RACE_CONTROLS)
def test_race_control(control):
    if not sanitizer_available("thread"):
        pytest.skip("the compiler here has no ThreadSanitizer")
    fault, case = RACE_CONTROLS[control]
    status, output = run(build("structure_geometry_slots", generated(fault), sanitizer="thread"), case)
    assert "ThreadSanitizer: data race" in output, f"the race ({control}) not seen in '{case}'"
