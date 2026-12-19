"""A map's content id (port/linux/src/map_content_id.c, docs/mods.md) on synthetic maps: the SHA-256 of the map's
body as it inflates, the same for a disc map at any compression level, a map already inflated and a cache slot's
copy, another for one changed byte; and the cache by path, size and modification time. The game's own C is
built and driven. A real map is also checked where one is at hand (MAP_CONTENT_ID_MAP, else assets/maps)."""
import hashlib
import os
import random
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "port/linux/src"
ZLIB = ROOT / "port/third_party/zlib"

DRIVER = r'''
#include "map_content_id.h"
#include <stdio.h>
#include <string.h>

int main(void)
{
	char line[2048];

	setvbuf(stdout, NULL, _IOLBF, 0);
	while (fgets(line, sizeof(line), stdin))
	{
		char *argument = line + strcspn(line, " \n");
		unsigned char id[MAP_CONTENT_ID_SIZE];
		char text[MAP_CONTENT_ID_TEXT_SIZE];

		line[strcspn(line, "\n")] = 0;
		if (*argument)
			*argument++ = 0;
		if (!strcmp(line, "id"))
		{
			if (map_content_id_of_path(argument, id))
			{
				map_content_id_text(id, text);
				printf("%s %lu\n", text, map_content_id_reads());
			}
			else
				printf("none %lu\n", map_content_id_reads());
		}
		else if (!strcmp(line, "cached"))
		{
			if (map_content_id_cached(argument, id))
			{
				map_content_id_text(id, text);
				printf("%s\n", text);
			}
			else
				printf("none\n");
		}
		else if (!strcmp(line, "mappath"))
		{
			char directory[256], name[256], path[512];
			int custom;

			if (sscanf(argument, "%255s %255s %d", directory, name, &custom) == 3 &&
				map_content_id_map_path(directory, name, custom, path, sizeof(path)))
				printf("%s\n", path);
			else
				printf("none\n");
		}
		else if (!strcmp(line, "cache"))
			map_content_id_cache_file(*argument ? argument : NULL);
		else if (!strcmp(line, "clear"))
			map_content_id_cache_clear();
		else if (!strcmp(line, "parse"))
		{
			if (map_content_id_parse(argument, id))
			{
				map_content_id_text(id, text);
				printf("%s\n", text);
			}
			else
				printf("none\n");
		}
		else if (!strcmp(line, "quit"))
			break;
	}
	return 0;
}
'''


