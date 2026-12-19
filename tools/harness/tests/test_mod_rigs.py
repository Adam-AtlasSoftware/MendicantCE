"""A mod model's rig (port/linux/game/mod_rigs.c; docs/mods.md, Rigs, from mod-model-rigs): the real mod_rigs.c over
an arm on a body (five nodes) with six helpers of every rule type, posed through eight frames, and rigs of single
rules.

- compile: each rig's rules are the bytes the art pipeline's rig compiler makes of the same .rig.json (REFERENCE_RULES,
  84 bytes a rule), so a rig authored and checked in Blender means the same in the game;
- evaluate: every bone's world and skin matrices over the frames (springs on the game's clock, functions, the
  camera) are, within HELPER_TOLERANCE, those of the reference evaluation the art pipeline checks Blender's own
  against (REFERENCE_HELPERS);
- refused: a rig naming a node or helper the model has not (as a rule's bone, a source, a helper's parent, or a name
  of the same hash as a helper's) is refused as UNKNOWN_BONE, and malformed rigs (too many tokens, an aim at itself,
  a look_at up its own axis, a spring of no length, a bind singular or too near it) as FORMAT or SKELETON, so the model plays without them;
- repeat: stepped twice from nothing, the same frames give the same bits, a paused game's frame twice holds its
  springs still, and the pose stepped, evaluated, is the same bits;
- nodes: a pose of fewer nodes than the rig's is refused, not read past its end;
- two_poses, carried: other poses drawn of an object in a frame (a reflection's, a shadow's) leave its springs as
  they were, and carry them as their pose carries their parents;
- pause, revert, gap, jump, forget: the springs on the game's clock: held as a pause ends (the clock a little back) and
  on from there as if never paused, started again by a revert, a jump, or an instance not drawn for half a second
  (and forgotten), at most MOD_RIG_SPRING_STEPS_MAXIMUM steps a frame;
- driven, rotated, opposite, gimbal: each rule against what it should give (a driven helper by a function, an angle
  and a distance; rules relative to turned binds, at the bind pose and in the parent's space; an aim straight away;
  Euler angles at a right angle's pitch; a source of no size);
- wide: a twist and a driven angle past a right angle the other way (-150 degrees: a rotation whose quaternion comes
  out with w negative), and bones named in another case than the rig's;
- sizes: the memory a rig of 65 bones (past the stack's) is counted as taking is what it holds allocated, and every
  tick's time, however it is summed, falls in its own spring step;
- mirror: a mirrored pose (a left-hander's) mirrors every bone;
- states: many instances' springs, forgotten by age and by model, every other one still found.
No game data, GPU or game state: the rig only reads the nodes' matrices it is given."""
import math
import struct
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, ROOT, build, mutated, read, run  # noqa: E402

CASES = ["compile", "evaluate", "refused", "repeat", "nodes", "two_poses", "carried", "pause", "revert", "gap", "jump",
         "forget", "driven", "rotated", "mirror", "states", "opposite", "gimbal", "gap_velocity", "curves", "wide",
         "sizes"]


def translation(x, y, z):
    return [1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z]


# the model's nodes: name, parent, bind
NODES = [("root", -1, (0, 0, 1)), ("upperarm", 0, (0, 0.2, 1.4)), ("forearm", 1, (0.3, 0.2, 1.4)),
         ("hand", 2, (0.58, 0.2, 1.4)), ("pelvis", 0, (0, 0, 0.9))]
# the helpers: name, parent, bind
HELPERS = [("deltoid", "root", (0, 0.2, 1.4)), ("forearm twist", "forearm", (0.44, 0.2, 1.4)),
           ("aimer", "root", (0, 0, 1.5)), ("knee volume", "forearm", (0.3, 0.2, 1.4)),
           ("pouch", "pelvis", (0.1, 0.15, 0.9)), ("looker", "root", (0, -0.1, 1.5))]
BONES = [{"name": n, "parent": p, "bind": translation(*t)} for n, p, t in HELPERS]

EXAMPLE = [
    {"bone": "forearm twist", "type": "twist", "source": "forearm", "child": "hand", "axis": "x", "fraction": 0.5},
    {"bone": "deltoid", "type": "copy_rotation", "source": "upperarm", "fraction": 0.35, "axes": "yz",
     "space": "parent"},
    {"bone": "knee volume", "type": "driven", "driver": {"bone": "hand", "angle": "y", "range_deg": [0, 140]},
     "translate": [0, 0, 0.012], "scale": [1, 1.08, 1.08], "curve": "smoothstep"},
    {"bone": "pouch", "type": "spring", "parent": "pelvis", "stiffness": 120, "damping": 9, "gravity": 0.3,
     "limit_deg": 25, "length": 0.08, "drive": {"comment": "swings out", "function": "A", "rotate_deg": [0, 0, 12]}},
    {"bone": "looker", "type": "look_at", "target": "camera", "axis": "x", "up": "z", "fraction": 0.25},
    {"bone": "aimer", "type": "aim", "target": "hand", "axis": "y", "limit_deg": 40}]

