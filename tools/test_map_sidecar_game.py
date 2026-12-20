"""Map sidecars (docs/mods.md) in the game: Blood Gulch with sidecars of mods made here, and the lines the game logs
for them. A sidecar whose sections are made for its BSP's structure fingerprint is bound to the BSP (no section is
read to bind it), and the fingerprint the game logs is the one tools/structure_fingerprint.py finds in the map, for
every BSP of a10 and of Damnation and Longest (one BSP each), and on a copy of Damnation whose light cards are made
lit (so in geo1) it is taken before the cards are moved; one made for another BSP's data is passed over quietly (a
line of the log); a malformed one is refused; of two for the BSP, the last in the load order is bound and the one
before it is not read, and of 34 the last 32 are read; mods_enable while the map plays changes nothing until the next
map's load, and mods_reload with the same sidecars says nothing (the script console, debug.telnet_console). The negative controls
are runs with no mod, with a mod with no sidecar, with a mod not for the map, and with a FIFO of a sidecar's name,
which is not listed, so never opened. Needs this computer's Linux build (build/linux_x86_64/halo, or
build/linux_arm64/halo) and the maps (MAP_SIDECAR_MAPS, else assets/maps). The runs have no renderer
(debug.null_renderer) and no window."""
import os
import platform
import shutil
import signal
import socket
import struct
import subprocess
import threading
import time
import zlib
from pathlib import Path

import pytest

import structure_fingerprint
from lightmap_fingerprint import (HEADER_SIZE, LIGHTMAP_MATERIALS, LIGHTMAP_SIZE, MATERIAL_COMPRESSED_SIZE,
                                  MATERIAL_FIRST_SURFACE, MATERIAL_SURFACE_COUNT, STRUCTURE_BSP_SURFACES,
                                  MATERIAL_LIGHTMAP_VERTEX_COUNT, MATERIAL_SIZE, MATERIAL_VERTEX_COUNT,
                                  SCENARIO_STRUCTURE_BSPS, STRUCTURE_BSP_LIGHTMAPS, TagCache)
from test_map_sidecar import ZLIB_CODEC, Section, sidecar_bytes

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / ("linux_arm64" if platform.machine().lower() in ("aarch64", "arm64") else "linux_x86_64")
MAPS = Path(os.environ.get("MAP_SIDECAR_MAPS", ROOT / "assets" / "maps"))
MAP = "bloodgulch"
LEVEL = "levels\\test\\bloodgulch\\bloodgulch"
FILES = ("halo", "libSDL3.so.0", "openh1.assets", "prepared.records", "masters.txt", "relays.txt", "brokers.txt")
TOML = 'name = "%s"\nversion = "1"\n'
CONSOLE_PORT = 24071


@pytest.fixture(scope="module")
def fingerprint():
    """Blood Gulch's BSP 0's structure fingerprint, as the tool finds it in the map"""
    if not (MAPS / (MAP + ".map")).is_file():
        pytest.skip("needs %s.map (MAP_SIDECAR_MAPS)" % MAP)
    found = dict(structure_fingerprint.fingerprints(MAPS / (MAP + ".map")))
    return found[0]


@pytest.fixture(scope="module")
def game(tmp_path_factory):
    """the Linux build, copied to a folder of its own (its config.toml is written beside it)"""
    if not (BUILD / "halo").is_file() or not (MAPS / (MAP + ".map")).is_file():
        pytest.skip("needs %s and %s.map (MAP_SIDECAR_MAPS)" % ((BUILD / "halo").relative_to(ROOT), MAP))
    folder = tmp_path_factory.mktemp("game")
    for name in FILES:
        if (BUILD / name).is_file():
            shutil.copy2(BUILD / name, folder / name)
    return folder / "halo"


