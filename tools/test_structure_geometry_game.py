"""The structure geometry provider (port/linux/game/structure_geometry.c, debug.structure_geometry_provider) in the
game, with sidecars made here: "sidecar" reads a BSP's sections (inflated and hashed in one pass) and decodes them
against the BSP as the map has it, and says so; a section whose bytes are not its directory's, or a geometry that
names a vertex the BSP has not, leaves the whole BSP as the map has it, in one line; on a10 the BSP a switch goes to
is decoded ahead, on the provider's thread, before the switch (switch_bsp, sent to the script console), and the
sidecars stay the map's after mods_enable; "none" (the default) says and reads nothing. The runs have no renderer
(debug.null_renderer), so no buffers are made: what is drawn, the counters, the identity's frames and the ray-traced
lighting's gate are a GPU run's (v5 notes). Needs this computer's Linux build and the maps (MAP_SIDECAR_MAPS)."""
import pytest

import lightmap_fingerprint
import structure_fingerprint
from test_map_sidecar import ZLIB_CODEC, Section, sidecar_bytes
from test_map_sidecar_game import MAP, MAPS, TOML, game, run_game  # noqa: F401 (the fixture)
from test_structure_geometry import REF, geom_bytes, identity_part, lmuv_bytes, real_materials


def bsps(map_name, every=True):
    """a map's BSPs: {index: (fingerprint, its materials)} (every material, or only the first)"""
    if not (MAPS / (map_name + ".map")).is_file():
        pytest.skip("needs %s.map (MAP_SIDECAR_MAPS)" % map_name)
    cache = lightmap_fingerprint.TagCache(MAPS / (map_name + ".map"))
    found = {}
    for index, structure, _ in cache.bsps():
        materials, _ = real_materials(cache, structure)
        found[index] = (structure_fingerprint.fingerprint(cache, structure), materials if every else materials[:1])
    return found


@pytest.fixture(scope="module")
def bsp():
    """Blood Gulch's BSP 0: its fingerprint, and its materials"""
    return bsps(MAP)[0]


def sections(index, fingerprint, parts):
    return [Section(b"GEOM", index, geom_bytes(parts), codec=ZLIB_CODEC, fingerprint=fingerprint),
            Section(b"LMUV", index, lmuv_bytes(parts), codec=ZLIB_CODEC, fingerprint=fingerprint)]


def provider_lines(game, tmp_path, provider, content, map_name=MAP, seconds=8, commands=()):
    run_game(game, tmp_path, {"enhanced": (TOML % "enhanced", {map_name + ".prsx": content})}, map_name=map_name,
             seconds=seconds, commands=commands, environment={"HALO_STRUCTURE_GEOMETRY_PROVIDER": provider})
    log = (tmp_path / "data" / "debug.txt").read_text(errors="replace")
    return [line.split("  ", 1)[-1] for line in log.splitlines()
            if "structure geometry:" in line or "switch_bsp" in line or "loaded with" in line]


def test_a_sidecar_is_decoded_against_the_bsp(game, bsp, tmp_path):
    fingerprint, materials = bsp
    parts = [identity_part(material) for material in materials]
    lines = provider_lines(game, tmp_path, "sidecar", sidecar_bytes(sections(0, fingerprint, parts)))
    found = [line for line in lines if "bsp 0 decoded from map sidecar %s.prsx of enhanced" % MAP in line]
    assert len(found) == 1, lines
    vertices = sum(len(material.vertices) for material in materials)
    triangles = sum(len(material.surfaces) for material in materials)
    assert ": %d parts (0 left out), %d vertices (0 split at lightmap seams, 0 seams kept), %d triangles" % (
        len(parts), vertices, triangles) in found[0], found
    # (no renderer: no buffers, so the whole BSP is the map's, in one line)
    drawn = [line for line in lines if "bsp 0 drawn as the map has it" in line]
    assert not drawn, lines
    made = [line for line in lines if "bsp 0 from map sidecar %s.prsx of enhanced: %d of its " % (MAP, len(parts)) in line]
    assert len(made) == 1, lines


def test_a_fault_leaves_the_whole_bsp_as_the_map_has_it(game, bsp, tmp_path):
    """a reference the BSP has not, and a section whose bytes are not its directory's (found as it is inflated for
    the decode, the one pass): one line, and nothing decoded; a surface in two parts: decoded, and the whole BSP the
    map's"""
    fingerprint, materials = bsp
    parts = [identity_part(material) for material in materials]
    parts[0].vertices = [(REF, {"ref": len(materials[0].vertices)})] + parts[0].vertices[1:]
    good = [identity_part(material) for material in materials]
    stored = sections(0, fingerprint, good)
    stored[1].codec = 0
    tampered = bytearray(sidecar_bytes(stored))
    tampered[-3] ^= 1
    for name, content, why in (("reference", sidecar_bytes(sections(0, fingerprint, parts)),
                                "a reference names no stock value of this BSP"),
                               ("hash", bytes(tampered), "a section's SHA-256 is not its directory's")):
        (tmp_path / name).mkdir()
        lines = provider_lines(game, tmp_path / name, "sidecar", content)
        assert lines == ["structure geometry: bsp 0 drawn as the map has it: map sidecar %s.prsx of enhanced: %s"
                         % (MAP, why)], (name, lines)
    # a surface in two parts: decoded, but no material of the BSP is drawn from it (not some and not others)
    overlapping = good + [identity_part(materials[0])]
    (tmp_path / "overlap").mkdir()
    lines = provider_lines(game, tmp_path / "overlap", "sidecar", sidecar_bytes(sections(0, fingerprint, overlapping)))
    assert [line for line in lines if "decoded from" not in line] == [
        "structure geometry: bsp 0 drawn as the map has it: map sidecar %s.prsx of enhanced: a material of it is not one "
        "its parts can draw" % MAP], lines


def test_no_provider_reads_nothing(game, bsp, tmp_path):
    """"none": a sidecar bound (map-sidecar's) is neither read nor decoded, and nothing is said"""
    fingerprint, materials = bsp
    tampered = bytearray(sidecar_bytes(sections(0, fingerprint, [identity_part(material) for material in materials])))
    tampered[-3] ^= 1
    assert provider_lines(game, tmp_path, "none", bytes(tampered)) == []


def test_the_bsp_a_switch_goes_to_is_decoded_ahead(game, tmp_path):
    """a10: the first BSP decoded as the map loads; those it switches to (its trigger volumes' destinations, and the
    BSPs beside it) on the provider's thread, before any switch; after mods_enable false (the sidecars stay the
    map's) a switch_bsp to one takes its decode ready, decoding nothing again"""
    found = bsps("a10", every=False)
    content = sidecar_bytes([section for index, (fingerprint, materials) in sorted(found.items())
                             for section in sections(index, fingerprint, [identity_part(materials[0])])])
    lines = provider_lines(game, tmp_path, "sidecar", content, map_name="a10", seconds=30,
                           commands=[("bsp 1 decoded from map sidecar", "mods_enable false"),
                                     ("ones it loaded with", "switch_bsp 1")])
    one = [line for line in lines if line.startswith("structure geometry: bsp 1 ")]
    assert [line.split(":")[1].rstrip("0123456789") for line in one] == [
        " bsp 1 decoded from map sidecar a10.prsx of enhanced", " bsp 1 switched to at tick ",
        " bsp 1 from map sidecar a10.prsx of enhanced"], lines
    assert one[1].endswith("its decode ready") and ": 1 of its " in one[2], one
    assert lines.index(one[0]) < [n for n, line in enumerate(lines) if "loaded with" in line][0] < lines.index(one[1])
