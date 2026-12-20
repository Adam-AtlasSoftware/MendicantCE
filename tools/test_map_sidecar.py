"""Map sidecars (port/linux/src/map_sidecar.c, docs/mods.md) on synthetic files, with the game's own C: a good one is
opened and its sections inflate to their bytes, and each fault is refused: a malformed header or directory (an offset
or size past the file, one whose sum with the other would wrap past 2^64, sections out of order or sharing bytes, a
flag bit the format does not give, a codec nothing reads, a known type with a collision version), a required section
of a type this build does not know, sections over the limits, a section whose SHA-256 is not its directory's, one of
another size, with bytes after its stream, or a zlib bomb, stopped where it passes its size. A section of an unknown
optional type is skipped. The binding of a section to a BSP by its fingerprint, and what the game does with a
sidecar, are tools/test_map_sidecar_game.py's."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import threading
import time
import zlib
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "port/linux/src"
ZLIB = ROOT / "port/third_party/zlib"

REQUIRED, STORED, ZLIB_CODEC = 0x0001, 0x0000, 0x1000
RESULT_NAMES = {0: "ok", 1: "read", 2: "signature", 3: "format", 4: "header", 5: "directory", 6: "required",
                7: "memory", 8: "size", 9: "hash", 10: "limit", 11: "not a file", 12: "cancelled"}
HEADER_SIZE, ENTRY_SIZE = 16, 76
GB, MB = 1 << 30, 1 << 20
PIECE = 256 * 1024

DRIVER = r'''
#include "map_sidecar.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../game/mcc_sha256.h"

/* a file source that counts the bytes read from it, and sets the cancel flag
once it has read cancel_after bytes (0: never) */
static unsigned long long bytes_read, cancel_after;
static int cancel;

static int counting_read(void *context, uint64_t offset, void *buffer, size_t size)
{
	FILE *file = (FILE *)context;

	if (fseek(file, (long)offset, SEEK_SET) != 0 || fread(buffer, 1, size, file) != size)
		return 0;
	bytes_read += size;
	if (cancel_after && bytes_read >= cancel_after)
		cancel = 1;
	return 1;
}

static int opened(const char *path, FILE **file, struct map_sidecar *sidecar, enum map_sidecar_result *result)
{
	struct map_sidecar_source source;

	*file = fopen(path, "rb");
	if (!*file || !map_sidecar_source_file(&source, *file))
	{
		if (*file)
			fclose(*file);
		return 0;
	}
	source.read = counting_read;
	*result = map_sidecar_open(sidecar, &source);
	return 1;
}

int main(void)
{
	char line[2048];

	setvbuf(stdout, NULL, _IOLBF, 0);
	while (fgets(line, sizeof(line), stdin))
	{
		char *argument = line + strcspn(line, " \n");
		struct map_sidecar sidecar;
		enum map_sidecar_result result;
		FILE *file;

		line[strcspn(line, "\n")] = 0;
		if (*argument)
			*argument++ = 0;
		if (!strcmp(line, "open") || !strcmp(line, "verify"))
		{
			uint32_t index, bad = 0;

			if (!opened(argument, &file, &sidecar, &result))
			{
				printf("open-failed\n");
				continue;
			}
			/* (verify: each section of a known type hashed as it inflates) */
			for (index = 0; result == MAP_SIDECAR_OK && !strcmp(line, "verify") && index < sidecar.section_count; index++)
			{
				if (!map_sidecar_type_known(sidecar.entries[index].type))
					continue;
				result = map_sidecar_inflate(&sidecar, index, NULL, 1, NULL);
				bad = index;
			}
			if (result == MAP_SIDECAR_OK || sidecar.entries)
				map_sidecar_close(&sidecar);
			fclose(file);
			printf("%d %lu\n", (int)result, (unsigned long)(result == MAP_SIDECAR_OK ? 0 : bad));
		}
		else if (!strcmp(line, "inflate"))
		{
			/* inflate <path> <index> <hash>: into a buffer of its size, then the
			buffer's SHA-256 and the bytes read from the file */
			char path[1024];
			unsigned long index;
			int hash;
			unsigned char *buffer = NULL, digest[32];
			struct mcc_sha256 context;
			int byte;

			if (sscanf(argument, "%1023s %lu %d", path, &index, &hash) != 3 || !opened(path, &file, &sidecar, &result))
			{
				printf("bad-arguments\n");
				continue;
			}
			if (result == MAP_SIDECAR_OK && index < sidecar.section_count)
			{
				/* (one byte more, marked: nothing is written past usize) */
				buffer = (unsigned char *)malloc((size_t)sidecar.entries[index].usize + 1);
				buffer[sidecar.entries[index].usize] = 0xA5;
				bytes_read = 0;
				result = map_sidecar_inflate(&sidecar, (uint32_t)index, buffer, hash, NULL);
				mcc_sha256_begin(&context);
				mcc_sha256_add(&context, buffer, (int)sidecar.entries[index].usize);
				mcc_sha256_end(&context, digest);
				printf("%d %llu %d ", (int)result, bytes_read, buffer[sidecar.entries[index].usize] == 0xA5);
				for (byte = 0; byte < 32; byte++)
					printf("%02x", digest[byte]);
				printf("\n");
				free(buffer);
				map_sidecar_close(&sidecar);
			}
			else
				printf("%d 0 1 -\n", (int)result);
			fclose(file);
		}
		else if (!strcmp(line, "hashread"))
		{
			/* hashread <path> <index>: hashed with no buffer, and the bytes read */
			char path[1024];
			unsigned long index;

			if (sscanf(argument, "%1023s %lu", path, &index) != 2 || !opened(path, &file, &sidecar, &result))
			{
				printf("bad-arguments\n");
				continue;
			}
			bytes_read = 0;
			if (result == MAP_SIDECAR_OK)
			{
				result = map_sidecar_inflate(&sidecar, (uint32_t)index, NULL, 1, NULL);
				map_sidecar_close(&sidecar);
			}
			fclose(file);
			printf("%d %llu\n", (int)result, bytes_read);
		}
		else if (!strcmp(line, "cancel"))
		{
			/* cancel <path> <index> <after>: inflated into a buffer, the cancel
			flag set once <after> bytes are read; the result and the bytes read */
			char path[1024];
			unsigned long index;
			unsigned long long after;
			unsigned char *buffer;

			if (sscanf(argument, "%1023s %lu %llu", path, &index, &after) != 3 || !opened(path, &file, &sidecar, &result) ||
				result != MAP_SIDECAR_OK || index >= sidecar.section_count)
			{
				printf("bad-arguments\n");
				continue;
			}
			buffer = (unsigned char *)malloc((size_t)sidecar.entries[index].usize + 1);
			bytes_read = 0;
			cancel = 0;
			cancel_after = after;
			result = map_sidecar_inflate(&sidecar, (uint32_t)index, buffer, 1, &cancel);
			cancel_after = 0;
			printf("%d %llu\n", (int)result, bytes_read);
			free(buffer);
			map_sidecar_close(&sidecar);
			fclose(file);
		}
		else if (!strcmp(line, "openfile"))
		{
			/* openfile <path>: map_sidecar_open_file, as the game opens one */
			file = (FILE *)&sidecar;
			result = map_sidecar_open_file(&sidecar, argument, &file);
			printf("%d %d\n", (int)result, result == MAP_SIDECAR_OK ? file != NULL : file == NULL);
			if (result == MAP_SIDECAR_OK)
				map_sidecar_close_file(&sidecar, file);
		}
		else if (!strcmp(line, "find"))
		{
			char path[1024], type[8];
			unsigned long bsp;
			uint64_t fingerprint = 0;
			long found;

			if (sscanf(argument, "%1023s %4s %lu", path, type, &bsp) != 3 || !opened(path, &file, &sidecar, &result) ||
				result != MAP_SIDECAR_OK)
			{
				printf("bad-arguments\n");
				continue;
			}
			found = map_sidecar_find(&sidecar, MAP_SIDECAR_FOURCC(type[0], type[1], type[2], type[3]), (uint16_t)bsp,
				&fingerprint);
			printf("%ld %016llx\n", found, (unsigned long long)fingerprint);
			map_sidecar_close(&sidecar);
			fclose(file);
		}
		else if (!strcmp(line, "name"))
		{
			char leaf[256], map[64];

			if (sscanf(argument, "%255s %63s", leaf, map) != 2)
			{
				printf("bad-arguments\n");
				continue;
			}
			printf("%d\n", map_sidecar_name_is(leaf, map));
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
    work = tmp_path_factory.mktemp("map-sidecar")
    (work / "driver.c").write_text(DRIVER)
    windows = sys.platform == "win32"
    flags = ["--target=i686-pc-windows-msvc", "-fuse-ld=lld", "-D_CRT_SECURE_NO_WARNINGS"] if windows else ["-D_GNU_SOURCE"]
    exe = work / ("driver.exe" if windows else "driver")
    sources = [work / "driver.c", SRC / "map_sidecar.c", ROOT / "port/linux/game/mcc_sha256.c", *sorted(ZLIB.glob("*.c"))]
    result = subprocess.run([compiler, *flags, "-std=gnu89", "-Wall", "-Werror", "-DZ_PREFIX", "-I", str(SRC),
                             "-I", str(ZLIB), *map(str, sources), "-o", str(exe)], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    yield exe
    shutil.rmtree(work)


class Driver:
    def __init__(self, exe):
        self.process = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def ask(self, line):
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()
        return self.process.stdout.readline().rstrip("\n")

    def open(self, path):
        """the header and directory alone (map_sidecar_open)"""
        return RESULT_NAMES[int(self.ask("open %s" % path).split()[0])]

    def verify(self, path):
        """opened, and each known section hashed as it inflates: (result, the section that failed)"""
        code, index = self.ask("verify %s" % path).split()
        return RESULT_NAMES[int(code)], int(index)

    def inflate(self, path, index, hash=True):
        """into a buffer of its size: (result, bytes read from the file, nothing written past it, buffer's SHA-256)"""
        code, read, untouched, digest = self.ask("inflate %s %d %d" % (path, index, int(hash))).split()
        return RESULT_NAMES[int(code)], int(read), untouched == "1", digest

    def hash_read(self, path, index):
        code, read = self.ask("hashread %s %d" % (path, index)).split()
        return RESULT_NAMES[int(code)], int(read)

    def cancel(self, path, index, after):
        """inflated with the cancel flag set once `after` bytes are read: (result, bytes read)"""
        code, read = self.ask("cancel %s %d %d" % (path, index, after)).split()
        return RESULT_NAMES[int(code)], int(read)

    def open_file(self, path):
        """map_sidecar_open_file, as the game opens a sidecar (its file kept only if it is opened)"""
        code, kept = self.ask("openfile %s" % path).split()
        assert kept == "1"
        return RESULT_NAMES[int(code)]

    def find(self, path, kind, bsp):
        index, fingerprint = self.ask("find %s %s %d" % (path, kind, bsp)).split()
        return int(index), int(fingerprint, 16)

    def name(self, leaf, map_name):
        return int(self.ask("name %s %s" % (leaf, map_name)))

    def close(self):
        self.process.stdin.write("quit\n")
        self.process.stdin.flush()
        self.process.wait(timeout=10)


@pytest.fixture
def driver(driver_exe):
    tool = Driver(driver_exe)
    yield tool
    tool.close()


FINGERPRINT = 0x0123456789ABCDEF


class Section:
    """a section: its bytes, and how the directory gives them (`packed` and `usize` say other than the bytes do)"""

    def __init__(self, kind, bsp, data, flags=REQUIRED, collv=0, codec=STORED, level=6, sha=None, packed=None,
                 usize=None, fingerprint=FINGERPRINT):
        self.kind, self.bsp, self.data, self.flags, self.collv = kind, bsp, data, flags, collv
        self.codec, self.level, self.sha, self.packed, self.usize = codec, level, sha, packed, usize
        self.fingerprint = fingerprint

    def key(self):
        return (int.from_bytes(self.kind, "little"), self.bsp, self.collv)


def sidecar_bytes(sections, format=2, flags=0, sort=True, count=None):
    """a sidecar file: the header, the directory (sorted by type as a little-endian u32, BSP and collision version
    as the format says) and the sections one after the other"""
    if sort:
        sections = sorted(sections, key=Section.key)
    offset = HEADER_SIZE + ENTRY_SIZE * len(sections)
    directory, body = b"", b""
    for section in sections:
        packed = zlib.compress(section.data, section.level) if section.codec == ZLIB_CODEC else section.data
        packed = packed if section.packed is None else section.packed
        usize = len(section.data) if section.usize is None else section.usize
        sha = section.sha or hashlib.sha256(section.data).digest()
        directory += struct.pack("<4sHHIQQQQ32s", section.kind, section.bsp, section.flags | section.codec,
                                 section.collv, offset + len(body), len(packed), usize, section.fingerprint, sha)
        body += packed
    return struct.pack("<4sIII", b"PRSX", format, len(sections) if count is None else count, flags) + directory + body


def sections(*extra):
    return [Section(b"GEOM", 0, b"geometry zero " * 1000, codec=ZLIB_CODEC),
            Section(b"GEOM", 1, b"geometry one " * 3000, codec=ZLIB_CODEC),
            Section(b"LMUV", 0, b"lightmap coordinates", codec=STORED),
            Section(b"LMUV", 1, b"more coordinates", codec=ZLIB_CODEC), *extra]


def ordered(items):
    return sorted(items, key=Section.key)


def entry(index):
    """the offset of directory entry index"""
    return HEADER_SIZE + ENTRY_SIZE * index


def write(path, data):
    Path(path).write_bytes(data)
    return str(path)


def refused_by_open(driver, tmp_path, data, expected):
    path = write(tmp_path / "s.prsx", data)
    assert driver.open(path) == expected
    assert driver.verify(path)[0] == expected


def test_a_sidecar_opens_and_inflates_to_its_bytes(driver, tmp_path):
    path = write(tmp_path / "a10.prsx", sidecar_bytes(sections()))
    assert driver.open(path) == "ok"
    assert driver.verify(path) == ("ok", 0)
    for index, section in enumerate(ordered(sections())):
        for hash in (True, False):
            result, _, untouched, digest = driver.inflate(path, index, hash)
            assert (result, untouched, digest) == ("ok", True, hashlib.sha256(section.data).hexdigest()), index


def test_sections_are_found_by_type_and_bsp_with_their_fingerprint(driver, tmp_path):
    items = sections(Section(b"GEOM", 7, b"seven", fingerprint=0xFEEDFACECAFEBEEF))
    path = write(tmp_path / "a10.prsx", sidecar_bytes(items))
    kinds = [(section.kind, section.bsp) for section in ordered(items)]
    assert driver.find(path, "GEOM", 7) == (kinds.index((b"GEOM", 7)), 0xFEEDFACECAFEBEEF)
    assert driver.find(path, "LMUV", 1) == (kinds.index((b"LMUV", 1)), FINGERPRINT)
    assert driver.find(path, "LMUV", 7)[0] == -1
    assert driver.find(path, "RHGT", 0)[0] == -1
    # (a section of another collision version is not the BSP's: a type this build does not know may have one)
    other = sections(Section(b"ZZZZ", 1, b"of collision version 3", flags=0, collv=3))
    path = write(tmp_path / "c.prsx", sidecar_bytes(other))
    assert driver.open(path) == "ok"
    assert driver.find(path, "ZZZZ", 1)[0] == -1


def test_a_bad_section_hash_is_refused(driver, tmp_path):
    good = sidecar_bytes(sections())
    lmuv = [section.kind + bytes([section.bsp]) for section in ordered(sections())].index(b"LMUV\0")
    tampered = bytearray(good)
    start = struct.unpack_from("<Q", good, entry(lmuv) + 12)[0]
    tampered[start + 3] ^= 1
    path = write(tmp_path / "t.prsx", bytes(tampered))
    assert driver.open(path) == "ok"
    assert driver.verify(path) == ("hash", lmuv)
    assert driver.inflate(path, lmuv, True)[0] == "hash"
    # (used without hashing, as a section hashed before is: its bytes as they are)
    assert driver.inflate(path, lmuv, False)[0] == "ok"
    # a directory's hash changed
    wrong = sidecar_bytes(sections(Section(b"GEOM", 3, b"scenery", sha=bytes(32))))
    assert driver.verify(write(tmp_path / "w.prsx", wrong))[0] == "hash"
    # a deflated section whose directory's hash is another's
    liar = sidecar_bytes([Section(b"GEOM", 0, b"x" * 5000, codec=ZLIB_CODEC, sha=hashlib.sha256(b"y" * 5000).digest())])
    assert driver.verify(write(tmp_path / "z.prsx", liar)) == ("hash", 0)
    # (a byte of its stream changed: zlib's own check finds it, before the hash)
    changed = bytearray(sidecar_bytes([Section(b"GEOM", 0, b"x" * 5000, codec=ZLIB_CODEC, level=0)]))
    changed[-300] ^= 0x55
    assert driver.verify(write(tmp_path / "c.prsx", bytes(changed))) == ("size", 0)


def test_a_stored_section_is_hashed_in_every_piece(driver, tmp_path):
    """a stored section over one piece (256 KB) is accepted, and one byte of it changed past the first piece is
    refused: every piece is hashed, not the first alone"""
    data = bytes(range(256)) * (600 * 1024 // 256)
    good = sidecar_bytes([Section(b"GEOM", 0, data, codec=STORED)])
    path = write(tmp_path / "s.prsx", good)
    assert driver.verify(path) == ("ok", 0)
    assert driver.inflate(path, 0, True)[:3] == ("ok", len(data), True)
    for at in (PIECE + 5, 2 * PIECE + 77, len(data) - 1):
        tampered = bytearray(good)
        tampered[len(good) - len(data) + at] ^= 0x20
        changed = write(tmp_path / ("t%d.prsx" % at), bytes(tampered))
        assert driver.verify(changed) == ("hash", 0), at
        assert driver.inflate(changed, 0, True)[0] == "hash", at


def test_a_read_stops_within_a_piece_once_cancelled(driver, tmp_path):
    """the cancel flag, set by another thread as a decode is let go of, stops an inflate at the next piece (stored
    or zlib), so the game's thread never waits for a whole section"""
    stored = bytes(range(256)) * (1200 * 1024 // 256)
    deflated = os.urandom(1600 * 1024)
    path = write(tmp_path / "c.prsx", sidecar_bytes([Section(b"GEOM", 0, deflated, codec=ZLIB_CODEC, level=1),
                                                     Section(b"LMUV", 0, stored, codec=STORED)]))
    # (never set: the whole section, as without one)
    assert driver.cancel(path, 1, 0) == ("ok", len(stored))
    assert driver.cancel(path, 0, 0)[0] == "ok"
    assert driver.cancel(path, 1, 1) == ("cancelled", PIECE)
    assert driver.cancel(path, 1, 2 * PIECE) == ("cancelled", 2 * PIECE)
    assert driver.cancel(path, 0, 1) == ("cancelled", PIECE)
    assert driver.cancel(path, 0, 3 * PIECE) == ("cancelled", 3 * PIECE)


def test_a_pipe_or_folder_in_a_sidecars_place_is_not_waited_on(driver, tmp_path):
    """opened as the game opens it: a FIFO with no writer (put in a sidecar's place since the mods were listed) is
    refused at once, never waited on, as is a folder; a file opens"""
    assert driver.open_file(write(tmp_path / "a10.prsx", sidecar_bytes(sections()))) == "ok"
    assert driver.open_file(str(tmp_path / "missing.prsx")) == "read"
    (tmp_path / "folder.prsx").mkdir()
    assert driver.open_file(str(tmp_path / "folder.prsx")) == "not a file"
    if hasattr(os, "mkfifo"):
        os.mkfifo(tmp_path / "pipe.prsx")
        # (a writer opens the FIFO after 5 seconds, so that an open that waits for one ends: it must not have waited)
        def writer():
            time.sleep(5)
            with open(tmp_path / "pipe.prsx", "wb"):
                pass
        threading.Thread(target=writer, daemon=True).start()
        start = time.monotonic()
        assert driver.open_file(str(tmp_path / "pipe.prsx")) == "not a file"
        assert time.monotonic() - start < 4, "the open waited for a writer"


def test_a_deflated_section_of_the_wrong_size_is_refused(driver, tmp_path):
    data = b"geometry " * 700
    good = sidecar_bytes([Section(b"GEOM", 0, data, codec=ZLIB_CODEC)])
    for name, usize in (("longer", len(data) + 1), ("shorter", len(data) - 1)):
        bad = bytearray(good)
        struct.pack_into("<Q", bad, entry(0) + 28, usize)
        path = write(tmp_path / (name + ".prsx"), bytes(bad))
        assert driver.verify(path) == ("size", 0), name
        result, _, untouched, _ = driver.inflate(path, 0, False)
        assert (result, untouched) == ("size", True), name
    # a stream cut short
    cut = bytearray(good[:-10])
    struct.pack_into("<Q", cut, entry(0) + 20, struct.unpack_from("<Q", cut, entry(0) + 20)[0] - 10)
    assert driver.verify(write(tmp_path / "cut.prsx", bytes(cut)))[0] == "size"
    # an empty deflated section is no stream at all
    empty = sidecar_bytes([Section(b"GEOM", 0, b"", codec=ZLIB_CODEC, packed=b"")])
    assert driver.verify(write(tmp_path / "empty.prsx", empty))[0] == "size"


def stream_of_length(length):
    """a zlib stream of exactly `length` bytes (stored blocks of random bytes) and what it inflates to"""
    data = os.urandom(length)
    for size in range(length - 64, length):
        packed = zlib.compress(data[:size], 0)
        if len(packed) == length:
            return packed, data[:size]
    raise AssertionError("no stream of %d bytes" % length)


def test_bytes_after_a_stream_are_refused(driver, tmp_path):
    """the stream must end at the end of the section's bytes: bytes after it in the piece read with its end, or in a
    piece after it (the stream ending at a piece's end), refuse the section"""
    data = b"geometry " * 700
    for junk in (b"j", b"junk" * 10):
        padded = bytearray(sidecar_bytes([Section(b"GEOM", 0, data, codec=ZLIB_CODEC)]) + junk)
        struct.pack_into("<Q", padded, entry(0) + 20, struct.unpack_from("<Q", padded, entry(0) + 20)[0] + len(junk))
        assert driver.verify(write(tmp_path / "junk.prsx", bytes(padded)))[0] == "size", junk
    # a stream of exactly one piece, then a piece of junk
    packed, plain = stream_of_length(PIECE)
    exact = sidecar_bytes([Section(b"GEOM", 0, plain, codec=ZLIB_CODEC, packed=packed)])
    assert driver.verify(write(tmp_path / "exact.prsx", exact)) == ("ok", 0)
    after = sidecar_bytes([Section(b"GEOM", 0, plain, codec=ZLIB_CODEC, packed=packed + b"x" * 100)])
    assert driver.verify(write(tmp_path / "after.prsx", after))[0] == "size"


def test_a_zlib_bomb_stops_at_its_size(driver, tmp_path):
    """a deflated section that inflates past the size its directory gives is stopped where it passes it: the file is
    read no further, and nothing is written past the caller's buffer"""
    compressor = zlib.compressobj(9)
    bomb = b"".join(compressor.compress(bytes(MB)) for _ in range(1024)) + compressor.flush()
    assert len(bomb) > 3 * PIECE
    usize = 1000
    path = write(tmp_path / "bomb.prsx", sidecar_bytes([Section(b"GEOM", 0, bytes(usize), codec=ZLIB_CODEC, packed=bomb)]))
    assert driver.open(path) == "ok"
    result, read = driver.hash_read(path, 0)
    assert result == "size" and read <= PIECE
    result, read, untouched, _ = driver.inflate(path, 0, False)
    assert (result, untouched) == ("size", True) and read <= PIECE
    # (the same stream read whole where its size says so: the bytes counted are the stream's)
    whole = write(tmp_path / "whole.prsx", sidecar_bytes([Section(b"GEOM", 0, bytes(usize), codec=ZLIB_CODEC,
                                                                  packed=zlib.compress(bytes(usize)))]))
    assert driver.hash_read(whole, 0) == ("ok", len(zlib.compress(bytes(usize))))


def test_an_unknown_required_section_is_refused(driver, tmp_path):
    unknown = Section(b"ZZZZ", 0, b"future geometry", flags=REQUIRED)
    refused_by_open(driver, tmp_path, sidecar_bytes(sections(unknown)), "required")
    # the types this build no longer has a reader for are unknown too
    refused_by_open(driver, tmp_path, sidecar_bytes(sections(Section(b"SCEN", 0, b"scenery", flags=REQUIRED))),
                    "required")


def test_unknown_optional_sections_are_skipped(driver, tmp_path):
    """an optional section of a type this build does not know is not read: not hashed (its SHA-256 may be anything)
    and not counted against the limits (its size may be the most a section is)"""
    wrong = Section(b"ZZZZ", 0, b"a later extra", flags=0, sha=bytes(32))
    path = write(tmp_path / "o.prsx", sidecar_bytes(sections(wrong)))
    assert driver.verify(path) == ("ok", 0)
    large = Section(b"ZZZZ", 1, b"", flags=0, codec=ZLIB_CODEC, packed=b"\0" * 100, usize=GB)
    path = write(tmp_path / "l.prsx", sidecar_bytes(sections(large)))
    assert driver.verify(path) == ("ok", 0)
    # (an unknown type may have a collision version)
    collision = Section(b"COLL", 0, b"collision", flags=0, collv=1)
    assert driver.verify(write(tmp_path / "c.prsx", sidecar_bytes(sections(collision)))) == ("ok", 0)
    # (the same section of a known type is counted: over the limit for a file this size)
    known = Section(b"GEOM", 9, b"", flags=0, codec=ZLIB_CODEC, packed=b"\0" * 100, usize=GB)
    assert driver.open(write(tmp_path / "k.prsx", sidecar_bytes(sections(known)))) == "limit"


def test_a_malformed_file_is_refused(driver, tmp_path):
    good = sidecar_bytes(sections())
    items = ordered(sections())
    refused_by_open(driver, tmp_path, b"", "signature")
    refused_by_open(driver, tmp_path, good[:10], "signature")
    refused_by_open(driver, tmp_path, b"NOPE" + good[4:], "signature")
    for format in (0, 1, 3):
        refused_by_open(driver, tmp_path, sidecar_bytes(sections(), format=format), "format")
    refused_by_open(driver, tmp_path, sidecar_bytes(sections(), flags=1), "header")
    refused_by_open(driver, tmp_path, sidecar_bytes(sections(), flags=0x80000000), "header")
    # no sections, and more than 4096
    refused_by_open(driver, tmp_path, sidecar_bytes([]), "header")
    refused_by_open(driver, tmp_path, sidecar_bytes(sections(), count=4097), "header")
    # more entries than the file holds
    refused_by_open(driver, tmp_path, sidecar_bytes(sections(), count=4096), "directory")
    # a section past the end of the file
    refused_by_open(driver, tmp_path, good[:-40], "directory")
    # unsorted, and a key twice; the collision version is in the key
    refused_by_open(driver, tmp_path, sidecar_bytes(list(reversed(items)), sort=False), "directory")
    twice = ordered(sections(Section(b"GEOM", 1, b"again")))
    refused_by_open(driver, tmp_path, sidecar_bytes(twice, sort=False), "directory")
    by_collv = [Section(b"ZZZZ", 0, b"a", flags=0, collv=2), Section(b"ZZZZ", 0, b"b", flags=0, collv=1)]
    refused_by_open(driver, tmp_path, sidecar_bytes(by_collv, sort=False), "directory")
    assert driver.open(write(tmp_path / "collv.prsx", sidecar_bytes(list(reversed(by_collv)), sort=False))) == "ok"
    # two sections that overlap: the second's offset moved into the first
    overlap = bytearray(good)
    struct.pack_into("<Q", overlap, entry(1) + 12, struct.unpack_from("<Q", good, entry(0) + 12)[0])
    refused_by_open(driver, tmp_path, bytes(overlap), "directory")
    # the first's last byte the second's first
    touch = bytearray(good)
    struct.pack_into("<Q", touch, entry(1) + 12, struct.unpack_from("<Q", good, entry(1) + 12)[0] - 1)
    refused_by_open(driver, tmp_path, bytes(touch), "directory")
    # a section inside the directory, or the header
    for offset in (0, HEADER_SIZE, entry(len(items)) - 1):
        inside = bytearray(good)
        struct.pack_into("<Q", inside, entry(0) + 12, offset)
        refused_by_open(driver, tmp_path, bytes(inside), "directory")
    # a stored section whose sizes differ, a section too large
    stored = bytearray(good)
    struct.pack_into("<Q", stored, entry([s.kind + bytes([s.bsp]) for s in items].index(b"LMUV\0")) + 28, 3)
    refused_by_open(driver, tmp_path, bytes(stored), "directory")
    huge = bytearray(good)
    struct.pack_into("<Q", huge, entry(0) + 28, GB + 1)
    refused_by_open(driver, tmp_path, bytes(huge), "directory")
    # a known type with a collision version
    refused_by_open(driver, tmp_path, sidecar_bytes([Section(b"GEOM", 0, b"g", collv=1)]), "directory")


def test_empty_sections_are_consistent(driver, tmp_path):
    """an empty stored section may sit anywhere after the directory: at the file's end, or at the offset of the
    section after it, whichever order the directory gives them in"""
    first = Section(b"GEOM", 0, b"")
    second = Section(b"GEOM", 1, b"data")
    at_end = sidecar_bytes([second, Section(b"LMUV", 0, b"")])
    assert driver.verify(write(tmp_path / "end.prsx", at_end)) == ("ok", 0)
    shared = sidecar_bytes([first, second])
    assert struct.unpack_from("<Q", shared, entry(0) + 12) == struct.unpack_from("<Q", shared, entry(1) + 12)
    assert driver.verify(write(tmp_path / "shared.prsx", shared)) == ("ok", 0)
    # the empty one after the full one in the directory, at the full one's offset
    swapped = bytearray(sidecar_bytes([Section(b"GEOM", 0, b"data"), Section(b"GEOM", 1, b"")]))
    struct.pack_into("<Q", swapped, entry(1) + 12, struct.unpack_from("<Q", swapped, entry(0) + 12)[0])
    assert driver.verify(write(tmp_path / "swapped.prsx", bytes(swapped))) == ("ok", 0)
    # two empty ones at one offset, and a full one there too
    two = bytearray(sidecar_bytes([Section(b"GEOM", 0, b""), Section(b"GEOM", 1, b""), Section(b"GEOM", 2, b"xy")]))
    assert driver.verify(write(tmp_path / "two.prsx", bytes(two))) == ("ok", 0)
    # an empty one inside the full one's bytes, at each of its offsets and in either order of the directory: it has
    # no byte to share, so it is accepted wherever it is (and two full ones that share one byte are not)
    for empty_key in (0, 1):
        for inside in range(1, 4):
            full = Section(b"GEOM", 1 - empty_key, b"data")
            data = bytearray(sidecar_bytes([full, Section(b"GEOM", empty_key, b"")]))
            full_offset = struct.unpack_from("<Q", data, entry(1 - empty_key) + 12)[0]
            struct.pack_into("<Q", data, entry(empty_key) + 12, full_offset + inside)
            assert driver.verify(write(tmp_path / "inside.prsx", bytes(data))) == ("ok", 0), (empty_key, inside)
    shared_byte = bytearray(sidecar_bytes([Section(b"GEOM", 0, b"data"), Section(b"GEOM", 1, b"more")]))
    struct.pack_into("<Q", shared_byte, entry(1) + 12, struct.unpack_from("<Q", shared_byte, entry(1) + 12)[0] - 1)
    refused_by_open(driver, tmp_path, bytes(shared_byte), "directory")


def test_a_flag_nothing_knows_is_refused(driver, tmp_path):
    """each bit of the flags that is not one the format gives refuses the file, the section's own codec kept (the
    first section is deflated and required); and a codec nothing reads"""
    good = sidecar_bytes(sections())
    flags = struct.unpack_from("<H", good, entry(0) + 6)[0]
    assert flags == ZLIB_CODEC | REQUIRED
    for bit in range(1, 12):
        unknown = bytearray(good)
        struct.pack_into("<H", unknown, entry(0) + 6, flags | 1 << bit)
        refused_by_open(driver, tmp_path, bytes(unknown), "directory")
    for codec in (0x2000, 0xF000):
        unknown = bytearray(good)
        struct.pack_into("<H", unknown, entry(0) + 6, (flags & 0x0FFF) | codec)
        refused_by_open(driver, tmp_path, bytes(unknown), "directory")
    # optional, not required: the format's too
    optional = bytearray(good)
    struct.pack_into("<H", optional, entry(0) + 6, ZLIB_CODEC)
    assert driver.verify(write(tmp_path / "optional.prsx", bytes(optional))) == ("ok", 0)


def test_an_offset_or_size_near_two_to_the_64_is_refused(driver, tmp_path):
    """an offset and a size whose sum would wrap past 2^64 to inside the file"""
    good = sidecar_bytes(sections())
    offset = struct.unpack_from("<Q", good, entry(0) + 12)[0]
    for name, field, value in (("offset", 12, (1 << 64) - 16), ("size", 20, (1 << 64) - offset + 10),
                               ("size to the end", 20, (1 << 64) - offset), ("both", 12, (1 << 64) - 1)):
        far = bytearray(good)
        struct.pack_into("<Q", far, entry(0) + field, value)
        refused_by_open(driver, tmp_path, bytes(far), "directory")


def lazy_sidecar(path, usizes, size):
    """a sidecar of GEOM sections (BSP 0, 1, ...) that say they inflate to `usizes`, each 1000 bytes of zlib in the
    file, the file made `size` bytes long with nothing written past its directory (sparse): read only by its header
    and directory"""
    offset = entry(len(usizes))
    directory = b""
    for bsp, usize in enumerate(usizes):
        directory += struct.pack("<4sHHIQQQQ32s", b"GEOM", bsp, REQUIRED | ZLIB_CODEC, 0, offset + 1000 * bsp, 1000,
                                 usize, FINGERPRINT, bytes(32))
    data = struct.pack("<4sIII", b"PRSX", 2, len(usizes), 0) + directory
    assert offset + 1000 * len(usizes) <= size
    with open(path, "wb") as file:
        file.write(data)
        file.truncate(size)
    return str(path)


def test_what_the_sections_inflate_to_is_limited(driver, tmp_path):
    """over 16 MB, no more than 64 times the file's size; and no more than 2 GB in all"""
    path = tmp_path / "lazy.prsx"
    assert driver.open(lazy_sidecar(path, [64 * MB], MB)) == "ok"
    assert driver.open(lazy_sidecar(path, [64 * MB + 64], MB)) == "limit"
    assert driver.open(lazy_sidecar(path, [32 * MB, 32 * MB + 64], MB)) == "limit"
    assert driver.open(lazy_sidecar(path, [16 * MB], 4096)) == "ok"
    assert driver.open(lazy_sidecar(path, [16 * MB + 64], 4096)) == "limit"
    assert driver.open(lazy_sidecar(path, [GB, GB], 64 * MB)) == "ok"
    assert driver.open(lazy_sidecar(path, [GB, GB, 1], 64 * MB)) == "limit"
    assert driver.open(lazy_sidecar(path, [GB, GB, GB], 64 * MB)) == "limit"


def test_file_names(driver):
    cases = [("a10.prsx", "a10", 1), ("A10.PRSX", "a10", 1), ("a10.prsx", "A10", 1), ("a10.b.prsx", "a10.b", 1),
             ("a10_12345678.prsx", "a10", 0), ("a10.12345678.prsx", "a10", 0), ("a10.b.prsx", "a10", 0),
             ("a10.prsx.bak", "a10", 0), ("a10.map", "a10", 0), ("a1.prsx", "a10", 0), ("a10x.prsx", "a10", 0),
             ("a10.prs", "a10", 0), ("a10prsx", "a10", 0), (".prsx", "a10", 0), ("a10.prsx", "a1", 0),
             ("a30.prsx", "a10", 0)]
    for leaf, name, expected in cases:
        assert driver.name(leaf, name) == expected, (leaf, name)