def console(data, commands, done):
    """each (text, command): the command sent to the script console (debug.telnet_console, one connection) once the
    log has the text"""
    connection = None
    try:
        for text, command in commands:
            while not done.is_set():
                log = data / "debug.txt"
                if log.is_file() and text in log.read_text(errors="replace"):
                    break
                time.sleep(0.2)
            while not done.is_set() and connection is None:
                try:
                    connection = socket.create_connection(("127.0.0.1", CONSOLE_PORT), timeout=5)
                except OSError:
                    time.sleep(0.2)
            if done.is_set():
                return
            connection.sendall(("%s\r\n" % command).encode())
            time.sleep(0.5)
    finally:
        if connection is not None:
            connection.close()


def run_game(game, tmp_path, mods, map_name=MAP, seconds=8, commands=(), environment=None, maps=MAPS):
    """the game on a map (Blood Gulch) for a few seconds with `mods` ({folder: (mod.toml, {file: bytes, or None for
    a FIFO})}), sent `commands` ((text, command): once the log has the text): its log's lines that name a map
    sidecar"""
    data, saves = tmp_path / "data", tmp_path / "saves"
    data.mkdir()
    saves.mkdir()
    (data / "maps").symlink_to(maps.resolve())
    (data / "init.txt").write_text("map_name %s\n" % map_name, encoding="ascii")
    for folder, (toml, files) in mods.items():
        (data / "mods" / folder / "maps").mkdir(parents=True)
        (data / "mods" / folder / "mod.toml").write_text(toml, encoding="utf-8")
        for name, content in files.items():
            if content is None:
                os.mkfifo(data / "mods" / folder / "maps" / name)
            else:
                (data / "mods" / folder / "maps" / name).write_bytes(content)
    environment = {**os.environ, "HALO_DATA_ROOT": str(data), "HALO_SAVE_ROOT": str(saves),
                   "HALO_EXIT_AFTER": str(seconds), "HALO_NULL_RENDERER": "1", "HALO_HIDDEN_WINDOW": "1",
                   "HALO_NO_AUDIO": "1", "HALO_VOLUME": "0", "SDL_AUDIODRIVER": "dummy", "HALO_NET_ONLINE": "0",
                   "HALO_MOVIES": "false", "HALO_MENU_PICTURES": "false",
                   "SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT": "0x0000/0x0000",
                   "SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS": "0", "SDL_JOYSTICK_HIDAPI": "0", **(environment or {})}
    if commands:
        environment.update({"HALO_TELNET_CONSOLE": "1", "HALO_TELNET_CONSOLE_PORT": str(CONSOLE_PORT)})
    process = subprocess.Popen([str(game)], cwd=game.parent, env=environment, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, start_new_session=True)
    done = threading.Event()
    sender = threading.Thread(target=console, args=(data, commands, done), daemon=True)
    sender.start()
    try:
        output, _ = process.communicate(timeout=240 + seconds)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        process.communicate()
        pytest.fail("the game did not exit")
    finally:
        done.set()
        sender.join(timeout=5)
    assert process.returncode == 0, output[-4000:]
    log = output + (data / "debug.txt").read_text(errors="replace")
    lines = [line.split("  ", 1)[-1] for line in log.splitlines() if "map sidecar" in line]
    assert not list(saves.glob("**/map_sidecar*")) and not list(saves.glob("**/map_content*")), "nothing is kept"
    return lines


def geometry(fingerprint, extra=b""):
    """a sidecar's sections for Blood Gulch's BSP 0, made for `fingerprint`"""
    return [Section(b"GEOM", 0, b"geometry of bsp 0 " * 400 + extra, codec=ZLIB_CODEC, fingerprint=fingerprint),
            Section(b"LMUV", 0, b"its lightmap coordinates", fingerprint=fingerprint)]


def named(lines, mod):
    found = [line for line in lines if " of %s on" % mod in line]
    assert len(found) == 1, (mod, lines)
    return found[0]


def text(fingerprint):
    return structure_fingerprint.text(fingerprint)


