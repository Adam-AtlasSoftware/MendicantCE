"""The foliage's sun shadows in PRISM's traced lightings (docs/prism_bake.md "The moving objects' sun shadows"):

- The moving objects off the screen about the camera (render_objects.c's render_off_screen_casters: b30's
  tree_leafy_medium, an animated scenery the bake leaves to the frame) are drawn in the traced modes' G-buffer pass
  as shadow casters alone (XGPU_GBUFFER_FLAG_TRACE_ONLY with _OFF_SCREEN): captured into the objects' structure as
  the window's objects are (instance masks 4 and 8, not the player's body's 16), never rasterized, so that a tree
  above or behind the camera still shades the ground in the view. Before, its shadow came and went as its canopy
  left and entered the screen.
- Raster's light pass turns an object's normal that faces away from the eye (a two-sided leaf card seen from behind)
  as Path Traced's surface_at does: before, a leaf's sun came and went as it swayed or the eye moved round it.
"""
import math
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OBJECTS = (ROOT / "source/render/render_objects.c").read_text()
DEFERRED = (ROOT / "port/linux/game/prism_deferred.c").read_text()
STREAM_H = (ROOT / "port/linux/src/xgpu_stream.h").read_text()
HOST = (ROOT / "port/linux/vulkan/xgpu_vulkan_stream.c").read_text()
PT = (ROOT / "port/linux/vulkan/xgpu_vulkan_pt.glsl").read_text()


def _raster():
    text = (ROOT / "port/linux/vulkan/xgpu_vulkan_bake_glsl.inc").read_text()
    body = text.split("static const char raster_source[] =", 1)[1].split('";\n', 1)[0] + '"'
    return "".join(re.findall(r'"((?:\\.|[^"\\])*)"', body)).replace("\\n", "\n")


RASTER = _raster()


def _define(text, name):
    return int(re.search(r"#define %s (\d+)u?l?\b" % name, text).group(1), 0)


def _function(text, name):
    start = re.search(r"static void %s\(\n[^;{]*\)\n\{" % name, text).start()
    end = text.index("\n}\n", start)
    return text[start:end]


# ---------- the off-screen casters' draws

def test_flag_is_its_own_bit_and_the_game_sends_it():
    flags = {name: _define(STREAM_H, name) for name in re.findall(r"#define (XGPU_GBUFFER_FLAG_\w+) \d+u", STREAM_H)}
    off = flags["XGPU_GBUFFER_FLAG_OFF_SCREEN"]
    assert off & (off - 1) == 0
    assert all(not (value & off) for name, value in flags.items() if name != "XGPU_GBUFFER_FLAG_OFF_SCREEN")
    assert _define(DEFERRED, "DRAW_OFF_SCREEN") == off
    assert _define(DEFERRED, "DRAW_TRACE_ONLY") == flags["XGPU_GBUFFER_FLAG_TRACE_ONLY"]
    assert "drawing ? DRAW_TRACE_ONLY | DRAW_OFF_SCREEN : 0" in DEFERRED
    # (each draw of the object and of what it carries: its flags or'd into every object's)
    assert "prism_deferred.body_flags |\n\t\tprism_deferred.off_screen_flags;" in DEFERRED


def test_host_traces_them_as_the_windows_objects_never_draws_them():
    branch = HOST.split("if (gbuffer.flags & XGPU_GBUFFER_FLAG_TRACE_ONLY)", 1)[1].split("\n\t\treturn;\n\t}", 1)[0]
    assert "int off_screen = (gbuffer.flags & XGPU_GBUFFER_FLAG_OFF_SCREEN) != 0;" in branch
    # (not the player's body's mask 16: the first-person view's rays see them)
    assert "capture_self = !off_screen;" in branch
    # (never the static scenery the bake holds, by either mode's mark)
    assert "XGPU_GBUFFER_FLAG_STATIC_SCENERY" in branch and "XGPU_SCENE_INSTANCE_IN_TLAS" in branch
    assert "prepass_rt_capture(input, definition, 1, gbuffer.pass_number | 0x80000000u);" in branch


def test_only_in_the_traced_modes_g_buffer_pass():
    rule = DEFERRED.split("boolean prism_deferred_casters_traced(", 1)[1].split("\n}\n", 1)[0]
    assert "if (!render_gbuffer_pass)" in rule
    # (the body's rule, without display.player_shadow: Path Traced, or Raster's traced shadows or occlusion)
    assert ("prism_deferred.pathtraced ||\n\t\t(prism_deferred.raster && (prism_deferred.raster_object_shadows || "
            "prism_deferred.raster_object_occlusion))") in rule
    call = OBJECTS.split("void render_objects(\n", 1)[1].split("\n}\n", 1)[0]
    assert "if (render_gbuffer_pass && prism_deferred_casters_traced())" in call
    assert call.index("while (first_person_pass);") < call.index("render_off_screen_casters(&data);")


def test_casters_chosen_as_the_cascades_casters():
    body = _function(OBJECTS, "render_off_screen_casters")
    # (the window's rendered clusters, both lists, within the cascades' reach of the camera)
    assert "render.rendered_cluster_count" in body
    assert "cluster_get_first_collideable_object" in body and "cluster_get_first_noncollideable_object" in body
    assert "reach = PRISM_SHADOW_CASTERS_REACH + radius;" in body
    # (not those the window draws, the static scenery, the first-person camera's, the attached, the menus')
    assert "render_object_globals.rendered_object_indices[index]" in body
    # (only those whose shadow can fall in the view, under a sun)
    assert "!off_screen_shadow_seen(&center, radius, &sun)" in body
    assert "render_sky_sun(sky_index, &sun, &color, &power)" in body
    for rule in ("prism_bake_object_static(object_index)", "object_is_first_person_camera(object_index)",
                 "object->object.parent_object_index != NONE", "menu_spartan_object(object_index)"):
        assert rule in body, rule
    # (each object alone, its flags on only while it is drawn)
    assert body.index("prism_deferred_off_screen(TRUE);") < body.index("render_object(data);") < \
        body.index("prism_deferred_off_screen(FALSE);")
    assert "data->port_flags = RENDER_DATA_ONE_OBJECT;" in body
    assert "count < PRISM_OFF_SCREEN_CASTERS_MOST" in body