VARIANTS = [
    EXAMPLE,
    [],
    [{"bone": "forearm twist", "type": "twist", "source": "forearm", "child": "hand", "axis": "y", "helper_axis": "z",
      "fraction": 0.333}],
    [{"bone": "knee volume", "type": "driven", "driver": {"comment": "by C", "function": "c", "range": [0.1, 0.9]},
      "rotate_deg": [5, -7.5, 30]}],
    [{"bone": "knee volume", "type": "driven", "driver": {"distance": ["hand", "pelvis"], "range": [0.2, 1.1]},
      "translate": [0.01, 0.02, -0.03], "curve": "linear"}],
    [{"bone": "deltoid", "type": "copy_rotation", "source": "aimer"},
     {"bone": "aimer", "type": "aim", "target": "camera", "axis": "z"}],
]

# each variant's rules as the reference compiler writes them (its 16-byte header left out)
REFERENCE_RULES = [
    ("06000200020003000000000000ff00000000003f00000000000000000000000000000000000000000000000000000000000000000000803f"
     "0000803f0000803f0000000000000000000000000000000000000000050001000100ffff0006010000ff00003333b33e0000000000000000"
     "0000000000000000000000000000000000000000000000000000803f0000803f0000803f0000000000000000000000000000000000000000"
     "080005000300ffff0107000100ff00000000803f00000000aa611c400000000000000000a69b443c0000000000000000000000000000803f"
     "713d8a3f713d8a3f000000000000000000000000000000000000000009000600ffffffff00070000000000000000803f0000f04200001041"
     "9a99993ef366df3e0ad7a33d00000000000000005077563e0000803f0000803f0000803f0000000000000000000000000000000000000000"
     "0a000400fffffeff0002000000ff00000000803e00000000000000000000000000000000000000000000000000000000000000000000803f"
     "0000803f0000803f000000000000000000000000000000000000000007000300ffff03000107000000ff00000000803fc2b8323f00000000"
     "0000000000000000000000000000000000000000000000000000803f0000803f0000803f0000000000000000000000000000000000000000"),
    "",
    ("06000200020003000102000000ff0000fa7eaa3e00000000000000000000000000000000000000000000000000000000000000000000803f"
     "0000803f0000803f0000000000000000000000000000000000000000"),
    ("08000500ffffffff00070000010200000000803fcdcccc3d6666663f000000000000000000000000c2b8b23d920a06be920a063f0000803f"
     "0000803f0000803f0000000000000000000000000000000000000000"),
    ("08000500030004000007000002ff00000000803fcdcc4c3ecdcc8c3f0ad7233c0ad7a33c8fc2f5bc0000000000000000000000000000803f"
     "0000803f0000803f0000000000000000000000000000000000000000"),
    ("050001000700ffff0007000000ff00000000803f00000000000000000000000000000000000000000000000000000000000000000000803f"
     "0000803f0000803f000000000000000000000000000000000000000007000300fffffeff0207000000ff00000000803f0000000000000000"
     "0000000000000000000000000000000000000000000000000000803f0000803f0000803f0000000000000000000000000000000000000000"),
]
# the reference evaluation of EXAMPLE over FRAMES: per frame, every bone's world matrix then its skin matrix (f32)
# the reference evaluation of EXAMPLE over FRAMES: its helpers' skin matrices (per frame, the six helpers' 12 rows'
# values), to 7 figures, checked within HELPER_TOLERANCE (not bit for bit: the maths library rounds as it may)
REFERENCE_HELPERS = [float(value) for value in """
1 0 0 0 0 1 0 0 0 0 1 0 1 0 0 0 0 0.9887711 0.1494381 -0.2069676 0 -0.1494381 0.9887711 0.04560816 0.7727984
0.6334415 0.03917271 -0.05875906 -0.6334415 0.7660444 0.1092141 -0.1638211 0.03917271 -0.1092141 0.9932461
0.01013088 1 0 0 0 0 1 0 0 0 0 1 0 1 0 0 0 0 1 0 0 0 0 1 0 0.9857662 -0.1678776 -0.009061432 -0.003195613 0.1678468
0.9858047 -0.004065108 0.00467813 0.009615242 0.002486315 0.9999507 0.0003225803 0.9976897 -0.06793088 -0.0008373622
0.05676062 0.06793086 0.99769 -5.701446e-05 0.0003818423 0.000839301 -8.532915e-15 0.9999996 4.768372e-07 0.9809473
-0.1270948 0.1469331 -0.1347259 0.1272505 0.9918352 0.00837874 -0.01253307 -0.1467983 0.0104782 0.9891109 0.05790794
0.803557 0.5933076 0.04777296 -0.02165943 -0.5927811 0.7904027 0.1545125 -0.2317688 0.05391359 -0.1524785 0.9868352
0.01974726 0.9809473 -0.1195924 0.1531015 -0.1448623 0.1272505 0.9910144 -0.04120283 0.05704525 -0.1467983
0.05990005 0.9873511 0.05048728 0.9988441 0.04476293 0.01751318 0.0215609 -0.04477387 0.9989971 0.0002331941
0.008296907 -0.01748517 -0.001017057 0.9998466 0.002039194 0.9782946 -0.207009 -0.009323662 0.04728352 0.2069736
0.9783356 -0.004634568 0.0048654 0.01008107 0.002604222 0.9999458 0.000341773 0.9907787 -0.1354493 -0.003317998
0.1157521 0.1354485 0.9907843 -0.0004536006 0.001838535 0.00334886 1.861817e-12 0.9999944 7.867813e-06 0.9223648
-0.2211956 0.3167265 -0.3004552 0.2616105 0.9608942 -0.09078755 0.1269977 -0.2842588 0.1665982 0.944162 0.1330014
0.8337351 0.5497569 0.05150923 0.02273616 -0.5480607 0.812577 0.1983638 -0.2975457 0.06719667 -0.1936131 0.978774
0.03183901 0.9223648 -0.2367489 0.3052755 -0.2813132 0.2616105 0.9642308 -0.0426494 0.05893689 -0.2842588 0.1192016
0.9513085 0.1324759 0.9611841 0.2460886 0.1247622 -0.05762473 -0.2472041 0.9689403 -0.006705397 0.04292595
-0.1225373 -0.02439661 0.992164 0.02296555 0.9690312 -0.2467528 -0.009569697 0.09767073 0.2467118 0.9690746
-0.005269471 0.005131491 0.01057401 0.002745325 0.9999403 0.0003640652 0.9793263 -0.2021533 -0.007349046 0.1767769
0.2021476 0.9793539 -0.001516953 0.004814669 0.007503974 8.32765e-13 0.9999719 3.933907e-05 0.8244427 -0.2785926
0.492626 -0.4743948 0.3915163 0.9093051 -0.1409935 0.2019386 -0.4086676 0.3091122 0.8587435 0.2649685 0.8628569
0.5029048 0.05064222 0.07403668 -0.4992122 0.8322332 0.2411951 -0.3617926 0.07915202 -0.233398 0.9691544 0.04626834
0.8244427 -0.3490815 0.4454619 -0.3942674 0.3915163 0.9201644 -0.003525426 0.007311434 -0.4086676 0.1773121 0.895294
0.2401578 0.9479677 -0.2261897 0.2240435 -0.03118345 0.2205075 0.9740819 0.05040649 -0.05263637 -0.2296382
0.001619572 0.9732747 0.04677361 0.9578451 -0.2871184 -0.009788686 0.1479424 0.287071 0.9578907 -0.005975409
0.005471319 0.01109214 0.002913468 0.9999343 0.0003899336 0.9634282 -0.2676615 -0.01278056 0.2395614 0.2676379
0.963513 -0.003550406 0.009713411 0.01326454 -1.153443e-11 0.999912 0.0001231432 0.6905255 -0.3009255 0.6577373
-0.6333528 0.5055201 0.8511665 -0.1412977 0.2110203 -0.5173239 0.4300691 0.7398761 0.444724 0.8905754 0.4525751
0.04528974 0.1320654 -0.4458643 0.8489918 0.2835804 -0.4253705 0.08989079 -0.2727428 0.9578784 0.06318235 0.6905255
-0.4542973 0.5628397 -0.4698218 0.5055201 0.8596634 0.07367688 -0.09164342 -0.5173239 0.233651 0.8232759 0.3672479
0.7756897 -0.5850675 0.2366465 0.0720343 0.5750757 0.8097105 0.1168623 -0.1201243 -0.2599875 0.04544078 0.9645422
0.05109465 0.9445892 -0.3281035 -0.009966521 0.1980712 0.3280487 0.9446366 -0.006756587 0.005875826 0.0116316
0.003112696 0.9999275 0.0004199743 0.943213 -0.3316208 -0.01941216 0.3037673 0.3315506 0.9434128 -0.006823605
0.01688381 0.02057653 1.954032e-11 0.9997883 0.0002963543 0.5269583 -0.2947809 0.7971318 -0.7567247 0.5932247
0.7992191 -0.09660909 0.1611546 -0.6086044 0.5237873 0.5960264 0.661015 0.9165967 0.3982489 0.03533119 0.1970032
-0.3872533 0.862354 0.3261602 -0.4892403 0.09942496 -0.3126395 0.944654 0.0830189 0.5269583 -0.5502439 0.6477242
-0.4964614 0.5932247 0.7838916 0.1832985 -0.2276506 -0.6086044 0.2876553 0.7394965 0.5073833 0.8116486 -0.5526959
0.1890868 0.1497677 0.5447218 0.8330225 0.09670358 -0.09958185 -0.2109612 0.02451037 0.9771871 0.03795117 0.9291023
-0.3696854 -0.0100854 0.2480265 0.3696221 0.929151 -0.007614583 0.006330319 0.01218586 0.00334694 0.9999201
0.000454545 0.9188372 -0.3937121 -0.02700146 0.369004 0.3935422 0.9192338 -0.01156485 0.02661163 0.02937387
-2.781248e-12 0.9995685 0.0006040335 0.3426813 -0.2705736 0.8996441 -0.8291169 0.6461458 0.7630327 -0.01663501
0.06607571 -0.6819569 0.5870017 0.436307 0.9015086 0.940571 0.3389892 0.02030876 0.2695369 -0.3221121 0.871605
0.3695246 -0.5542869 0.1075636 -0.3541058 0.928999 0.1065015 0.3426813 -0.6349514 0.6923917 -0.4660881 0.6461458
0.6943063 0.316914 -0.3871476 -0.6819569 0.3387855 0.6481969 0.654506 0.6730999 -0.7177643 0.1781875 0.2414643
0.7077245 0.6950786 0.1264587 -0.1193761 -0.2146219 0.04098834 0.9758368 0.03706086 0.9112133 -0.4118104 -0.01012373
0.2977749 0.4117376 0.9112624 -0.008546643 0.006812409 0.01274497 0.003619495 0.9999122 0.0004936457 0.8904797
-0.4536537 -0.03527331 0.4348423 0.4532982 0.8911781 -0.01795586 0.03911367 0.03958055 5.586947e-11 0.9992164
0.001097083 0.1486014 -0.2408804 0.9591112 -0.8422345 0.65843 0.7477378 0.08577913 -0.0559361 -0.7378262 0.6187606
0.2697178 1.153854 0.9619167 0.2733421 -0.0006792576 0.3510189 -0.2485465 0.8756874 0.4140004 -0.6210006 0.1137585
-0.3980651 0.9102765 0.1345853 0.1486014 -0.7066716 0.6917607 -0.3747855 0.65843 0.5926292 0.4639618 -0.5543702
-0.7378262 0.3865306 0.5533593 0.8032014 0.8221772 -0.5561894 0.1211531 0.2968251 0.5514764 0.8310251 0.07260256
-0.07334983 -0.141062 0.007120907 0.9899752 0.02206039 0.8907509 -0.4543805 -0.01005666 0.3472825 0.4542973 0.890799
-0.00954356 0.007289708 0.01329487 0.003932221 0.9999039 0.0005375147
""".split()]
HELPER_TOLERANCE = 2e-5