def test_a_sidecar_made_for_the_bsp_is_bound(game, fingerprint, tmp_path):
    """and the fingerprint the game finds is the tool's; binding reads no section (one whose bytes are not its
    directory's is bound all the same: its consumer, which reads it, refuses it)"""
    tampered = bytearray(sidecar_bytes(geometry(fingerprint)))
    tampered[-3] ^= 1
    lines = run_game(game, tmp_path, {"enhanced": (TOML % "enhanced", {MAP + ".prsx": bytes(tampered)})})
    line = named(lines, "enhanced")
    assert "on %s, bsp 0 (%s): bound, 2 sections" % (MAP, text(fingerprint)) in line, line


def test_each_fault_leaves_the_bsp_as_the_map_has_it(game, fingerprint, tmp_path):
    for mod, content, expected in (
            ("other", sidecar_bytes(geometry(fingerprint ^ 1)),
             "bsp 0 (%s): not this bsp's, its sections for it are made for %s" % (text(fingerprint), text(fingerprint ^ 1))),
            ("malformed", sidecar_bytes(geometry(fingerprint), format=1),
             "refused: it is of a format this build does not read"),
            ("required", sidecar_bytes(geometry(fingerprint) + [Section(b"ZZZZ", 0, b"later")]),
             "refused: it has a required section of a type this build does not know")):
        folder = tmp_path / mod
        folder.mkdir()
        lines = run_game(game, folder, {mod: (TOML % mod, {MAP + ".prsx": content})})
        assert expected in named(lines, mod), (mod, lines)
        assert not [line for line in lines if "bound" in line], mod


@pytest.mark.parametrize("map_name", ["a10", "damnation", "longest"])
def test_the_game_finds_the_tools_fingerprint_of_every_bsp(game, tmp_path, map_name):
    """the C fingerprint, of each BSP as it is read and before its light cards are fixed, is the tool's: a10's nine
    BSPs (read ahead under the loading screen, and those switched to), and Damnation's and Longest's one (no read
    ahead: its first load, with light cards)"""
    if not (MAPS / (map_name + ".map")).is_file():
        pytest.skip("needs %s.map (MAP_SIDECAR_MAPS)" % map_name)
    found = dict(structure_fingerprint.fingerprints(MAPS / (map_name + ".map")))
    sections = []
    for index, value in sorted(found.items()):
        sections += [Section(b"GEOM", index, b"geometry %d" % index, fingerprint=value),
                     Section(b"LMUV", index, b"coordinates %d" % index, fingerprint=value)]
    lines = run_game(game, tmp_path, {"enhanced": (TOML % "enhanced", {map_name + ".prsx": sidecar_bytes(sections)})},
                     map_name=map_name, seconds=12)
    bound = {}
    for line in lines:
        if ": bound, 2 sections" in line:
            index = int(line.split(", bsp ")[1].split(" ")[0])
            bound[index] = line.split("(")[1].split(")")[0]
    assert bound, lines
    for index, value in bound.items():
        assert value == text(found[index]), (index, lines)
    if map_name == "a10":
        assert len(bound) == len(found) == 9, lines
    else:
        assert list(bound) == [0] and len(found) == 1, lines