def _model(objects, camera, drawn, reach_most):
    """the casters' rule: (name, centre, radius, static, first_person, attached) a list"""
    out = []
    for name, centre, radius, static, first_person, attached in objects:
        if name in drawn:
            continue
        reach = reach_most + radius
        if sum((a - b) ** 2 for a, b in zip(centre, camera)) > reach * reach:
            continue
        if attached or first_person or static:
            continue
        out.append(name)
    return out


def test_model_of_the_rule():
    reach = float(re.search(r"#define PRISM_SHADOW_CASTERS_REACH ([\d.]+)f", OBJECTS).group(1))
    camera = (-20.0, 40.0, 9.0)
    objects = [
        ("tree above", (-21.0, 41.0, 14.0), 6.0, False, False, False),
        ("tree behind", (-10.0, 50.0, 10.0), 6.0, False, False, False),
        ("tree far", (-20.0 + reach + 7.0, 40.0, 9.0), 6.0, False, False, False),
        ("tree drawn", (-25.0, 45.0, 9.0), 6.0, False, False, False),
        ("baked shrub", (-22.0, 38.0, 8.0), 1.0, True, False, False),
        ("player", camera, 0.5, False, True, False),
        ("rifle", camera, 0.3, False, False, True),
    ]
    assert _model(objects, camera, {"tree drawn"}, reach) == ["tree above", "tree behind"]


def _shadow_seen(centre, radius, sun, visible, reach):
    """off_screen_shadow_seen's walk: spheres a radius apart along the shadow, away from the sun"""
    radii = float(re.search(r"#define PRISM_OFF_SCREEN_SHADOW_RADII ([\d.]+)f", OBJECTS).group(1))
    least = float(re.search(r"#define PRISM_OFF_SCREEN_SUN_LEAST ([\d.]+)f", OBJECTS).group(1))
    length = min(radii * radius / max(sun[2], least), reach)
    step = max(radius, 0.5)
    along = 0.0
    while True:
        along = min(along, length)
        if visible([c - s * along for c, s in zip(centre, sun)], radius):
            return True
        if along >= length:
            return False
        along += step


def test_model_of_the_shadow_walk():
    """a camera at the origin looking along +x (a 90 degree cone), the sun low behind it: a tree behind the camera
    shades the ground in front; with the sun ahead its shadow falls away behind and it is left out"""
    reach = float(re.search(r"#define PRISM_SHADOW_CASTERS_REACH ([\d.]+)f", OBJECTS).group(1))

    def visible(p, r):
        d = math.sqrt(sum(a * a for a in p))
        return p[0] + r * math.sqrt(2.0) > d * math.cos(math.radians(45.0))

    tree = (-6.0, 0.0, 5.0)
    behind = [-0.8, 0.0, 0.6]
    ahead = [0.8, 0.0, 0.6]
    assert _shadow_seen(tree, 3.0, behind, visible, reach)
    assert not _shadow_seen(tree, 3.0, ahead, visible, reach)
    # (the walk ends: a long shadow is cut at the reach)
    assert not _shadow_seen((-200.0, 0.0, 5.0), 3.0, [0.0, 1.0, 0.01], visible, reach)


# ---------- a leaf's normal seen from behind

def test_raster_mirrors_an_objects_normal_as_path_traced():
    assert "if (toward < 0.0 && g.instance != 0u)\n        n = normalize(n - 2.0 * toward * g.eye);" in PT
    assert ("float toward = dot(facing_normal, eye_dir);\n    if (has_normal && toward < 0.0 && instance != 0u)\n"
            "        facing_normal = normalize(facing_normal - 2.0 * toward * eye_dir);") in RASTER
    # (before the normal's first use: the reflection, the volume's lookup, the sun's facing and its ray)
    assert RASTER.index("facing_normal = normalize(facing_normal - 2.0") < RASTER.index("vec3 refl = reflect(")


def _mirror(n, eye):
    t = sum(a * b for a, b in zip(n, eye))
    if t >= 0.0:
        return n
    m = [a - 2.0 * t * b for a, b in zip(n, eye)]
    k = math.sqrt(sum(a * a for a in m))
    return [a / k for a in m]


def test_a_swaying_card_keeps_its_sun():
    """a card between the eye and the sun, seen from its back as it sways a few degrees about facing the eye: its
    normal mirrored always faces the eye, so the side the eye sees is lit through the sway (the raw normal's is its
    far side's, in shade)"""
    eye = [0.0, -1.0, 0.0]
    sun = [0.3, -0.5, 0.81]
    k = math.sqrt(sum(a * a for a in sun))
    sun = [a / k for a in sun]
    signs, raw = set(), set()
    for degrees in range(-12, 13, 3):
        a = math.radians(degrees)
        n = [math.sin(a), math.cos(a), 0.0]  # (its back to the eye)
        m = _mirror(n, eye)
        assert sum(x * y for x, y in zip(m, eye)) >= 0.0
        signs.add(sum(x * y for x, y in zip(m, sun)) > 0.0)
        raw.add(sum(x * y for x, y in zip(n, sun)) > 0.0)
    assert signs == {True} and raw == {False}