STATUS = {"FORMAT": 1, "SKELETON": 2, "UNKNOWN_BONE": 3}


def rig(helpers, bones=None):
    return {"version": 1, "bones": BONES if bones is None else bones, "helpers": helpers}


REFUSED = [
    # a bone the model has not, named as a rule's bone, a source, a spring's parent, a distance's end, a helper's parent
    (rig([{"bone": "nobody", "type": "twist"}]), "UNKNOWN_BONE"),
    (rig([{"bone": "deltoid", "type": "copy_rotation", "source": "nobody"}]), "UNKNOWN_BONE"),
    (rig([{"bone": "pouch", "type": "spring", "parent": "nobody"}]), "UNKNOWN_BONE"),
    (rig([{"bone": "knee volume", "type": "driven", "driver": {"distance": ["hand", "nobody"], "range": [0, 1]}}]),
     "UNKNOWN_BONE"),
    (rig([], BONES[:1] + [{"name": "strap", "parent": "bip01 nobody", "bind": translation(0, 0, 1)}]),
     "UNKNOWN_BONE"),
    # malformed
    (rig([{"bone": "deltoid", "type": "copy_rotation", "source": 3}]), "FORMAT"),
    (rig([{"bone": "deltoid", "type": "copy_rotation", "source": "upperarm", "fractoin": 1}]), "FORMAT"),
    (rig([{"bone": "hand", "type": "copy_rotation", "source": "upperarm"}]), "FORMAT"),
    ({"version": 2, "bones": BONES, "helpers": []}, "FORMAT"),
    ({"version": 1, "helpers": []}, "FORMAT"),
    (rig([{"bone": "deltoid", "type": "wiggle"}]), "FORMAT"),
    (rig([{"bone": "deltoid", "type": "copy_rotation", "source": "aimer"},
          {"bone": "aimer", "type": "aim", "target": "deltoid"}]), "FORMAT"),
    # an aim or a look_at at itself (refused for its target, before it is found to read itself in a cycle), and a
    # look_at whose up is the axis it points
    (rig([{"bone": "aimer", "type": "aim", "target": "aimer", "axis": "y"}]), "FORMAT", "aim's target"),
    (rig([{"bone": "looker", "type": "look_at", "target": "looker", "axis": "x", "up": "z"}]), "FORMAT",
     "aim's target"),
    (rig([{"bone": "looker", "type": "look_at", "target": "camera", "axis": "x", "up": "x"}]), "FORMAT",
     "aim's target or up axis"),
    (rig([{"bone": "pouch", "type": "spring", "parent": "root"}]), "FORMAT"),
    (rig([{"bone": "pouch", "type": "spring", "stiffness": 57600}]), "FORMAT"),
    (rig([{"bone": "pouch", "type": "spring", "length": 0}]), "FORMAT"),
    (rig([{"bone": "deltoid", "type": "copy_rotation", "source": "upperarm"},
          {"bone": "deltoid", "type": "copy_rotation", "source": "upperarm"}]), "FORMAT"),
    (rig([{"bone": "knee volume", "type": "driven", "driver": {"function": "A", "range_deg": [0, 1]}}]), "FORMAT"),
    # a range of no width (its value's place in it would be 0 over 0)
    (rig([{"bone": "knee volume", "type": "driven", "driver": {"function": "A", "range": [0.5, 0.5]}}]), "FORMAT"),
    # numbers JSON has not (C's hexadecimal)
    (rig([], [{"name": "hex", "parent": "root", "bind": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, "0x1"]}]), "FORMAT"),
    (rig([], [{"name": "sum", "parent": "root", "bind": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, "1-2"]}]), "FORMAT"),
    (rig([], BONES + [{"name": "Hand", "parent": "root", "bind": translation(0, 0, 1)}]), "FORMAT"),
    (rig([], [{"name": "flat", "parent": "root", "bind": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0]}]), "SKELETON"),
    # a bind too near singular for its inverse in floats to undo it (off below the identity)
    (rig([], [{"name": "sliver", "parent": "root", "bind": [1, 1, 0, -100, 1, 1 + 2 ** -20, 0, 0, 0, 0, 1, 0]}]),
     "SKELETON"),
    # a name of the same hash as a helper's is not that helper
    (rig([{"bone": "strap qscra", "type": "copy_rotation", "source": "upperarm"}],
         [{"name": "strap krbxw", "parent": "root", "bind": translation(0, 0, 1)}]), "UNKNOWN_BONE"),
    # a bind singular in floats though finite: its inverse would be finite and undo it, but is no inverse
    (rig([], [{"name": "pressed", "parent": "root", "bind": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1e-30, 0]}]), "SKELETON"),
    (rig([{"bone": "deltoid", "type": "copy_rotation", "source": "upperarm", "fraction": 1.5}]), "FORMAT"),
    ({"version": 1.0, "bones": BONES, "helpers": []}, "FORMAT"),
]