def lit_cards_map(maps, name, folder):
    """the maps folder with `name`'s light cards made lit, as a structure fingerprint takes a material (as many of
    its vertices as its block has room for with a lightmap vertex each), so that geo1 covers their vertices and the
    texture coordinates structure_card_edges_fix moves: its others linked. The materials made lit"""
    folder.mkdir()
    for other in maps.iterdir():
        if other.name != name + ".map":
            (folder / other.name).symlink_to(other.resolve())
    cache = TagCache(maps / (name + ".map"))
    data = bytearray(cache.file)
    lit = []
    for _, structure, _ in cache.bsps():
        base, reference = [pair for pair in bsp_bases(cache) if cache.u32(pair[0]) == structure][0]
        file_offset = cache.i32(reference)
        count, address = cache.i32(structure + STRUCTURE_BSP_LIGHTMAPS), cache.u32(structure + STRUCTURE_BSP_LIGHTMAPS + 4)
        for lightmap in range(count):
            element = address + lightmap * LIGHTMAP_SIZE
            for index in range(cache.i32(element + LIGHTMAP_MATERIALS)):
                material = cache.u32(element + LIGHTMAP_MATERIALS + 4) + index * MATERIAL_SIZE
                vertices = cache.i32(material + MATERIAL_VERTEX_COUNT)
                if "light" in cache.tag_name(cache.u32(material + 0xC)) and vertices > 0 and \
                        cache.i32(material + MATERIAL_LIGHTMAP_VERTEX_COUNT) == 0:
                    at = file_offset + material - base
                    # (as many vertices as its block has room for with a lightmap vertex each: the blocks of the
                    # map's cards follow on, and the game refuses one over another)
                    lit_count = cache.i32(material + MATERIAL_COMPRESSED_SIZE) // 40
                    struct.pack_into("<i", data, at + MATERIAL_VERTEX_COUNT, lit_count)
                    struct.pack_into("<i", data, at + MATERIAL_LIGHTMAP_VERTEX_COUNT, lit_count)
                    # (its triangles' corners on the vertices it keeps, as the game would correct them)
                    surfaces = cache.u32(structure + STRUCTURE_BSP_SURFACES + 4)
                    first = cache.i32(material + MATERIAL_FIRST_SURFACE)
                    for surface in range(first, first + cache.i32(material + MATERIAL_SURFACE_COUNT)):
                        for corner in range(3):
                            where = surfaces + surface * 6 + corner * 2
                            if cache.u32(where) & 0xFFFF >= lit_count:
                                struct.pack_into("<H", data, file_offset + where - base, lit_count - 1)
                    lit.append((lightmap, index))
    (folder / (name + ".map")).write_bytes(bytes(data[:HEADER_SIZE]) + zlib.compress(bytes(data[HEADER_SIZE:]), 1))
    return lit


def bsp_bases(cache):
    """each BSP's base address, and the address of its reference (its file offset first)"""
    scenario = cache.scenario()
    references = cache.u32(scenario + SCENARIO_STRUCTURE_BSPS + 4)
    return [(cache.u32(references + index * 0x20 + 8), references + index * 0x20)
            for index in range(cache.i32(scenario + SCENARIO_STRUCTURE_BSPS))]


def test_the_fingerprint_is_taken_before_light_cards_are_fixed(game, tmp_path):
    """Damnation's light cards are moved as the map loads (structure_card_edges_fix, with no texture mod) but are
    unlit, so not in geo1: with them made lit (a copy of the map), geo1 covers their vertices, and the game's is still
    the tool's, of the map as it is read: taken before the cards are moved, not after"""
    if not (MAPS / "damnation.map").is_file():
        pytest.skip("needs damnation.map (MAP_SIDECAR_MAPS)")
    maps = tmp_path / "maps"
    lit = lit_cards_map(MAPS, "damnation", maps)
    assert len(lit) >= 22, lit
    before = dict(structure_fingerprint.fingerprints(MAPS / "damnation.map"))[0]
    found = dict(structure_fingerprint.fingerprints(maps / "damnation.map"))[0]
    assert found != before, "the cards made lit are in geo1"
    sections = [Section(b"GEOM", 0, b"geometry", fingerprint=found), Section(b"LMUV", 0, b"coordinates", fingerprint=found)]
    run = tmp_path / "run"
    run.mkdir()
    lines = run_game(game, run, {"enhanced": (TOML % "enhanced", {"damnation.prsx": sidecar_bytes(sections)})},
                     map_name="damnation", seconds=10, maps=maps)
    log = (run / "data" / "debug.txt").read_text(errors="replace")
    assert "light cards of levels\\test\\damnation\\shaders\\mp light dim white kept off" in log, "the cards move"
    assert [line for line in lines if "bsp 0 (%s): bound, 2 sections" % text(found) in line], lines


def test_mods_enable_mid_map_changes_nothing_until_the_next_load(game, fingerprint, tmp_path):
    """the sidecars are the map's from its load: mods_enable false while it plays is said once, and nothing of a
    sidecar is opened, bound or let go of for it"""
    lines = run_game(game, tmp_path, {"enhanced": (TOML % "enhanced", {MAP + ".prsx": sidecar_bytes(
        geometry(fingerprint))})}, seconds=14, commands=[(": bound, 2 sections", "mods_enable false"),
                                                          ("ones it loaded with", "mods_enable true")])
    assert len([line for line in lines if "bound" in line]) == 1, lines
    assert len([line for line in lines if "loaded with" in line]) == 1, lines


