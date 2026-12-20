#!/usr/bin/env python3
"""The structure fingerprint of each structure BSP of an Xbox map, for a mod's map sidecar
(port/linux/game/mod_sidecars.c, docs/mods.md): each section of a sidecar says the fingerprint of the BSP data it
was made from, and the game gives it only to a BSP whose data has that fingerprint.

    python3 tools/structure_fingerprint.py maps/a10.map

prints a line for each BSP:

    bsp 0: geo1-0123456789abcdef

A Custom Edition map's fingerprints are in the game's log (debug.txt) as it reads a sidecar for it.
"""

import argparse
import struct
import sys
import zlib

from lightmap_fingerprint import (LIGHTMAP_MATERIALS, LIGHTMAP_SIZE, LIGHTMAP_VERTEX_SIZE, MASK, MATERIAL_COMPRESSED_ADDRESS,
                                  MATERIAL_COMPRESSED_SIZE, MATERIAL_FIRST_SURFACE, MATERIAL_LIGHTMAP_VERTEX_COUNT,
                                  MATERIAL_SIZE, MATERIAL_SURFACE_COUNT, MATERIAL_VERTEX_COUNT, NONE_WORD, OFFSET_BASIS,
                                  PRIME, STRUCTURE_BSP_LIGHTMAPS, STRUCTURE_BSP_SURFACES, VERTEX_SIZE, TagCache)

VERSION = 0x316F6567  # the word of "geo1"
STRUCTURE_BSP_COLLISION_BSP = 0xB0  # structure_bsp_definitions.h
COLLISION_BSP_SIZE, COLLISION_BSP_VERTICES = 0x60, 0x54  # collision_bsp_definitions.h
COLLISION_VERTEX_SIZE = 16


class Fingerprint:
    """FNV-1a, 64 bits, of 32-bit little-endian words (mod_fingerprint_word)"""

    def __init__(self):
        self.value = OFFSET_BASIS

    def word(self, number):
        for byte in struct.pack("<I", number & 0xFFFFFFFF):
            self.value = ((self.value ^ byte) * PRIME) & MASK

    def words(self, data):
        for byte in data[:len(data) // 4 * 4]:
            self.value = ((self.value ^ byte) * PRIME) & MASK


def fingerprint(cache, structure):
    """mod_structure_fingerprint of the BSP at `structure`"""
    value = Fingerprint()
    surface_count, surfaces = cache.i32(structure + STRUCTURE_BSP_SURFACES), cache.u32(structure + STRUCTURE_BSP_SURFACES + 4)
    count, address = cache.i32(structure + STRUCTURE_BSP_LIGHTMAPS), cache.u32(structure + STRUCTURE_BSP_LIGHTMAPS + 4)
    value.word(VERSION)
    value.word(count)
    for lightmap in range(count):
        element = address + lightmap * LIGHTMAP_SIZE
        material_count = cache.i32(element + LIGHTMAP_MATERIALS)
        materials_address = cache.u32(element + LIGHTMAP_MATERIALS + 4)
        value.word(material_count)
        for index in range(material_count):
            material = materials_address + index * MATERIAL_SIZE
            first, surfaces_of = cache.i32(material + MATERIAL_FIRST_SURFACE), cache.i32(material + MATERIAL_SURFACE_COUNT)
            vertices = cache.i32(material + MATERIAL_VERTEX_COUNT)
            size, data = cache.i32(material + MATERIAL_COMPRESSED_SIZE), cache.u32(material + MATERIAL_COMPRESSED_ADDRESS)
            value.word(surfaces_of)
            value.word(vertices)
            if not data or vertices <= 0 or cache.i32(material + MATERIAL_LIGHTMAP_VERTEX_COUNT) != vertices or \
                    size < vertices * (VERTEX_SIZE + LIGHTMAP_VERTEX_SIZE) or surfaces_of < 0 or first < 0 or \
                    first > surface_count - surfaces_of:
                value.word(NONE_WORD)
                continue
            for corner in struct.unpack(f"<{surfaces_of * 3}H", cache.bytes(surfaces + first * 6, surfaces_of * 6)):
                value.word(corner)
            value.words(cache.bytes(data, vertices * VERTEX_SIZE))
            value.words(cache.bytes(data + vertices * VERTEX_SIZE, vertices * LIGHTMAP_VERTEX_SIZE))
    collision_count = cache.i32(structure + STRUCTURE_BSP_COLLISION_BSP)
    collision = cache.u32(structure + STRUCTURE_BSP_COLLISION_BSP + 4)
    if collision_count > 0 and collision:
        vertex_count = cache.i32(collision + COLLISION_BSP_VERTICES)
        vertex_address = cache.u32(collision + COLLISION_BSP_VERTICES + 4)
        value.word(vertex_count)
        for vertex in range(vertex_count):
            value.words(cache.bytes(vertex_address + vertex * COLLISION_VERTEX_SIZE, 12))
    else:
        value.word(NONE_WORD)
    return value.value


def text(value):
    return f"geo1-{value:016x}"


def fingerprints(path):
    """[(bsp index, fingerprint)] of the Xbox map at path"""
    cache = TagCache(path)
    return [(index, fingerprint(cache, structure)) for index, structure, _ in cache.bsps()]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("map", help="an Xbox map (maps/<name>.map)")
    arguments = parser.parse_args(argv)
    try:
        found = fingerprints(arguments.map)
    except (OSError, ValueError, zlib.error) as failure:
        print(failure, file=sys.stderr)
        return 1
    for index, value in found:
        print(f"bsp {index}: {text(value)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