def turned(rows, t):
    """a bind of the rotation rows (3x3) at t"""
    return [rows[0][0], rows[0][1], rows[0][2], t[0], rows[1][0], rows[1][1], rows[1][2], t[1],
            rows[2][0], rows[2][1], rows[2][2], t[2]]


# x turned 90 degrees about x (exactly), about z, and 180 about z
RX90 = ((1, 0, 0), (0, 0, -1), (0, 1, 0))
RZ90 = ((0, -1, 0), (1, 0, 0), (0, 0, 1))
RZ180 = ((-1, 0, 0), (0, -1, 0), (0, 0, 1))
RY90 = ((0, 0, 1), (0, 1, 0), (-1, 0, 0))
# the same nodes, their binds turned: a rig's rules are relative to them
ROTATED_NODES = [("root", -1, turned(RZ90, (0, 0, 1))), ("upperarm", 0, turned(RX90, (0, 0.2, 1.4))),
                 ("forearm", 1, turned(RY90, (0.3, 0.2, 1.4))), ("hand", 2, turned(RZ90, (0.58, 0.2, 1.4))),
                 ("pelvis", 0, turned(RZ180, (0, 0, 0.9)))]
ROTATED_BONES = [{"name": "deltoid", "parent": "root", "bind": turned(RZ90, (0, 0.2, 1.45))},
                 {"name": "forearm twist", "parent": "forearm", "bind": turned(RX90, (0.44, 0.2, 1.4))},
                 {"name": "knee volume", "parent": "forearm", "bind": turned(RY90, (0.3, 0.2, 1.4))},
                 {"name": "copier", "parent": "upperarm", "bind": turned(RZ180, (0.1, 0.2, 1.4))}]