@pytest.fixture(scope="module")
def driver_exe(tmp_path_factory):
    compiler = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    assert compiler, "C compiler required"
    work = tmp_path_factory.mktemp("map-content-id")
    (work / "driver.c").write_text(DRIVER)
    windows = sys.platform == "win32"
    flags = ["--target=i686-pc-windows-msvc", "-fuse-ld=lld", "-D_CRT_SECURE_NO_WARNINGS"] if windows else ["-D_GNU_SOURCE"]
    exe = work / ("driver.exe" if windows else "driver")
    files = ROOT / "port/windows/src/win32_files.c" if windows else SRC / "posix_files.c"
    sources = [work / "driver.c", SRC / "map_content_id.c", ROOT / "port/linux/game/mcc_sha256.c", files,
               *sorted(ZLIB.glob("*.c"))]
    result = subprocess.run([compiler, *flags, "-std=gnu89", "-Wall", "-Werror", "-DZ_PREFIX", "-I", str(SRC),
                             "-I", str(ZLIB), *map(str, sources), "-o", str(exe)], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    yield exe
    shutil.rmtree(work)


class Driver:
    """one process of the game's code, asked a line at a time (the cache is the process's)"""

    def __init__(self, exe):
        self.process = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def ask(self, line):
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()
        return self.process.stdout.readline().strip()

    def tell(self, line):
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def id(self, path):
        text, reads = self.ask("id %s" % path).split()
        return (None if text == "none" else text), int(reads)

    def cached(self, path):
        return self.ask("cached %s" % path)

    def close(self):
        self.tell("quit")
        self.process.wait(timeout=10)


@pytest.fixture
def driver(driver_exe):
    started = []

    def start():
        started.append(Driver(driver_exe))
        return started[-1]

    yield start
    for process in started:
        process.close()


def body_bytes(seed=1, size=700 * 1024):
    """a map's body: compressible (a map's tags are), not constant"""
    rng = random.Random(seed)
    words = [rng.randbytes(16) for _ in range(64)]
    return b"".join(rng.choice(words) for _ in range(size // 16))


def header(length, version=5, tag_offset=0x10000, tag_size=0x20000, scenario_type=1):
    data = bytearray(0x800)
    data[0:4] = b"daeh"
    struct.pack_into("<I", data, 4, version)
    struct.pack_into("<I", data, 8, length)
    struct.pack_into("<II", data, 0x10, tag_offset, tag_size)
    data[0x20:0x28] = b"test_map"
    struct.pack_into("<I", data, 0x60, scenario_type)
    struct.pack_into("<I", data, 0x64, 0xDEADBEEF)  # a checksum, which is not the body
    data[0x7FC:0x800] = b"toof"
    return bytes(data)


def expected_id(body, head=None):
    """the id: a SHA-256 of the header's version, tag data offset and size and scenario type word, then the body"""
    head = head or header(0x800 + len(body))
    return hashlib.sha256(b"map content id 2" + head[4:8] + head[0x10:0x18] + head[0x60:0x64] + body).hexdigest()


def inflated(body, **fields):
    return header(0x800 + len(body), **fields) + body


def disc(body, level=6, **fields):
    return header(0x800 + len(body), **fields) + zlib.compress(body, level)


def slot(body):
    """a cache slot: the inflated map, and zeros to a multiple of 64 KB"""
    data = inflated(body)
    return data + bytes(-len(data) % 65536)


def write(path, data, mtime=None):
    Path(path).write_bytes(data)
    if mtime is not None:
        os.utime(path, (mtime, mtime))
    return str(path)


def test_one_id_whatever_the_form(driver, tmp_path):
    body = body_bytes()
    expected = expected_id(body)
    random_body = os.urandom(300 * 1024)
    forms = {"level 0": disc(body, 0), "level 1": disc(body, 1), "level 6": disc(body, 6), "level 9": disc(body, 9),
             "inflated": inflated(body), "slot": slot(body)}
    tool = driver()
    ids = {name: tool.id(write(tmp_path / (name.replace(" ", "_") + ".map"), data))[0] for name, data in forms.items()}
    assert ids == {name: expected for name in forms}
    # a body that does not compress: its zlib stream is stored whole and the file is longer than the map
    for level in (0, 6):
        data = disc(random_body, level)
        assert len(data) > 0x800 + len(random_body)
        assert tool.id(write(tmp_path / "random.map", data, mtime=1_700_000_000 + level))[0] == expected_id(random_body)
    # (a level 0 disc map is longer than the map, which the id of a map already inflated was told by)
    level_zero = disc(body, 0)
    assert len(level_zero) > 0x800 + len(body)
    # the header's checksum, name and build are not the body or its loading
    other = bytearray(inflated(body))
    other[0x64:0x68] = b"\x01\x02\x03\x04"
    other[0x20:0x28] = b"renamed\0"
    assert tool.id(write(tmp_path / "header.map", bytes(other), mtime=1_700_000_100))[0] == expected


def test_what_changes_how_the_body_loads_is_in_the_id(driver, tmp_path):
    body = body_bytes()
    tool = driver()
    seen = {tool.id(write(tmp_path / "a.map", inflated(body), mtime=1_700_000_000))[0]}
    for index, fields in enumerate(({"tag_offset": 0x10001}, {"tag_size": 0x20001}, {"scenario_type": 2})):
        got = tool.id(write(tmp_path / "a.map", inflated(body, **fields), mtime=1_700_000_001 + index))[0]
        assert got == expected_id(body, header(0x800 + len(body), **fields))
        seen.add(got)
    assert len(seen) == 4
    # a map of another cache file version (Custom Edition's is 7) has no id
    assert tool.id(write(tmp_path / "ce.map", inflated(body, version=7)))[0] is None
    assert tool.id(write(tmp_path / "ce2.map", disc(body, version=7)))[0] is None


def test_one_changed_byte_is_another_id(driver, tmp_path):
    body = body_bytes()
    expected = expected_id(body)
    tool = driver()
    changed = bytearray(body)
    changed[len(changed) // 2] ^= 1
    ids = {tool.id(write(tmp_path / "a.map", disc(bytes(changed))))[0],
           tool.id(write(tmp_path / "b.map", inflated(bytes(changed))))[0]}
    assert ids == {expected_id(bytes(changed))}
    assert expected not in ids
    last = bytearray(body)
    last[-1] ^= 0x80
    assert tool.id(write(tmp_path / "c.map", disc(bytes(last))))[0] == expected_id(bytes(last))
    assert tool.id(write(tmp_path / "d.map", disc(body + b"\0")))[0] == expected_id(body + b"\0")


def test_what_is_not_a_whole_map_has_no_id(driver, tmp_path):
    body = body_bytes()
    tool = driver()
    good = disc(body)
    longest = 0x11600000
    bad = {"cut stream": good[:len(good) - 300], "short file": good[:0x400], "empty": b"",
           "no signature": bytes(0x800) + body,
           "a length past the body": header(0x800 + len(body) + 1) + zlib.compress(body),
           "a length under the header": header(0x700) + zlib.compress(body),
           "inflated and short": inflated(body)[:-5],
           # a whole map's stream, one byte over the longest map the game opens
           "a map one byte too long": header(longest + 1) + zlib.compress(bytes(longest + 1 - 0x800))}
    for name, data in bad.items():
        assert tool.id(write(tmp_path / "bad.map", data, mtime=1000 + len(name)))[0] is None, name
    assert tool.id(str(tmp_path / "missing.map"))[0] is None
    assert tool.id(str(tmp_path))[0] is None


def test_the_longest_map_has_an_id(driver, tmp_path):
    longest = 0x11600000
    body = bytes(longest - 0x800)
    got = driver().id(write(tmp_path / "longest.map", header(longest) + zlib.compress(body)))[0]
    assert got == expected_id(body, header(longest))


def stat_fields(path):
    info = os.stat(path)
    return {"size_low": info.st_size & 0xFFFFFFFF, "size_high": info.st_size >> 32, "sec": info.st_mtime_ns // 10**9,
            "nsec": info.st_mtime_ns % 10**9, "csec": info.st_ctime_ns // 10**9, "cnsec": info.st_ctime_ns % 10**9}


def fnv(text):
    value = 2166136261
    for byte in text.encode():
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return "%08x" % value


def cache_line(file_path, fake_id, checksum=True, **override):
    fields = {**stat_fields(file_path), **override}
    shown = override.get("path", str(file_path))
    line = "%d %d %d %d %d %d %s %s" % (fields["size_low"], fields["size_high"], fields["sec"], fields["nsec"],
                                        fields["csec"], fields["cnsec"], fake_id, shown)
    return "%s %s\n" % (fnv(line) if checksum is True else checksum, line)


FAKE = "ab" * 32


def test_the_cache_trusts_a_line_only_if_every_part_of_its_key_is_the_files(driver, tmp_path):
    """the key is the path, the size (both words), the modification time and the change time, seconds and
    nanoseconds: a line that is right in all of them is the file's; one wrong in any is not"""
    body = body_bytes()
    path = write(tmp_path / "a.map", disc(body), mtime=1_700_000_000)
    real = expected_id(body)
    kept = tmp_path / "ids.txt"
    head = "openh1-content-ids 2\n"
    right = cache_line(path, FAKE)
    kept.write_text(head + right)
    tool = driver()
    tool.tell("cache %s" % kept)
    assert tool.id(path) == (FAKE, 0), "a line that is the file's is its id"
    assert tool.cached(path) == FAKE
    wrong = {"size_low": stat_fields(path)["size_low"] + 1, "size_high": 1, "sec": stat_fields(path)["sec"] + 1,
             "nsec": stat_fields(path)["nsec"] + 1, "csec": stat_fields(path)["csec"] + 1,
             "cnsec": stat_fields(path)["cnsec"] + 1, "path": str(tmp_path / "b.map")}
    for field, value in wrong.items():
        kept.write_text(head + cache_line(path, FAKE, **{field: value}))
        other = driver()
        other.tell("cache %s" % kept)
        assert other.cached(path) == "none", field
        assert other.id(path) == (real, 1), field


def test_a_damaged_cache_line_is_not_trusted(driver, tmp_path):
    body = body_bytes()
    path = write(tmp_path / "a.map", disc(body), mtime=1_700_000_000)
    real = expected_id(body)
    kept = tmp_path / "ids.txt"
    head = "openh1-content-ids 2\n"
    good = cache_line(path, FAKE)
    damaged = {
        "wrong checksum": cache_line(path, FAKE, checksum="deadbeef"),
        "no checksum": good.split(" ", 1)[1],
        "a digit of the id changed": good.replace(FAKE[:4], "ac" + FAKE[2:4], 1),
        "a digit of the time changed": good.replace(" %d " % stat_fields(path)["sec"],
                                                    " %d " % (stat_fields(path)["sec"] + 1), 1),
        "an id that is not hexadecimal, its checksum right": cache_line(path, "zz" * 32),
        "an id that is short, its checksum right": cache_line(path, "ab" * 31),
        "no path, its checksum right": cache_line(path, FAKE, path=""),
        "cut": good[:-12],
    }
    for name, line in damaged.items():
        kept.write_text(head + line)
        tool = driver()
        tool.tell("cache %s" % kept)
        assert tool.cached(path) == "none", name
        assert tool.id(path) == (real, 1), name
    # a different version of the cache is not read
    kept.write_text("openh1-content-ids 1\n" + good)
    tool = driver()
    tool.tell("cache %s" % kept)
    assert tool.id(path) == (real, 1)


def test_a_line_without_a_path_is_no_entry(driver, tmp_path):
    """the cache is written again with the entries it holds: one of no path is not one"""
    body = body_bytes()
    path = write(tmp_path / "a.map", disc(body), mtime=1_700_000_000)
    kept = tmp_path / "ids.txt"
    kept.write_text("openh1-content-ids 2\n" + cache_line(path, FAKE, path=""))
    tool = driver()
    tool.tell("cache %s" % kept)
    assert tool.id(path) == (expected_id(body), 1)
    assert len(kept.read_text().splitlines()) == 2


def test_a_changed_time_or_size_reads_again(driver, tmp_path):
    body = body_bytes()
    path = tmp_path / "a.map"
    tool = driver()
    first, reads = tool.id(write(path, disc(body), mtime=1_700_000_000))
    assert (first, reads) == (expected_id(body), 1)
    assert tool.id(str(path)) == (first, 1)
    assert tool.id(str(path)) == (first, 1)
    changed = bytearray(body)
    changed[100] ^= 1
    second, reads = tool.id(write(path, disc(bytes(changed)), mtime=1_700_000_001))
    assert (second, reads) == (expected_id(bytes(changed)), 2) and second != first
    assert tool.id(str(path)) == (second, 2)
    # a size it has not had, at the time it had
    third, reads = tool.id(write(path, disc(bytes(changed) + b"tail"), mtime=1_700_000_001))
    assert (third, reads) == (expected_id(bytes(changed) + b"tail"), 3)
    # the same body packed another way is another size: read again, the same id
    repacked = disc(bytes(changed) + b"tail", 1)
    assert len(repacked) != len(disc(bytes(changed) + b"tail"))
    assert tool.id(write(path, repacked, mtime=1_700_000_001)) == (third, 4)


def test_a_replaced_file_of_the_same_size_and_time_reads_again(driver, tmp_path):
    """the change time (which a file system sets when a file is written, whatever time it is given back) and the
    nanoseconds of the modification time are in the key"""
    body = bytearray(inflated(body_bytes()))
    path = tmp_path / "a.map"
    tool = driver()
    write(path, bytes(body))
    old = os.stat(path).st_mtime_ns
    first = tool.id(str(path))
    body[5000] ^= 1
    write(path, bytes(body))
    os.utime(path, ns=(old, old))
    assert os.stat(path).st_mtime_ns == old and os.stat(path).st_size == len(body)
    second = tool.id(str(path))
    assert second[0] != first[0] and second[1] == 2
    # the same size and the same whole seconds, the nanoseconds another
    body[5000] ^= 1
    write(path, bytes(body))
    os.utime(path, ns=(old + 1, old + 1))
    assert tool.id(str(path))[0] == first[0]


def test_an_entry_of_a_file_as_it_was_is_dropped(driver, tmp_path):
    body = body_bytes()
    path = tmp_path / "a.map"
    kept = tmp_path / "ids.txt"
    tool = driver()
    tool.tell("cache %s" % kept)
    write(path, disc(body), mtime=1_700_000_000)
    tool.id(str(path))
    write(path, disc(body + b"x"), mtime=1_700_000_001)
    tool.id(str(path))
    lines = [line for line in kept.read_text().splitlines()[1:] if str(path) in line]
    assert len(lines) == 1


def test_cache_file_keeps_ids_between_runs(driver, tmp_path):
    body = body_bytes()
    path = write(tmp_path / "a.map", disc(body), mtime=1_700_000_000)
    kept = tmp_path / "ids.txt"
    first = driver()
    first.tell("cache %s" % kept)
    expected = expected_id(body)
    assert first.id(path) == (expected, 1)
    assert kept.read_text().startswith("openh1-content-ids 2\n")
    # another run: the id from the file, no read
    second = driver()
    second.tell("cache %s" % kept)
    assert second.cached(path) == expected
    assert second.id(path) == (expected, 0)
    # the file changed: read again, and the file follows
    changed = bytearray(body)
    changed[7] ^= 1
    path = write(path, disc(bytes(changed)), mtime=1_700_000_005)
    new = expected_id(bytes(changed))
    assert second.cached(path) == "none"
    assert second.id(path) == (new, 1)
    third = driver()
    third.tell("cache %s" % kept)
    assert third.id(path) == (new, 0)
    # a file that is not the cache's is left alone: read, not trusted
    kept.write_text("not a cache\n%s\n" % ("0" * 100))
    fourth = driver()
    fourth.tell("cache %s" % kept)
    assert fourth.id(path) == (new, 1)
    # a cache file that cannot be written is left alone
    fifth = driver()
    fifth.tell("cache %s" % (tmp_path / "missing" / "ids.txt"))
    assert fifth.id(path) == (new, 1)


def test_the_cache_is_written_by_replacing_it(driver, tmp_path):
    """a write is a new file put in the old one's place: where a new file cannot be made the old one is as it was
    (a cache written in place would be cut or changed under a game reading it)"""
    if os.geteuid() == 0:
        pytest.skip("a folder cannot be made unwritable for root")
    body = body_bytes()
    path = write(tmp_path / "a.map", disc(body), mtime=1_700_000_000)
    folder = tmp_path / "locked"
    folder.mkdir()
    kept = folder / "ids.txt"
    kept.write_text("openh1-content-ids 2\n")
    folder.chmod(0o500)
    try:
        tool = driver()
        tool.tell("cache %s" % kept)
        assert tool.id(path) == (expected_id(body), 1)
        assert kept.read_text() == "openh1-content-ids 2\n"
    finally:
        folder.chmod(0o700)


def test_writers_do_not_share_a_temporary_file(driver, tmp_path):
    kept = tmp_path / "ids.txt"
    # a file another process left, mid-write
    (tmp_path / "ids.txt.99999.new").write_text("half a line")
    paths = [write(tmp_path / ("m%d.map" % n), disc(body_bytes(n)), mtime=1_700_000_000 + n) for n in range(4)]
    tools = [driver() for _ in paths]
    for tool in tools:
        tool.tell("cache %s" % kept)
    for tool, path in zip(tools, paths):
        tool.id(path)
    assert (tmp_path / "ids.txt.99999.new").read_text() == "half a line"
    leftovers = [name.name for name in tmp_path.iterdir() if name.name.endswith(".new") and name.name != "ids.txt.99999.new"]
    assert leftovers == []
    lines = kept.read_text().splitlines()
    assert lines[0] == "openh1-content-ids 2"
    for line in lines[1:]:
        checksum, rest = line.split(" ", 1)
        assert checksum == fnv(rest)


def test_a_map_is_looked_for_where_it_is_the_stock_map(driver):
    tool = driver()
    assert tool.ask("mappath /data/maps/ a10 0") == "/data/maps/a10.map"
    # a Custom Edition map with a stock map's name is not the stock map
    assert tool.ask("mappath /data/maps/ bloodgulch 1") == "none"
    for name in ("a/b", "c:a10"):
        assert tool.ask("mappath /data/maps/ %s 0" % name) == "none"
    assert tool.ask("mappath /data/maps/ ../a10 0") == "none"
    assert tool.ask("mappath /data/maps/ a\\b 0") == "none"


def test_cached_reads_nothing(driver, tmp_path):
    path = write(tmp_path / "a.map", disc(body_bytes()), mtime=1_700_000_000)
    tool = driver()
    assert tool.cached(path) == "none"
    assert tool.cached(str(tmp_path / "missing.map")) == "none"
    assert tool.id(path)[1] == 1
    assert tool.cached(path) == expected_id(body_bytes())
    assert tool.cached(path) == expected_id(body_bytes()) and tool.id(path)[1] == 1


def test_text(driver):
    tool = driver()
    digest = hashlib.sha256(b"x").hexdigest()
    assert tool.ask("parse " + digest) == digest
    assert tool.ask("parse " + digest.upper()) == digest
    assert tool.ask("parse " + digest + " more") == digest
    assert tool.ask("parse " + digest + "0") == "none"
    assert tool.ask("parse " + digest[:-1]) == "none"
    assert tool.ask("parse " + digest[:-1] + "g") == "none"


def real_map():
    named = os.environ.get("MAP_CONTENT_ID_MAP")
    if named:
        return Path(named)
    found = sorted((ROOT / "assets/maps").glob("*.map"))
    return found[0] if found else None


def test_a_real_map(driver):
    path = real_map()
    if path is None or not path.is_file():
        pytest.skip("no map at hand (MAP_CONTENT_ID_MAP, or assets/maps)")
    data = path.read_bytes()
    length = struct.unpack_from("<I", data, 8)[0]
    body = zlib.decompress(data[0x800:]) if len(data) < length else data[0x800:length]
    assert driver().id(str(path))[0] == expected_id(body, data[:0x800])