def test_the_last_in_the_load_order_is_bound(game, fingerprint, tmp_path):
    """the sidecars are read from the last in the load order: the first with sections for the BSP made for it is
    taken, and those before it are not read for it; one after it made for another BSP's data does not stop it"""
    mods = {"a_first": (TOML % "first", {MAP + ".prsx": sidecar_bytes(geometry(fingerprint))}),
            "b_second": (TOML % "second", {MAP + ".prsx": sidecar_bytes(geometry(fingerprint, b"two"))}),
            "c_third": (TOML % "third", {MAP + ".prsx": sidecar_bytes(geometry(fingerprint ^ 2))}),
            "d_elsewhere": (TOML % "elsewhere" + 'maps = ["a10"]\n', {MAP + ".prsx": sidecar_bytes(geometry(fingerprint))})}
    lines = run_game(game, tmp_path, mods)
    assert "not this bsp's" in named(lines, "c_third")
    assert "bound" in named(lines, "b_second")
    assert not [line for line in lines if " of a_first" in line or " of d_elsewhere" in line], lines


def test_the_last_32_in_the_load_order_are_read(game, fingerprint, tmp_path):
    """of 34 mods' sidecars the last 32 are opened (those that would win a BSP) and the log says the first two were
    left out: the first's, made for the BSP, is not bound; the last's is (the 32 between are made for another BSP's
    data, so with the first 32 opened the first's would be)"""
    mods = {"m%02d" % index: (TOML % ("m%02d" % index), {MAP + ".prsx": sidecar_bytes(
        geometry(fingerprint if index in (0, 33) else fingerprint ^ 4))}) for index in range(34)}
    lines = run_game(game, tmp_path, mods)
    assert "34 map sidecars on %s: the first 2 in the load order left out" % MAP in "\n".join(lines), lines
    assert "bound" in named(lines, "m33")
    assert not [line for line in lines if " of m00 " in line or " of m01 " in line], lines


def test_a_reload_with_a_malformed_sidecar_is_no_change(game, fingerprint, tmp_path):
    """mods_reload mid-map with the same sidecars, one of them malformed (left out as the map loaded): no change to
    tell of, so no line saying a change takes effect at the next load"""
    mods = {"a_bad": (TOML % "bad", {MAP + ".prsx": b"PRSX" + bytes(12)}),
            "b_good": (TOML % "good", {MAP + ".prsx": sidecar_bytes(geometry(fingerprint))})}
    lines = run_game(game, tmp_path, mods, seconds=12, commands=[(": bound, 2 sections", "mods_reload")])
    assert "refused" in named(lines, "a_bad") and "bound" in named(lines, "b_good"), lines
    assert not [line for line in lines if "loaded with" in line], lines
    # (and a real change is still told of: the negative control)
    other = tmp_path / "change"
    other.mkdir()
    lines = run_game(game, other, mods, seconds=12, commands=[(": bound, 2 sections", "mods_enable false")])
    assert len([line for line in lines if "loaded with" in line]) == 1, lines


def test_no_sidecar_changes_nothing(game, fingerprint, tmp_path):
    """negative controls: no mod at all, a mod with no sidecar of the map (tag files only, or a sidecar of another
    map), and a FIFO with the sidecar's name, which is not a file of bytes and is not listed, so not opened (a FIFO
    opened would hold the game): nothing is said of sidecars"""
    for index, mods in enumerate(({}, {"tags_only": (TOML % "tags only", {"a10.prsx": sidecar_bytes(geometry(1))})},
                                  {"fifo": (TOML % "fifo", {MAP + ".prsx": None})})):
        folder = tmp_path / ("run%d" % index)
        folder.mkdir()
        assert run_game(game, folder, mods) == [], mods