SPRING = {"bone": "pouch", "type": "spring", "parent": "pelvis", "stiffness": 120, "damping": 9, "gravity": 0.3,
          "limit_deg": 25, "length": 0.08}
REST_DISTANCE = math.dist((0.58, 0.2, 1.4), (0, 0, 0.9))
# rigs of single rules each case checks: (name, nodes, rig)
RIGS = [
    ("spring", "fixture_nodes", rig([SPRING])),
    ("driven_function", "fixture_nodes",
     rig([{"bone": "knee volume", "type": "driven", "driver": {"function": "a", "range": [0, 1]},
           "translate": [0, 0, 0.1]}])),
    ("driven_angle", "fixture_nodes",
     rig([{"bone": "knee volume", "type": "driven", "driver": {"bone": "hand", "angle": "x", "range_deg": [0, 90]},
           "rotate_deg": [0, 0, 90]}])),
    # past a right angle the other way (the hand turned -150 degrees about x); names in another case
    ("twist_wide", "fixture_nodes",
     rig([{"bone": "Forearm Twist", "type": "twist", "source": "ForeArm", "child": "HAND", "axis": "x",
           "fraction": 0.5}])),
    ("driven_wide", "fixture_nodes",
     rig([{"bone": "knee volume", "type": "driven", "driver": {"bone": "Hand", "angle": "x",
                                                                "range_deg": [-180, 180]},
           "rotate_deg": [0, 0, 90]}])),
    ("driven_distance", "fixture_nodes",
     rig([{"bone": "knee volume", "type": "driven",
           "driver": {"distance": ["hand", "pelvis"], "range": [0, 2 * REST_DISTANCE]}, "translate": [0.1, 0, 0]}])),
    # every rule relative to the binds, at the bind pose: none turns
    ("rotated", "fixture_rotated_nodes",
     rig([{"bone": "deltoid", "type": "copy_rotation", "source": "upperarm", "axes": "yz", "space": "parent"},
          {"bone": "forearm twist", "type": "twist", "source": "forearm", "child": "hand", "axis": "y"},
          {"bone": "knee volume", "type": "driven", "driver": {"bone": "hand", "angle": "z", "range_deg": [0, 90]},
           "rotate_deg": [0, 30, 0]},
          {"bone": "copier", "type": "copy_rotation", "source": "forearm", "axes": "x"}], ROTATED_BONES)),
    ("space_parent", "fixture_rotated_nodes",
     rig([{"bone": "deltoid", "type": "copy_rotation", "source": "upperarm", "axes": "z", "space": "parent"}],
         ROTATED_BONES)),
    ("two_springs", "fixture_nodes", rig([SPRING, dict(SPRING, bone="looker", parent="root")])),
    ("opposite", "fixture_nodes", rig([{"bone": "aimer", "type": "aim", "target": "camera", "axis": "y"}])),
    ("aim_half", "fixture_nodes",
     rig([{"bone": "aimer", "type": "aim", "target": "camera", "axis": "y", "fraction": 0.5}])),
    ("driven_smooth", "fixture_nodes",
     rig([{"bone": "knee volume", "type": "driven", "driver": {"function": "a", "range": [0, 1]},
           "translate": [0, 0, 0.1], "curve": "smoothstep"}])),
    ("driven_scale", "fixture_nodes",
     rig([{"bone": "knee volume", "type": "driven", "driver": {"function": "a", "range": [0, 1]},
           "scale": [2, 2, 1]}])),
    ("spring_still", "fixture_nodes", rig([dict(SPRING, gravity=0)])),
    ("copy_all", "fixture_nodes", rig([{"bone": "deltoid", "type": "copy_rotation", "source": "upperarm"}])),
    ("gimbal", "fixture_nodes",
     rig([{"bone": "deltoid", "type": "copy_rotation", "source": "upperarm", "axes": "xy"}])),
]


def rotation(axis, angle, centre):
    """a skin matrix turning by angle about an axis through centre"""
    c, s = math.cos(angle), math.sin(angle)
    x, y, z = axis
    r = [[c + x * x * (1 - c), x * y * (1 - c) - z * s, x * z * (1 - c) + y * s],
         [y * x * (1 - c) + z * s, c + y * y * (1 - c), y * z * (1 - c) - x * s],
         [z * x * (1 - c) - y * s, z * y * (1 - c) + x * s, c + z * z * (1 - c)]]
    t = [centre[i] - sum(r[i][j] * centre[j] for j in range(3)) for i in range(3)]
    return [r[0][0], r[0][1], r[0][2], t[0], r[1][0], r[1][1], r[1][2], t[1], r[2][0], r[2][1], r[2][2], t[2]]


def frames():
    """eight frames, drawn between ticks: the body walking and turning, the arm bending and the hand twisting, the
    object's function A rising and the camera moving; (game seconds, functions, camera, skin matrices)"""
    result = []
    for frame in range(8):
        seconds = 10.0 + frame * (1.0 / 30.0) + (0.4 if frame % 2 else 0.0) / 30.0
        walk = (0.05 * frame, 0.0, 0.0)
        body = rotation((0, 0, 1), 0.04 * frame, (0, 0, 1))
        body[3] += walk[0]
        elbow = rotation((0, 1, 0), 0.15 * frame, (0.3, 0.2, 1.4))
        upper = rotation((0.6, 0, 0.8), 0.1 * frame, (0, 0.2, 1.4))
        hand = rotation((1, 0, 0), 0.2 * frame - 0.3, (0.58, 0.2, 1.4))
        matrices = [body, multiply(body, upper), multiply(multiply(body, upper), elbow),
                    multiply(multiply(multiply(body, upper), elbow), hand), body]
        result.append((seconds, (min(1.0, 0.15 * frame), 0, 0, 0), (2.0 - 0.1 * frame, 1.5, 1.6), matrices))
    return result


def multiply(a, b):
    out = []
    for row in range(3):
        x = a[row * 4:row * 4 + 4]
        out += [x[0] * b[0] + x[1] * b[4] + x[2] * b[8], x[0] * b[1] + x[1] * b[5] + x[2] * b[9],
                x[0] * b[2] + x[1] * b[6] + x[2] * b[10], x[0] * b[3] + x[1] * b[7] + x[2] * b[11] + x[3]]
    return out


def json_text(value):
    import json
    return json.dumps(value)


def c_string(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def c_float(value):
    """a float32's exact value, as C reads it"""
    return float.hex(struct.unpack("<f", struct.pack("<f", value))[0]) + "f"


def fixture():
    lines = ["static struct mod_rig_node const fixture_nodes[] = {"]
    for name, parent, t in NODES:
        lines.append("\t{%s, %d, {%s}}," % (c_string(name), parent, ", ".join(c_float(v) for v in translation(*t))))
    lines.append("};")
    lines.append("static struct mod_rig_node const fixture_rotated_nodes[] = {")
    for name, parent, bind in ROTATED_NODES:
        lines.append("\t{%s, %d, {%s}}," % (c_string(name), parent, ", ".join(c_float(v) for v in bind)))
    lines.append("};")
    for name, nodes, value in RIGS:
        lines.append("#define fixture_rig_%s_nodes %s" % (name, nodes))
        lines.append("static char const fixture_rig_%s[] = %s;" % (name, c_string(json_text(value))))
    lines.append("static char const *const fixture_variants[] = {")
    lines += ["\t%s," % c_string(json_text(rig(helpers))) for helpers in VARIANTS]
    lines.append("};")
    lines.append("static char const *const fixture_refused[] = {")
    # (a number written as C's hexadecimal, or with more after it: primitives the parser passes, not JSON numbers)
    raw = [json_text(entry[0]).replace('"0x1"', "0x1").replace('"1-2"', "1-2") for entry in REFUSED]
    lines += ["\t%s," % c_string(text) for text in raw]
    lines.append("};")
    lines.append("static int const fixture_refused_status[] = {%s};" %
                 ", ".join(str(STATUS[entry[1]]) for entry in REFUSED))
    lines.append("struct fixture_frame { double seconds; float functions[4]; float camera[3]; "
                 "float matrices[5][12]; };")
    lines.append("static struct fixture_frame const fixture_frames[] = {")
    for seconds, functions, camera, matrices in frames():
        lines.append("\t{%s, {%s}, {%s}, {%s}}," % (
            float.hex(seconds), ", ".join(c_float(v) for v in functions), ", ".join(c_float(v) for v in camera),
            ", ".join("{%s}" % ", ".join(c_float(v) for v in m) for m in matrices)))
    lines.append("};")
    return "\n".join(lines) + "\n"


def generated(fault=None):
    header = read("port/linux/game/mod_rigs.h")
    code = read("port/linux/game/mod_rigs.c").replace(
        '#include "../../third_party/jsmn/jsmn.h"', '#include "%s"' % (ROOT / "port/third_party/jsmn/jsmn.h"))
    if fault:
        code = mutated(code, *fault)
    return (("mod_rigs.h", header), ("under_test.inc", code), ("fixture.inc", fixture()))


def outputs(output):
    """the lines of hexadecimal bytes a case printed"""
    return [line.split(" ", 1)[1] if " " in line else "" for line in output.splitlines() if line.startswith("bytes")]


def check(case, output):
    if case == "refused":
        reasons = [line for line in output.splitlines() if line.startswith("refused (")]
        for index, entry in enumerate(REFUSED):
            if len(entry) > 2:
                assert entry[2] in reasons[index], f"rig {index} refused for another reason: {reasons[index]}"
    if case == "compile":
        assert outputs(output) == REFERENCE_RULES, "the rules are not the reference compiler's bytes"
    if case == "evaluate":
        lines = outputs(output)
        helpers = []
        for palette in lines[1::2]:
            values = struct.unpack("<%df" % (len(palette) // 8), bytes.fromhex(palette))
            helpers += values[len(NODES) * 12:]
        assert len(helpers) == len(REFERENCE_HELPERS), "not every frame's helpers"
        worst = max(abs(a - b) for a, b in zip(helpers, REFERENCE_HELPERS))
        assert worst < HELPER_TOLERANCE, f"the helpers are {worst} off the reference evaluation"



@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("mod_rigs", generated()), case)
    assert status == 0, output
    check(case, output)


NEGATIVE_CONTROLS = {
    # a bone no node or helper has taken as no bone at all: refused as malformed, not as unknown
    "unknown-as-format": (("\tif (bone == -1 && json->tokens[token].type == JSMN_STRING)\n\t\t*unknown = 1;",
                           "\t(void)bone;"), "refused"),
    # a twist's fraction left out: the twist bone turns with the hand, not half of it
    "whole-twist": (("rotation_from_axis_angle(axis, angle * rule->fraction, r);",
                     "rotation_from_axis_angle(axis, angle, r);"), "evaluate"),
    # springs stepped on the frame's count, not the game's clock
    "frame-clock": (("clock.steps_to = step_of(clock.seconds);", "clock.steps_to = entry->step + 4;"), "evaluate"),
    # a twist without its own axis turned about another than the child's: not the reference's rule
    "twist-axis-default": (("\t\thelper->axes = helper->axis;", "\t\thelper->axes = 1;"), "compile"),
    # a pose of too few nodes read past its end
    "nodes-unchecked": (("\t\treturn MOD_RIG_NODES;\n\tif (!palette)", "\t\t;\n\tif (!palette)"), "nodes"),
    # a driven helper never driven
    "no-driven": (("\t\t\tevaluate_driven(rig, rule, world, (double const (*)[9])rotations, instance, m);",
                   "\t\t\t(void)0;"), "driven"),
    # copy_rotation's space: parent taken as its own
    "no-parent-space": (("if (rule->space == MOD_RIG_SPACE_PARENT)", "if (0)"), "rotated"),
    # a bone's rotation taken whole, not away from its bind's relative to its parent
    "no-rest-delta": (("\trotation_transpose(rest, transposed);\n\trotation_multiply(transposed, relative, delta);",
                       "\tmemcpy(delta, relative, sizeof(relative));"), "rotated"),
    # a twist taken whole, not away from the child's bind relative to its source
    "no-twist-rest": (("\trotation_transpose(rest_rotation, transposed);\n"
                       "\trotation_multiply(transposed, relative, delta);",
                       "\tmemcpy(delta, relative, sizeof(delta));"), "rotated"),
    # a mirrored frame's rotation taken as it is (no rotation)
    "no-mirror": (("\t\tif (determinant < 0.0)\n\t\t\tscale = -scale;\n", ""), "mirror"),
    # a mirrored twist turned the world's way
    "no-twist-mirror": (("\tif (matrix_mirrors(m))\n\t\tangle = -angle;\n", ""), "mirror"),
    # a mirrored look_at's frame taken as an unmirrored one's
    "no-look-mirror": (("\t\t\tif (matrix_mirrors(m))\n\t\t\t{", "\t\t\tif (0)\n\t\t\t{"), "mirror"),
    # a target's jump swung to, not started again at
    "no-jump": (("reset = jump > (double)MOD_RIG_SPRING_JUMP * MOD_RIG_SPRING_JUMP;", "reset = 0;"), "jump"),
    # a gap's every step taken
    "no-step-cap": (("if (clock.steps_to - clock.steps_from > (long long)MOD_RIG_SPRING_STEPS_MAXIMUM)", "if (0)"),
                    "gap"),
    # the clock a little back (a pause's end) not held: the springs drawn back
    "no-hold": (("\t\tif (!clock.reset && seconds < entry->target_seconds)\n"
                 "\t\t\tclock.seconds = entry->target_seconds;\n",
                 ""), "pause"),
    # any step back starts the springs again (the unpause wiped them)
    "back-resets": (("entry->target_seconds - seconds > MOD_RIG_SPRING_HOLD;", "seconds < entry->target_seconds;"),
                    "pause"),
    # any step back forgets them as they are aged
    "back-forgets": (("entry->target_seconds - game_seconds > MOD_RIG_SPRING_HOLD))",
                      "game_seconds < entry->target_seconds))"), "pause"),
    # an instance not drawn for a while kept by the age
    "never-forgotten": (("if (entry->key && (game_seconds - entry->seen > MOD_RIG_STATE_FORGET_SECONDS ||",
                         "if (entry->key && ("), "forget"),
    # an instance not drawn for a while swung on from where it was
    "gap-not-reset": (("clock.reset = entry->fresh || seconds - entry->seen > MOD_RIG_STATE_FORGET_SECONDS ||",
                       "clock.reset = entry->fresh ||"), "forget"),
    # a removed entry's run not moved back: the entries after it lost
    "no-backshift": (("\twhile (states->entries[next].key)\n\t{", "\twhile (0)\n\t{"), "states"),
    # another pose of a spring given its turn in the world, not carried as its parent is
    "turn-not-carried": (("\t\trotation_conjugate(frame, spring->local, turn);\n\t\tmatrix_turn(m, turn);",
                          "\t\tmatrix_turn(m, spring->turn);"), "carried"),
    # opposite directions: no axis, no turn
    "no-opposite": (("\t\taxis[0] = 0.0, axis[1] = -ua[2], axis[2] = ua[1];\n\t\tif (fabs(ua[0]) > 0.9)\n"
                     "\t\t\taxis[0] = -ua[1], axis[1] = ua[0], axis[2] = 0.0;\n", ""), "opposite"),
    # Euler angles at a right angle's pitch from the general formula
    "no-gimbal": (("if (cy > 1e-9)", "if (1)"), "gimbal"),
    # an inverse bind off the identity only below it taken
    "inverse-signed": (("if (fabsf(product[element] - expected) > 1e-3f)", "if (product[element] - expected > 1e-3f)"),
                       "refused"),
    # a rig of any number of tokens read
    "no-token-limit": (("if (json.count < 1 || json.count > MAXIMUM_TOKENS)", "if (json.count < 1)"), "refused"),
    # a frame of no size taken as a rotation (half a turn about z)
    "no-size-turns": (("\t\t\t/* (a frame of no size has no rotation: none) */\n\t\t\trotation_identity(r);\n"
                       "\t\t\treturn;", "\t\t\tscale = 1.0;"), "gimbal"),
    # a source's axes all divided by its first's length: other scales along them skew its rotation
    "first-column-scale": (("\t\t\tscaled[row * 3 + column] = m[row * 4 + column] / scale;",
                            "\t\t\tscaled[row * 3 + column] = m[row * 4 + column] / (column ? scaled[0] * 0.0 + "
                            "sqrt((double)m[0] * m[0] + (double)m[4] * m[4] + (double)m[8] * m[8]) * "
                            "(determinant < 0.0 ? -1.0 : 1.0) : scale);"), "curves"),
    # a capped gap's target velocity kept across it
    "gap-velocity-kept": (("\t\t\tif (clock->skipped && step == clock->steps_from + 1)\n"
                           "\t\t\t\tspring->step_target[axis] = target;\n", ""), "gap_velocity"),
    # a driven curve's smoothstep left out
    "no-smoothstep": (("\t\tt = t * t * (3.0 - 2.0 * t);", "\t\t;"), "curves"),
    # a driven scale taken whole, not along its curve
    "scale-not-curved": (("(1.0 + (rule->values[8] - 1.0) * t)", "(1.0 + (rule->values[8] - 1.0))"), "curves"),
    # an aim's fraction left out
    "aim-whole": (("\trotation_between(pointing, direction, r);\n\trotation_limit_fraction(r, rule->values[0], "
                   "rule->fraction, limited);", "\trotation_between(pointing, direction, r);\n"
                   "\trotation_limit_fraction(r, rule->values[0], 1.0, limited);"), "curves"),
    # a driven range of no width taken (its place in it 0 over 0)
    "range-equal": (("||\n\t\t\trule->values[0] == rule->values[1])", ")"), "refused"),
    # C's numbers taken for JSON's (hexadecimal)
    "hex-number": (("\tif (strspn(text, \"0123456789+-.eE\") != (size_t)length)\n\t\treturn 0;\n", ""), "refused"),
    # a number with more after it read as far as it goes
    "number-trailing": (("\treturn *end == 0 && isfinite(*value);", "\treturn isfinite(*value);"), "refused"),
    # a key's springs of another rig's count kept going, not started again
    "recount-not-fresh": (("\t\tentry->spring_count = entry->springs ? spring_count : 0;\n\t\tentry->fresh = 1;",
                           "\t\tentry->spring_count = entry->springs ? spring_count : 0;"), "states"),
    # names matched by their hashes alone
    "hash-alone": ((" && name_is(bones[index].name, json->text + t->start, t->end - t->start))", ")"), "refused"),
    # a spring's stability under the old rule (stiffness h^2 + 2 damping h under 8)
    "loose-stability": (("2.0 * rule->values[1] * MOD_RIG_SPRING_STEP >= 4.0",
                         "2.0 * rule->values[1] * MOD_RIG_SPRING_STEP >= 8.0"),
                        "refused"),
    # the springs' states of another model forgotten, not this one's
    "forget-object": (("(entry->key & 0xffffffffULL) == ((unsigned long long)low & 0xffffffffULL)",
                       "(entry->key >> 32) == ((unsigned long long)low & 0xffffffffULL)"),
                      "states"),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("mod_rigs", generated(fault)), case)
    if status == 0:
        with pytest.raises(AssertionError):
            check(case, output)
    else:
        assert status == CHECK_FAILED, f"the code with a fault ({control}) crashed '{case}': {output}"
