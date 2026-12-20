"""A structure BSP's render geometry from a map sidecar (port/linux/src/structure_geometry_decode.c), decoded with the
game's own C against a BSP given here: a GEOM that refers to every stock vertex and triangle decodes to the BSP's own
vertices, lightmap vertices and triangles byte for byte (the identity), each vertex op gives what it says (a grid
position exactly, a stock position's float bits, another material's, a collision vertex's, its own vectors and
coordinates or the stock's), LMUV version 1's lightmap vertices are its own or the stock's, and version 2's the stock
surface's under the vertex; a part of another namespace or past 65535 vertices is left out; a far level's triangles,
runs (FRUN) and spheres (FSPH) are decoded with the near level's, its vertices taking their surface's lightmap, split at
seams as the near level's; and each fault is refused: a reference past the stock, a part whose counts are not its material's, runs out of
order, an index past the part, a column of the wrong length, an op nothing knows, an LMUV of other parts. A real
sidecar's BSPs decode against their map where both are at hand (MAP_SIDECAR_REAL_SIDECAR, a format 1 sidecar, and
MAP_SIDECAR_REAL_MAP)."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "port/linux/src"

RESULTS = {0: "ok", 1: "layout", 2: "reference", 3: "lightmap", 4: "memory", 5: "cancelled"}
LIT, REF, REFP, REFM, REFC, REFPT, REFMT = 0, 1, 2, 3, 4, 10, 11

DRIVER = r'''
#include "structure_geometry_decode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the stock BSP, from a file: u32 material count; each: u32 lightmap, u32
material, u32 vertex count, u32 surface count, u32 has lightmap vertices,
then its vertices, lightmap vertices and surfaces; u32 collision vertex
count and their points */
struct material
{
	unsigned long lightmap, index, vertex_count, surface_count;
	unsigned char *vertices, *lightmap_vertices, *surfaces;
};

static struct material *materials;
static unsigned long material_count, collision_count;
static float *collision;

static unsigned char *read_file(const char *path, size_t *size)
{
	FILE *file = fopen(path, "rb");
	unsigned char *bytes;
	long length;

	if (!file || fseek(file, 0, SEEK_END) || (length = ftell(file)) < 0 || fseek(file, 0, SEEK_SET))
		return NULL;
	bytes = (unsigned char *)malloc((size_t)length + 1);
	if (fread(bytes, 1, (size_t)length, file) != (size_t)length)
		return NULL;
	fclose(file);
	*size = (size_t)length;
	return bytes;
}

static unsigned long take_u32(const unsigned char **p)
{
	unsigned long value = (unsigned long)(*p)[0] | (unsigned long)(*p)[1] << 8 | (unsigned long)(*p)[2] << 16 |
		(unsigned long)(*p)[3] << 24;

	*p += 4;
	return value;
}

static int stock_material(void *context, uint32_t lightmap, uint32_t index, struct structure_geometry_stock_material *out)
{
	unsigned long k;

	(void)context;
	for (k = 0; k < material_count; k++)
	{
		if (materials[k].lightmap == lightmap && materials[k].index == index)
		{
			out->vertex_count = (uint32_t)materials[k].vertex_count;
			out->vertices = materials[k].vertices;
			out->lightmap_vertices = materials[k].lightmap_vertices;
			out->surface_count = (uint32_t)materials[k].surface_count;
			out->surfaces = materials[k].surfaces;
			return 1;
		}
	}
	return 0;
}

static int stock_collision(void *context, uint32_t index, float point[3])
{
	(void)context;
	if (index >= collision_count)
		return 0;
	memcpy(point, (const unsigned char *)collision + 12 * (size_t)index, 12);
	return 1;
}

/* the budget (argv[5]): a block larger is refused. The blocks asked for are
counted, the cancel flag set as the cancel_at'th is (argv[6] "cancel@N"; 0:
at once with "cancel"), and each is filled with 0xA5 and, as it is let go
of, its bytes written counted */
static unsigned long budget, allocations, cancel_at, written;
static int cancel_now;

static void *budget_allocate(void *context, size_t size)
{
	unsigned char *block;

	(void)context;
	if (size > budget || !(block = (unsigned char *)malloc(size)))
		return NULL;
	memset(block, 0xA5, size);
	if (++allocations == cancel_at)
		cancel_now = 1;
	return block;
}

static void budget_release(void *context, void *block, size_t size)
{
	size_t k;

	(void)context;
	for (k = 0; k < size; k++)
		written += ((unsigned char *)block)[k] != 0xA5;
	free(block);
}

int main(int argc, char **argv)
{
	size_t stock_size, geom_size, lmuv_size;
	unsigned char *stock_bytes, *geom, *lmuv;
	const unsigned char *p;
	struct structure_geometry_stock stock;
	struct structure_geometry geometry;
	enum structure_geometry_result result;
	unsigned long k;
	FILE *out;
	size_t bytes = 0;

	if (argc < 5 || !(stock_bytes = read_file(argv[1], &stock_size)) || !(geom = read_file(argv[2], &geom_size)) ||
		!(lmuv = read_file(argv[3], &lmuv_size)))
	{
		printf("bad-arguments\n");
		return 1;
	}
	p = stock_bytes;
	material_count = take_u32(&p);
	materials = (struct material *)calloc(material_count + 1, sizeof(*materials));
	for (k = 0; k < material_count; k++)
	{
		materials[k].lightmap = take_u32(&p);
		materials[k].index = take_u32(&p);
		materials[k].vertex_count = take_u32(&p);
		materials[k].surface_count = take_u32(&p);
		materials[k].vertices = (unsigned char *)p;
		p += 32 * materials[k].vertex_count;
		if (take_u32(&p))
		{
			materials[k].lightmap_vertices = (unsigned char *)p;
			p += 8 * materials[k].vertex_count;
		}
		materials[k].surfaces = (unsigned char *)p;
		p += 6 * materials[k].surface_count;
	}
	collision_count = take_u32(&p);
	collision = (float *)p;
	stock.context = NULL;
	stock.material = stock_material;
	stock.collision_vertex = stock_collision;
	stock.allocate = NULL;
	stock.release = NULL;
	stock.cancel = NULL;
	if (argc > 5)
	{
		budget = strtoul(argv[5], NULL, 10);
		stock.allocate = budget_allocate;
		stock.release = budget_release;
	}
	if (argc > 6)
	{
		cancel_now = !strchr(argv[6], '@');
		cancel_at = strchr(argv[6], '@') ? strtoul(strchr(argv[6], '@') + 1, NULL, 10) : 0;
		stock.cancel = &cancel_now;
	}
	result = structure_geometry_decode(geom, geom_size, lmuv, lmuv_size, &stock, &geometry, &bytes);
	printf("%d %lu %lu %lu %llu %llu\n%llu %llu %lu\n", (int)result, (unsigned long)geometry.part_count,
		(unsigned long)geometry.parts_skipped, (unsigned long)geometry.lightmap_version,
		(unsigned long long)geometry.vertex_count, (unsigned long long)geometry.triangle_count,
		(unsigned long long)geometry.seams_split, (unsigned long long)geometry.seams_kept, (unsigned long)bytes);

	/* each part: its header words, then its arrays */
	out = fopen(argv[4], "wb");
	for (k = 0; result == STRUCTURE_GEOMETRY_OK && k < geometry.part_count; k++)
	{
		const struct structure_geometry_part *part = &geometry.parts[k];
		uint32_t header[8];

		header[0] = part->lightmap_index;
		header[1] = part->material_index;
		header[2] = part->first_surface;
		header[3] = part->surface_count;
		header[4] = part->vertex_count;
		header[5] = part->triangle_count;
		header[6] = part->near_count;
		header[7] = part->far_runs != NULL;
		fwrite(header, 4, 8, out);
		fwrite(part->vertices, 32, part->vertex_count, out);
		fwrite(part->lightmap_vertices, 8, part->vertex_count, out);
		fwrite(part->triangles, 6, part->triangle_count, out);
		fwrite(part->runs, 4, part->surface_count + 1, out);
		if (part->far_runs)
		{
			fwrite(part->far_runs, 8, part->surface_count, out);
			fwrite(part->spheres, 16, part->surface_count, out);
			fwrite(&part->far_distance, 4, 1, out);
		}
	}
	fclose(out);
	if (result == STRUCTURE_GEOMETRY_OK)
		structure_geometry_free(&geometry);
	printf("%lu %lu\n", allocations, written);
	free(materials);
	free(stock_bytes);
	free(geom);
	free(lmuv);
	return 0;
}
'''


@pytest.fixture(scope="module")
def driver_exe(tmp_path_factory):
    compiler = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    assert compiler, "C compiler required"
    work = tmp_path_factory.mktemp("structure-geometry")
    (work / "driver.c").write_text(DRIVER)
    windows = sys.platform == "win32"
    flags = ["--target=i686-pc-windows-msvc", "-fuse-ld=lld", "-D_CRT_SECURE_NO_WARNINGS"] if windows else ["-D_GNU_SOURCE"]
    # (with the address and undefined behaviour sanitizers where the compiler has them: an overrun fails the case)
    probe = subprocess.run([compiler, "-fsanitize=address,undefined", "-x", "c", "-", "-o", str(work / "probe")],
                           input="int main(void) { return 0; }\n", capture_output=True, text=True)
    if not windows and probe.returncode == 0:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-g"]
    exe = work / ("driver.exe" if windows else "driver")
    result = subprocess.run([compiler, *flags, "-std=gnu89", "-Wall", "-Werror", "-O1", "-I", str(SRC),
                             str(work / "driver.c"), str(SRC / "structure_geometry_decode.c"), "-lm", "-o", str(exe)],
                            capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    yield exe
    shutil.rmtree(work)


# ---------- the BSP, and its writer

class Material:
    def __init__(self, lightmap, index, vertices, surfaces, lightmap_vertices=None):
        """vertices: 32-byte compressed vertices; surfaces: (a, b, c) each; lightmap_vertices: 8 bytes each"""
        self.lightmap, self.index, self.vertices, self.surfaces = lightmap, index, vertices, surfaces
        self.lightmap_vertices = lightmap_vertices


def vertex(position, packed=(0x11111111, 0x22222222, 0x33333333), texture=(0.25, 0.75)):
    return struct.pack("<3f3I2f", *position, *packed, *texture)


def lightmap_vertex(radiosity, u, v):
    return struct.pack("<Ihh", radiosity, u, v)


def stock_bytes(materials, collision=()):
    data = struct.pack("<I", len(materials))
    for material in materials:
        data += struct.pack("<4I", material.lightmap, material.index, len(material.vertices), len(material.surfaces))
        data += b"".join(material.vertices)
        data += struct.pack("<I", material.lightmap_vertices is not None)
        if material.lightmap_vertices is not None:
            data += b"".join(material.lightmap_vertices)
        data += b"".join(struct.pack("<3H", *surface) for surface in material.surfaces)
    return data + struct.pack("<I", len(collision)) + b"".join(struct.pack("<3f", *point) for point in collision)


def zigzag(value):
    return ((value << 1) ^ (value >> 31)) & 0xFFFFFFFF


def shuffle(data, width):
    return data if width == 1 else b"".join(bytes(data[plane::width]) for plane in range(width))


def columns_bytes(columns):
    """the column table and the columns: {fourcc: (width, bytes or [words])}"""
    table, body = b"", b""
    for fourcc, (width, values) in columns.items():
        raw = bytes(values) if width == 1 else struct.pack("<%dI" % len(values), *values)
        table += struct.pack("<4sIII", fourcc, width, len(raw) // width, len(raw))
        body += shuffle(raw, width)
    return table + body


class Part:
    """a GEOM part: its vertices as (op, data), its triangles per stock surface of its run"""

    def __init__(self, lightmap, index, stock_surfaces, stock_vertices, first_surface, runs, vertices, triangles,
                 lightmap_ops=None, far=None, namespace=0):
        """far: its near triangle count (a far level: the triangles after them); far_runs (each surface's far
        triangles, first and count: its near ones if not given) and spheres (x, y, z, radius each: about the origin,
        radius 1 if not given) and far_distance"""
        self.lightmap, self.index, self.stock_surfaces, self.stock_vertices = lightmap, index, stock_surfaces, stock_vertices
        self.first_surface, self.runs, self.vertices, self.triangles = first_surface, runs, vertices, triangles
        self.lightmap_ops, self.far, self.namespace = lightmap_ops, far, namespace
        self.far_runs, self.spheres, self.far_distance = None, None, 16.0


def geom_bytes(parts, part_size=56, drop=None, extra_columns=None):
    """GEOM v1 of `parts`; each vertex (op, {ref, key, pos, nrm, tex})"""
    records, columns = b"", {b"VOPS": (1, []), b"VREF": (4, []), b"VKEY": (4, []), b"VPOS": (4, []), b"VNRM": (4, []),
                                b"VTEX": (4, []), b"TIDX": (4, []), b"SRUN": (4, [])}
    if any(part.far is not None for part in parts):
        columns.update({b"FRUN": (4, []), b"FSPH": (4, [])})
    last = [0, 0, 0]
    for part in parts:
        near = part.far if part.far is not None else len(part.triangles)
        distance = struct.unpack("<I", struct.pack("<f", part.far_distance))[0] if part.far is not None else 0
        record = struct.pack("<HHIIIIIIIIIIIII", part.lightmap, part.index, part.stock_surfaces, part.stock_vertices,
                             0, part.first_surface, len(part.runs) - 1, len(part.vertices), len(part.triangles), near,
                             distance, 1 if part.far is not None else 0, 0, part.namespace, 0)
        if part.far is not None:
            surfaces = len(part.runs) - 1
            far_runs = part.far_runs or [(part.runs[k], part.runs[k + 1] - part.runs[k]) for k in range(surfaces)]
            spheres = part.spheres or [(0.0, 0.0, 0.0, 1.0)] * surfaces
            for first, count in far_runs:
                columns[b"FRUN"][1].extend([first, count])
            for sphere in spheres:
                columns[b"FSPH"][1].extend(struct.unpack("<4I", struct.pack("<4f", *sphere)))
        records += record[:part_size] + bytes(max(0, part_size - 56))
        for op, data in part.vertices:
            columns[b"VOPS"][1].append(op)
            if op != LIT:
                columns[b"VREF"][1].append(data["ref"])
            if op in (REFM, REFMT):
                columns[b"VKEY"][1].append(data["key"])
            if op == LIT:
                for axis in range(3):
                    columns[b"VPOS"][1].append(zigzag(data["pos"][axis] - last[axis]))
                    last[axis] = data["pos"][axis]
            if op != REF:
                columns[b"VNRM"][1].extend(data["nrm"])
            if op not in (REF, REFPT, REFMT):
                columns[b"VTEX"][1].extend(struct.unpack("<2I", struct.pack("<2f", *data["tex"])))
        previous = 0
        for triangle in part.triangles:
            for index in triangle:
                columns[b"TIDX"][1].append(zigzag(index - previous))
                previous = index
        columns[b"SRUN"][1].extend(part.runs)
    if drop:
        columns[drop] = (columns[drop][0], columns[drop][1][:-1])
    columns.update(extra_columns or {})
    return struct.pack("<4sIIII", b"GEO1", 1, len(parts), len(columns), part_size) + records + columns_bytes(columns)


def lmuv_bytes(parts, version=1, pages=((256, 256),)):
    """LMUV of `parts`: version 1 each vertex's lightmap op (REF, index) or (LIT, radiosity, u, v); version 2 every
    vertex on page 0 at (0, 0)"""
    if version == 2:
        head = struct.pack("<4sIIII", b"LMU1", 2, len(parts), 1, len(pages)) + b"".join(struct.pack("<II", *p) for p in pages)
        table = b"".join(struct.pack("<II", len(part.vertices), 0) for part in parts)
        count = sum(len(part.vertices) for part in parts)
        return head + table + columns_bytes({b"LUV2": (4, [0] * count)})
    ops, refs, words = [], [], []
    for part in parts:
        for item in part.lightmap_ops:
            ops.append(item[0])
            if item[0] == REF:
                refs.append(item[1])
            else:
                words.extend([item[1], (item[2] & 0xFFFF) | (item[3] & 0xFFFF) << 16])
    head = struct.pack("<4sIII", b"LMU1", 1, len(parts), 3) + b"".join(struct.pack("<I", len(p.vertices)) for p in parts)
    return head + columns_bytes({b"LOPS": (1, ops), b"LREF": (4, refs), b"LVTX": (4, words)})


LAST = {}


def decode(driver_exe, tmp_path, stock, geom, lmuv, budget=None, cancel=False):
    """(result, parts, skipped, lightmap version, vertices, triangles), [parts decoded]; LAST has the seams split
    and kept, the block's size asked for, and the blocks asked of the budget and the bytes written in them. budget:
    the most a block may be; cancel: stopped at once (True), or as the cancel'th block is asked for (a number)"""
    paths = [tmp_path / name for name in ("stock", "geom", "lmuv", "out")]
    for path, data in zip(paths, (stock, geom, lmuv)):
        path.write_bytes(data)
    extra = [str(budget if budget is not None else 1 << 40)] if budget is not None or cancel else []
    extra += ["cancel" if cancel is True else "cancel@%d" % cancel] if cancel else []
    answer = subprocess.run([str(driver_exe), *map(str, paths), *extra], capture_output=True, text=True,
                            check=True).stdout.split()
    summary = (RESULTS[int(answer[0])], *map(int, answer[1:6]))
    LAST.update(split=int(answer[6]), kept=int(answer[7]), bytes=int(answer[8]), allocations=int(answer[9]),
                written=int(answer[10]))
    out, parts, at = paths[3].read_bytes(), [], 0
    while at < len(out):
        lightmap, index, first, count, vertices, triangles, near, far = struct.unpack_from("<8I", out, at)
        at += 32
        part = {"lightmap": lightmap, "index": index, "first": first, "count": count, "near": near}
        sizes = [("vertices", 32 * vertices), ("lightmap_vertices", 8 * vertices), ("triangles", 6 * triangles),
                 ("runs", 4 * (count + 1))]
        if far:
            sizes += [("far_runs", 8 * count), ("spheres", 16 * count), ("far_distance", 4)]
        for name, size in sizes:
            part[name] = out[at:at + size]
            at += size
        parts.append(part)
    return summary, parts


# ---------- a small BSP: a square of two triangles, and a second material

def square():
    positions = [(0, 0, 0), (4, 0, 0), (4, 4, 0), (0, 4, 0)]
    vertices = [vertex(p, (0x1000 + n, 0x2000 + n, 0x3000 + n), (n / 8, n / 4)) for n, p in enumerate(positions)]
    lightmaps = [lightmap_vertex(0xAA00 + n, u, v) for n, (u, v) in enumerate([(-1000, -1000), (1000, -1000),
                                                                               (1000, 1000), (-1000, 1000)])]
    return Material(0, 0, vertices, [(0, 1, 2), (0, 2, 3)], lightmaps)


def other():
    return Material(1, 2, [vertex((9, 9, 9), (7, 8, 9), (0.5, 0.5)), vertex((10, 9, 9))], [(0, 1, 1)],
                    [lightmap_vertex(5, 6, 7)] * 2)


COLLISION = [(1.5, 2.5, 3.5), (-8.0, 16.0, 0.125)]


def identity_part(material):
    """a part that is the material: every stock vertex by REF, every surface its own triangle"""
    count = len(material.surfaces)
    return Part(material.lightmap, material.index, count, len(material.vertices), 0, list(range(count + 1)),
                [(REF, {"ref": n}) for n in range(len(material.vertices))], material.surfaces,
                lightmap_ops=[(REF, n) for n in range(len(material.vertices))])


def test_the_identity_is_the_bsp_byte_for_byte(driver_exe, tmp_path):
    materials = [square(), other()]
    parts = [identity_part(material) for material in materials]
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes(materials, COLLISION), geom_bytes(parts), lmuv_bytes(parts))
    assert summary == ("ok", 2, 0, 1, 6, 3)
    for material, part in zip(materials, decoded):
        assert (part["lightmap"], part["index"], part["first"], part["count"]) == (material.lightmap, material.index, 0,
                                                                                   len(material.surfaces))
        assert part["vertices"] == b"".join(material.vertices)
        assert part["lightmap_vertices"] == b"".join(material.lightmap_vertices)
        assert part["triangles"] == b"".join(struct.pack("<3H", *s) for s in material.surfaces)
        assert part["runs"] == struct.pack("<%dI" % (len(material.surfaces) + 1), *range(len(material.surfaces) + 1))


def test_each_vertex_op_gives_what_it_says(driver_exe, tmp_path):
    materials = [square(), other()]
    nrm = (0xABC, 0xDEF, 0x123)
    ops = [(LIT, {"pos": (1024, -2048, 5), "nrm": nrm, "tex": (0.5, 1.5)}),
           (REF, {"ref": 2}),
           (REFP, {"ref": 1, "nrm": nrm, "tex": (2.0, 3.0)}),
           (REFPT, {"ref": 3, "nrm": nrm}),
           (REFM, {"ref": 0, "key": 1 << 16 | 2, "nrm": nrm, "tex": (4.0, 5.0)}),
           (REFMT, {"ref": 0, "key": 1 << 16 | 2, "nrm": nrm}),
           (REFC, {"ref": 1, "nrm": nrm, "tex": (6.0, 7.0)}),
           (LIT, {"pos": (-(1 << 24) + 1, 0, (1 << 24) - 1), "nrm": nrm, "tex": (0.0, 0.0)})]
    part = Part(0, 0, 2, 4, 0, [0, 1, 2], ops, [(0, 1, 2), (3, 4, 5)],
                lightmap_ops=[(LIT, 0x12345678, -3, 4)] + [(REF, 1)] * 7)
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes(materials, COLLISION), geom_bytes([part]),
                              lmuv_bytes([part]))
    assert summary[0] == "ok", summary
    got = [decoded[0]["vertices"][32 * n:32 * n + 32] for n in range(len(ops))]
    sq, ot = materials
    packed = struct.pack("<3I", *nrm)
    assert got[0] == struct.pack("<3f", 1.0, -2.0, 5 / 1024) + packed + struct.pack("<2f", 0.5, 1.5)
    assert got[1] == sq.vertices[2]
    assert got[2] == sq.vertices[1][:12] + packed + struct.pack("<2f", 2.0, 3.0)
    assert got[3] == sq.vertices[3][:12] + packed + sq.vertices[3][24:]
    assert got[4] == ot.vertices[0][:12] + packed + struct.pack("<2f", 4.0, 5.0)
    assert got[5] == ot.vertices[0][:12] + packed + ot.vertices[0][24:]
    assert got[6] == struct.pack("<3f", *COLLISION[1]) + packed + struct.pack("<2f", 6.0, 7.0)
    assert got[7][:12] == struct.pack("<3f", (-(1 << 24) + 1) / 1024, 0.0, ((1 << 24) - 1) / 1024)
    lightmaps = decoded[0]["lightmap_vertices"]
    assert lightmaps[:8] == lightmap_vertex(0x12345678, -3, 4)
    assert lightmaps[8:16] == sq.lightmap_vertices[1]


def test_lightmap_version_2_takes_the_stock_surface_under_each_vertex(driver_exe, tmp_path):
    """each vertex's lightmap coordinates are its stock triangle's at the nearest point of it, and its incident
    radiosity that of the corner nearest"""
    sq = square()
    # vertices of surface 0 (0, 1, 2): its corners, the middle of its edge 0-2, a point past corner 1
    points = [(0, 0, 0), (4, 0, 0), (4, 4, 0), (2, 2, 0), (8, -4, 3), (3, 1, 0)]
    ops = [(LIT, {"pos": tuple(int(c * 1024) for c in p), "nrm": (1, 2, 3), "tex": (0.0, 0.0)}) for p in points]
    part = Part(0, 0, 2, 4, 0, [0, 2], ops, [(0, 1, 2), (3, 4, 5)])
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes([part]), lmuv_bytes([part], 2))
    assert summary[0] == "ok" and summary[3] == 2, summary
    got = [struct.unpack_from("<Ihh", decoded[0]["lightmap_vertices"], 8 * n) for n in range(len(points))]
    corners = [struct.unpack("<Ihh", sq.lightmap_vertices[n]) for n in (0, 1, 2)]
    assert got[0] == corners[0] and got[1] == corners[1] and got[2] == corners[2]
    # the middle of the edge from corner 0 to 2: their coordinates' mean
    assert got[3][1:] == (0, 0) and got[3][0] in (corners[0][0], corners[2][0])
    # past corner 1: corner 1's
    assert got[4] == corners[1]
    # (3, 1) over the triangle: weights 1/4, 1/2, 1/4 of corners 0, 1, 2; the radiosity corner 1's
    assert got[5][0] == corners[1][0] and got[5][1:] == (500, -500)


def test_parts_this_build_does_not_draw_are_left_out(driver_exe, tmp_path):
    sq = square()
    drawn = identity_part(sq)
    foreign = identity_part(sq)
    foreign.namespace, foreign.lightmap, foreign.index, foreign.stock_surfaces, foreign.stock_vertices = 1, 0xFFFF, 0xFFFF, 0, 0
    foreign.vertices = [(LIT, {"pos": (0, 0, 0), "nrm": (1, 1, 1), "tex": (0.0, 0.0)})] * 3
    foreign.triangles, foreign.lightmap_ops = [(0, 1, 2)], [(LIT, 0, 0, 0)] * 3
    foreign.runs = [0, 1]
    large = Part(0, 0, 2, 4, 0, [0, 1, 1], [(LIT, {"pos": (n, 0, 0), "nrm": (1, 1, 1), "tex": (0.0, 0.0)})
                                             for n in range(65536)], [(0, 1, 2)], lightmap_ops=[(LIT, 0, 0, 0)] * 65536)
    parts = [foreign, drawn, large]
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes(parts), lmuv_bytes(parts))
    assert summary == ("ok", 1, 2, 1, 4, 2), summary
    assert decoded[0]["vertices"] == b"".join(sq.vertices)
    # (a part left out of more surfaces than any drawn one: its runs are checked all the same)
    foreign.runs = [0] + [1] * 300
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes(parts), lmuv_bytes(parts))
    assert summary == ("ok", 1, 2, 1, 4, 2), summary
    # (and its triangles' indices: one past its vertices is refused)
    foreign.runs, foreign.triangles = [0, 1], [(0, 1, 3)]
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes(parts), lmuv_bytes(parts))
    assert summary[0] == "layout", summary


def test_a_part_past_a_page_of_triangles_is_left_out(driver_exe, tmp_path):
    """a part's triangles must fit one page of the geometry drawn (4 MB, so 699050 triangles): one more and it is
    left out (counted), as a part past 65535 vertices is; at the limit it is drawn"""
    sq = square()
    limit = 0x400000 // 6
    for count, drawn in ((limit, True), (limit + 1, False)):
        part = identity_part(sq)
        part.triangles = sq.surfaces[:1] * (count - 1) + sq.surfaces[1:2]
        part.runs = [0, count - 1, count]
        summary, _ = decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes([part]), lmuv_bytes([part]))
        assert summary[:3] == (("ok", 1, 0) if drawn else ("ok", 0, 1)), (count, summary)


def test_a_far_level_is_decoded_with_its_runs_and_spheres(driver_exe, tmp_path):
    """a far level's triangles follow the near ones, each surface's far run (any of the part's triangles: surface 1's
    is its near one) and sphere as the file has them, and the part's distance"""
    sq = square()
    part = identity_part(sq)
    part.triangles = sq.surfaces + [(0, 1, 3)]
    part.far = 2
    part.far_runs = [(2, 1), (1, 1)]
    part.spheres = [(1.0, 2.0, 3.0, 4.5), (-1.0, 0.0, 0.25, 0.0)]
    part.far_distance = 12.5
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes([part]), lmuv_bytes([part]))
    assert summary == ("ok", 1, 0, 1, 4, 3), summary
    assert decoded[0]["near"] == 2 and struct.unpack("<9H", decoded[0]["triangles"]) == (0, 1, 2, 0, 2, 3, 0, 1, 3)
    assert struct.unpack("<4I", decoded[0]["far_runs"]) == (2, 1, 1, 1)
    assert struct.unpack("<8f", decoded[0]["spheres"]) == (1.0, 2.0, 3.0, 4.5, -1.0, 0.0, 0.25, 0.0)
    assert struct.unpack("<f", decoded[0]["far_distance"]) == (12.5,)
    # a part without a far level has none
    plain = identity_part(sq)
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes([plain, part]),
                              lmuv_bytes([plain, part]))
    assert summary[0] == "ok" and "far_runs" not in decoded[0] and "far_runs" in decoded[1], summary
    # (runs into the far triangles are not the near level's)
    part.runs = [0, 1, 3]
    assert decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes([part]), lmuv_bytes([part]))[0][0] == "layout"


def test_each_far_level_fault_is_refused(driver_exe, tmp_path):
    """a far run past the part's triangles (its first, or its count), a sphere not finite or of a radius below 0, a
    distance not finite or below 0, and FRUN or FSPH not as long as the parts with a far level say"""
    sq = square()
    stock = stock_bytes([sq])

    def far_part(**changes):
        part = identity_part(sq)
        part.triangles = sq.surfaces + [(0, 1, 3)]
        part.far = 2
        for name, value in changes.items():
            setattr(part, name, value)
        return part

    def attempt(part, geom=None):
        return decode(driver_exe, tmp_path, stock, geom or geom_bytes([part]), lmuv_bytes([part]))[0][0]

    assert attempt(far_part(far_runs=[(2, 1), (0, 3)])) == "ok"
    assert attempt(far_part(far_runs=[(4, 0), (1, 1)])) == "layout"
    assert attempt(far_part(far_runs=[(2, 2), (1, 1)])) == "layout"
    assert attempt(far_part(far_runs=[(2, 0xFFFFFFFF), (1, 1)])) == "layout"
    for bad in (float("nan"), float("inf"), -float("inf")):
        assert attempt(far_part(spheres=[(bad, 0.0, 0.0, 1.0), (0.0, 0.0, 0.0, 1.0)])) == "layout", bad
        assert attempt(far_part(spheres=[(0.0, 0.0, 0.0, bad), (0.0, 0.0, 0.0, 1.0)])) == "layout", bad
        assert attempt(far_part(far_distance=bad)) == "layout", bad
    assert attempt(far_part(spheres=[(0.0, 0.0, 0.0, -0.5), (0.0, 0.0, 0.0, 1.0)])) == "layout"
    assert attempt(far_part(far_distance=-1.0)) == "layout"
    assert attempt(far_part(spheres=[(0.0, 0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)], far_distance=0.0)) == "ok"
    for column in (b"FRUN", b"FSPH"):
        part = far_part()
        assert attempt(part, geom_bytes([part], drop=column)) == "layout", column
    # a part without a far level, beside FRUN and FSPH of one more surface
    plain = identity_part(sq)
    extra = {b"FRUN": (4, [0, 1]), b"FSPH": (4, [0, 0, 0, 0])}
    assert attempt(plain, geom_bytes([plain], extra_columns=extra)) == "layout"


def test_a_far_level_takes_its_surfaces_lightmap_and_is_split_at_seams(driver_exe, tmp_path):
    """version 2: a vertex only a far triangle has takes the lightmap of the surface whose far triangle it is, not
    surface 0's; and a far triangle's corner on a seam is its surface's copy, as a near triangle's"""
    material = seamed()
    part = square_part(material)
    # a vertex at (1, 3) only surface 1's far triangle has; surface 1's far level the triangle (0, 2, 4), surface 0's
    # its near one
    part.vertices = part.vertices + [(LIT, {"pos": (1024, 3 * 1024, 0), "nrm": (1, 2, 3), "tex": (0.0, 0.0)})]
    part.triangles = [(0, 1, 2), (0, 2, 3), (0, 2, 4)]
    part.far = 2
    part.far_runs = [(0, 1), (2, 1)]
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([material]), geom_bytes([part]), lmuv_bytes([part], 2))
    # (the two diagonal corners split for surface 1; the far-only vertex is surface 1's own, not a copy)
    assert summary[0] == "ok" and summary[4] == 7 and LAST["split"] == 2, (summary, LAST)
    triangles = struct.unpack("<9H", decoded[0]["triangles"])
    lightmaps = [struct.unpack_from("<Ihh", decoded[0]["lightmap_vertices"], 8 * n) for n in range(summary[4])]
    stock = [struct.unpack("<Ihh", lm) for lm in material.lightmap_vertices]
    # (surface 1's far triangle: its corners on the diagonal are surface 1's copies, the same as its near triangle's)
    assert triangles[6] == triangles[3] and triangles[7] == triangles[4], triangles
    assert lightmaps[triangles[6]] == stock[3] and lightmaps[triangles[7]] == stock[4]
    # (the far-only vertex takes surface 1's lightmap: its coordinates within surface 1's stock corners')
    radiosity, u, v = lightmaps[triangles[8]]
    assert 3000 <= u <= 5000 and 3000 <= v <= 5000 and radiosity in (stock[3][0], stock[4][0], stock[5][0]), \
        lightmaps[triangles[8]]
    # a seam only a far triangle has (surface 1's far triangle at surface 0's corner 1) has its room: split, not kept
    part = square_part(material)
    part.triangles = [(0, 1, 2), (0, 2, 3), (1, 2, 3)]
    part.far = 2
    part.far_runs = [(0, 1), (2, 1)]
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([material]), geom_bytes([part]), lmuv_bytes([part], 2))
    assert summary[0] == "ok" and LAST["split"] == 3 and LAST["kept"] == 0, (summary, LAST)
    triangles = struct.unpack("<9H", decoded[0]["triangles"])
    assert triangles[6] >= 4 and triangles[6] not in triangles[:3], triangles


def test_each_fault_is_refused(driver_exe, tmp_path):
    def attempt(parts, stock=None, geom=None, lmuv=None):
        return decode(driver_exe, tmp_path, stock or stock_bytes([square(), other()], COLLISION),
                      geom if geom is not None else geom_bytes(parts), lmuv if lmuv is not None else lmuv_bytes(parts))[0][0]

    def part(**changes):
        made = identity_part(square())
        for name, value in changes.items():
            setattr(made, name, value)
        return made

    assert attempt([part()]) == "ok"
    nrm = (1, 2, 3)
    # references past the stock: a vertex, another material's (and one the BSP has not), a collision vertex, a
    # lightmap vertex
    assert attempt([part(vertices=[(REF, {"ref": 4})] + [(REF, {"ref": n}) for n in range(1, 4)])]) == "reference"
    for key, ref in ((1 << 16 | 2, 2), (5 << 16 | 5, 0)):
        bad = part(vertices=[(REFM, {"ref": ref, "key": key, "nrm": nrm, "tex": (0.0, 0.0)})] +
                   [(REF, {"ref": n}) for n in range(1, 4)])
        assert attempt([bad]) == "reference", key
    bad = part(vertices=[(REFC, {"ref": 2, "nrm": nrm, "tex": (0.0, 0.0)})] + [(REF, {"ref": n}) for n in range(1, 4)])
    assert attempt([bad]) == "reference"
    assert attempt([part(lightmap_ops=[(REF, 9)] + [(REF, n) for n in range(1, 4)])]) == "reference"
    # a part whose counts are not its material's, a material the BSP has not, surfaces past the material's
    assert attempt([part(stock_vertices=5)]) == "reference"
    assert attempt([part(stock_surfaces=3)]) == "reference"
    assert attempt([part(index=7)]) == "reference"
    assert attempt([part(first_surface=1)]) == "reference"
    # runs out of order, not from 0, past its triangles; an index past the part
    assert attempt([part(runs=[0, 2, 1])]) == "layout"
    assert attempt([part(runs=[1, 1, 2])]) == "layout"
    assert attempt([part(runs=[0, 1, 3])]) == "layout"
    assert attempt([part(triangles=[(0, 1, 2), (0, 2, 4)])]) == "layout"
    # a position past the grid
    big = part(vertices=[(LIT, {"pos": (1 << 24, 0, 0), "nrm": nrm, "tex": (0.0, 0.0)})] +
               [(REF, {"ref": n}) for n in range(1, 4)])
    assert attempt([big]) == "layout"
    # a column one short, an op nothing knows, no parts, a record too short, a header cut
    good = [part()]
    for column in (b"VOPS", b"VREF", b"TIDX", b"SRUN"):
        assert attempt(good, geom=geom_bytes(good, drop=column)) in ("layout",), column
    assert attempt([part(vertices=[(5, {"ref": 0, "nrm": nrm, "tex": (0.0, 0.0)})] + [(REF, {"ref": n}) for n in range(1, 4)])]) == "layout"
    assert attempt([], geom=geom_bytes([]), lmuv=lmuv_bytes([])) == "layout"
    assert attempt(good, geom=geom_bytes(good, part_size=52)) == "layout"
    # (a longer record, its rest skipped)
    assert attempt(good, geom=geom_bytes(good, part_size=64)) == "ok"
    assert attempt(good, geom=geom_bytes(good)[:30]) == "layout"
    # a column twice, and a column of another width where one is known (as absent: then too short)
    twice = geom_bytes(good, extra_columns={b"ZZZZ": (4, [1]), })
    assert attempt(good, geom=twice) == "ok"
    # an LMUV of other parts, of other vertex counts, of another version, cut
    assert attempt(good, lmuv=lmuv_bytes(good + good)) == "lightmap"
    more_parts = bytearray(lmuv_bytes(good))
    struct.pack_into("<I", more_parts, 8, 2)
    assert attempt(good, lmuv=bytes(more_parts)) == "lightmap"
    # columns longer than the parts: a vertex no part has
    good = [part(triangles=[(0, 1, 2), (0, 1, 2)])]
    assert attempt(good) == "ok"
    fewer, fewer_lightmap = bytearray(geom_bytes(good)), bytearray(lmuv_bytes(good))
    struct.pack_into("<I", fewer, 20 + 24, 3)
    struct.pack_into("<I", fewer_lightmap, 16, 3)
    assert attempt(good, geom=bytes(fewer), lmuv=bytes(fewer_lightmap)) == "layout"
    other_counts = part()
    other_counts.vertices = other_counts.vertices[:3]
    assert attempt(good, lmuv=lmuv_bytes([other_counts])) == "lightmap"
    assert attempt(good, lmuv=b"LMU1" + struct.pack("<I", 3) + lmuv_bytes(good)[8:]) == "lightmap"
    assert attempt(good, lmuv=lmuv_bytes(good)[:-1]) == "lightmap"
    assert attempt(good, lmuv=lmuv_bytes(good, 2, pages=())) == "lightmap"


def real_sections(path):
    """a sidecar's (GEOM, LMUV) bytes by BSP (format 2: map_sidecar.h)"""
    data = Path(path).read_bytes()
    count = struct.unpack_from("<I", data, 8)[0]
    sections = {}
    for index in range(count):
        kind, bsp, flags, _, offset, csize, _, _ = struct.unpack_from("<4sHHIQQQQ", data, 16 + 76 * index)
        packed = data[offset:offset + csize]
        sections.setdefault(bsp, {})[kind] = zlib.decompress(packed) if flags >> 12 == 1 else packed
    return sections


def real_stock(cache, structure):
    """a BSP of a map, as the decode reads it: every material, and the collision vertices"""
    materials, points = real_materials(cache, structure)
    return stock_bytes(materials, points)


def real_materials(cache, structure):
    """a BSP of a map: its materials whose vertices can be read, and its collision vertices"""
    import lightmap_fingerprint as lf
    import structure_fingerprint as sf
    surfaces = cache.u32(structure + lf.STRUCTURE_BSP_SURFACES + 4)
    count, address = cache.i32(structure + lf.STRUCTURE_BSP_LIGHTMAPS), cache.u32(structure + lf.STRUCTURE_BSP_LIGHTMAPS + 4)
    materials = []
    for lightmap in range(count):
        element = address + lightmap * lf.LIGHTMAP_SIZE
        for index in range(cache.i32(element + lf.LIGHTMAP_MATERIALS)):
            material = cache.u32(element + lf.LIGHTMAP_MATERIALS + 4) + index * lf.MATERIAL_SIZE
            first, surface_count = cache.i32(material + lf.MATERIAL_FIRST_SURFACE), cache.i32(material + lf.MATERIAL_SURFACE_COUNT)
            vertices, data = cache.i32(material + lf.MATERIAL_VERTEX_COUNT), cache.u32(material + lf.MATERIAL_COMPRESSED_ADDRESS)
            # (those the game reads: mod_lightmap_material_readable)
            if not data or vertices <= 0 or cache.i32(material + lf.MATERIAL_LIGHTMAP_VERTEX_COUNT) != vertices or \
                    cache.i32(material + lf.MATERIAL_COMPRESSED_SIZE) < 40 * vertices:
                continue
            raw = cache.bytes(data, vertices * 40)
            corners = struct.unpack("<%dH" % (3 * surface_count), cache.bytes(surfaces + first * 6, surface_count * 6))
            materials.append(Material(lightmap, index, [raw[32 * n:32 * n + 32] for n in range(vertices)],
                                      [corners[3 * n:3 * n + 3] for n in range(surface_count)],
                                      [raw[32 * vertices + 8 * n:32 * vertices + 8 * n + 8] for n in range(vertices)]))
    collision_count = cache.i32(structure + sf.STRUCTURE_BSP_COLLISION_BSP)
    collision = cache.u32(structure + sf.STRUCTURE_BSP_COLLISION_BSP + 4)
    points = []
    if collision_count:
        vertex_count = cache.i32(collision + sf.COLLISION_BSP_VERTICES)
        vertex_address = cache.u32(collision + sf.COLLISION_BSP_VERTICES + 4)
        points = [struct.unpack("<3f", cache.bytes(vertex_address + 16 * n, 12)) for n in range(vertex_count)]
    return materials, points


def test_a_real_sidecar_decodes_against_its_map(driver_exe, tmp_path):
    sidecar, source = os.environ.get("MAP_SIDECAR_REAL_SIDECAR"), os.environ.get("MAP_SIDECAR_REAL_MAP")
    if not sidecar or not source or not Path(sidecar).is_file() or not Path(source).is_file():
        pytest.skip("no real sidecar and map (MAP_SIDECAR_REAL_SIDECAR, MAP_SIDECAR_REAL_MAP)")
    import lightmap_fingerprint
    cache = lightmap_fingerprint.TagCache(source)
    sections = real_sections(sidecar)
    decoded = 0
    for index, structure, _ in cache.bsps():
        if index not in sections:
            continue
        summary, _ = decode(driver_exe, tmp_path, real_stock(cache, structure), sections[index][b"GEOM"],
                            sections[index][b"LMUV"])
        print("bsp %d: %s" % (index, summary))
        assert summary[0] == "ok" and summary[1] > 0, (index, summary)
        decoded += 1
    assert decoded == len(sections)


def seamed():
    """a square of two surfaces whose shared edge is a lightmap seam: surface 1's corners on it are vertices of their
    own, at the same places as surface 0's, with other lightmap coordinates"""
    positions = [(0, 0, 0), (4, 0, 0), (4, 4, 0), (0, 0, 0), (4, 4, 0), (0, 4, 0)]
    coordinates = [(-1000, -1000), (1000, -1000), (1000, 1000), (3000, 3000), (5000, 5000), (3000, 5000)]
    vertices = [vertex(p) for p in positions]
    lightmaps = [lightmap_vertex(0xBB00 + n, u, v) for n, (u, v) in enumerate(coordinates)]
    return Material(0, 0, vertices, [(0, 1, 2), (3, 4, 5)], lightmaps)


def square_part(material):
    """the square remodelled: its four corners, a triangle on each surface, sharing the diagonal's corners"""
    points = [(0, 0, 0), (4, 0, 0), (4, 4, 0), (0, 4, 0)]
    ops = [(LIT, {"pos": tuple(c * 1024 for c in p), "nrm": (1, 2, 3), "tex": (0.0, 0.0)}) for p in points]
    return Part(0, 0, 2, len(material.vertices), 0, [0, 1, 2], ops, [(0, 1, 2), (0, 2, 3)])


def test_a_vertex_on_a_lightmap_seam_is_split_for_each_surface(driver_exe, tmp_path):
    """version 2: a vertex of two surfaces' triangles whose lightmap vertices differ there is each surface's own, so
    that every triangle's corners have its own surface's lightmap coordinates; where they agree it is not split"""
    material = seamed()
    part = square_part(material)
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([material]), geom_bytes([part]), lmuv_bytes([part], 2))
    assert summary == ("ok", 1, 0, 2, 6, 2), summary
    assert LAST["split"] == 2 and LAST["kept"] == 0, LAST
    triangles = struct.unpack("<6H", decoded[0]["triangles"])
    lightmaps = [struct.unpack_from("<Ihh", decoded[0]["lightmap_vertices"], 8 * n) for n in range(6)]
    stock = [struct.unpack("<Ihh", lm) for lm in material.lightmap_vertices]
    # surface 0's triangle: stock corners 0, 1, 2; surface 1's: stock corners 3, 4 (at the remodel's 0 and 2) and 5
    assert [lightmaps[i] for i in triangles[:3]] == [stock[0], stock[1], stock[2]]
    assert [lightmaps[i] for i in triangles[3:]] == [stock[3], stock[4], stock[5]]
    assert triangles[3] not in triangles[:3] and triangles[4] not in triangles[:3]
    # (the copies are the vertices they split, but for their lightmap vertex)
    vertices = decoded[0]["vertices"]
    assert vertices[32 * triangles[3]:32 * triangles[3] + 32] == vertices[0:32]
    # a vertex of two of a surface's triangles is one copy for the surface, not one a corner
    fan = square_part(material)
    fan.vertices = fan.vertices + [(LIT, {"pos": (1024, 3 * 1024, 0), "nrm": (1, 2, 3), "tex": (0.0, 0.0)})]
    fan.triangles = [(0, 1, 2), (0, 2, 4), (0, 4, 3)]
    fan.runs = [0, 1, 3]
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([material]), geom_bytes([fan]), lmuv_bytes([fan], 2))
    assert summary == ("ok", 1, 0, 2, 7, 3) and LAST["split"] == 2, (summary, LAST)
    triangles = struct.unpack("<9H", decoded[0]["triangles"])
    assert triangles[3] == triangles[6] and triangles[3] >= 5, triangles
    # no seam: the stock square's surfaces share their corners, so nothing is split
    plain = square()
    part = square_part(plain)
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([plain]), geom_bytes([part]), lmuv_bytes([part], 2))
    assert summary == ("ok", 1, 0, 2, 4, 2) and LAST["split"] == 0, (summary, LAST)
    # version 1 gives each vertex's own: nothing is split
    part = square_part(material)
    part.lightmap_ops = [(LIT, 0, 0, 0)] * 4
    summary, _ = decode(driver_exe, tmp_path, stock_bytes([material]), geom_bytes([part]), lmuv_bytes([part]))
    assert summary == ("ok", 1, 0, 1, 4, 2) and LAST["split"] == 0, (summary, LAST)


def test_a_seam_past_16_bits_is_kept_and_counted(driver_exe, tmp_path):
    material = seamed()
    part = square_part(material)
    # 65530 more vertices no triangle has (65534 in all): room for one copy of the two
    part.vertices = part.vertices + [(LIT, {"pos": (0, 0, 0), "nrm": (1, 2, 3), "tex": (0.0, 0.0)})] * 65530
    summary, decoded = decode(driver_exe, tmp_path, stock_bytes([material]), geom_bytes([part]), lmuv_bytes([part], 2))
    assert summary[0] == "ok" and summary[4] == 65535, summary
    assert LAST["split"] == 1 and LAST["kept"] == 1, LAST
    # (the first surface's own kept: the vertex is its)
    triangles = struct.unpack("<6H", decoded[0]["triangles"])
    lightmaps = [struct.unpack_from("<Ihh", decoded[0]["lightmap_vertices"], 8 * n) for n in triangles[:3]]
    assert lightmaps == [struct.unpack("<Ihh", material.lightmap_vertices[n]) for n in (0, 1, 2)], lightmaps


def test_the_output_is_allocated_once_within_the_budget(driver_exe, tmp_path):
    """the block's size is known before it is allocated: a budget a byte short refuses the decode (nothing kept),
    the size itself is enough; and a decode told to stop stops"""
    material = seamed()
    part = square_part(material)
    files = (stock_bytes([material]), geom_bytes([part]), lmuv_bytes([part], 2))
    summary, _ = decode(driver_exe, tmp_path, *files, budget=1 << 30)
    asked = LAST["bytes"]
    # (two copies' room at most: 6 vertices of 40 bytes, 6 indices, 3 runs, each rounded to 8)
    assert asked == 6 * 32 + 6 * 8 + 16 + 16, asked
    assert decode(driver_exe, tmp_path, *files, budget=asked)[0][0] == "ok"
    assert decode(driver_exe, tmp_path, *files, budget=asked - 1) == (("memory", 0, 0, 0, 0, 0), [])
    assert LAST["bytes"] == asked
    assert decode(driver_exe, tmp_path, *files, cancel=True)[0][0] == "cancelled"


def test_a_decode_stops_at_the_next_column_or_part_once_cancelled(driver_exe, tmp_path):
    """the cancel flag, set by the game's thread as it lets a decode go (a BSP unloaded), is looked at before each
    column is copied and as its elements are unpacked, at each part of the records, of the scratch pass and of the
    output: set as any block is asked for, the decode asks for none after it (but the scratch's, asked for
    together), unpacks nothing more, and is cancelled. Its working blocks are the budget's"""
    material = seamed()
    part = square_part(material)
    files = (stock_bytes([material]), geom_bytes([part]), lmuv_bytes([part], 2))
    assert decode(driver_exe, tmp_path, *files, budget=1 << 30)[0][0] == "ok"
    total, columns = LAST["allocations"], LAST["allocations"] - 9
    # (the GEOM and LMUV columns copied, then the records, seven scratch arrays and the output: all the budget's)
    assert columns >= 6, total
    assert decode(driver_exe, tmp_path, *files, budget=1 << 30, cancel=1)[0][0] == "cancelled"
    assert LAST["allocations"] == 1, LAST
    for at in range(2, columns + 1):
        assert decode(driver_exe, tmp_path, *files, budget=1 << 30, cancel=at)[0][0] == "cancelled", at
        assert LAST["allocations"] == at, (at, LAST)
    # (TIDX, the seventh column, asked for as the flag is set, is not unpacked: its 6 words are written only when it
    # is set at the next)
    assert decode(driver_exe, tmp_path, *files, budget=1 << 30, cancel=7)[0][0] == "cancelled"
    written = LAST["written"]
    assert decode(driver_exe, tmp_path, *files, budget=1 << 30, cancel=8)[0][0] == "cancelled"
    assert LAST["written"] - written >= 20, (written, LAST)
    assert decode(driver_exe, tmp_path, *files, budget=1 << 30, cancel=columns + 1)[0][0] == "cancelled"
    assert LAST["allocations"] == columns + 1, LAST
    for at in range(columns + 2, total):
        assert decode(driver_exe, tmp_path, *files, budget=1 << 30, cancel=at)[0][0] == "cancelled", at
        assert LAST["allocations"] == total - 1, (at, LAST)
    assert decode(driver_exe, tmp_path, *files, budget=1 << 30, cancel=total)[0][0] == "cancelled"
    assert LAST["allocations"] == total, LAST



def test_more_faults_are_refused(driver_exe, tmp_path):
    """bytes after the last column, a column twice, a far level's count without its flag, version 2 without the stock
    lightmap vertices it reads, or with a stock surface whose corner is past its material's vertices"""
    sq = square()
    good = [identity_part(sq)]
    stock = stock_bytes([sq])
    assert decode(driver_exe, tmp_path, stock, geom_bytes(good), lmuv_bytes(good))[0][0] == "ok"
    assert decode(driver_exe, tmp_path, stock, geom_bytes(good) + b"\0\0\0\0", lmuv_bytes(good))[0][0] == "layout"
    assert decode(driver_exe, tmp_path, stock, geom_bytes(good), lmuv_bytes(good) + b"\0")[0][0] == "lightmap"
    # a column twice: its table's second entry the first's fourcc (both VOPS, the second of another width)
    twice = bytearray(geom_bytes(good, extra_columns={b"VOPX": (4, [0])}))
    at = twice.index(b"VOPX")
    twice[at:at + 4] = b"VOPS"
    assert decode(driver_exe, tmp_path, stock, bytes(twice), lmuv_bytes(good))[0][0] == "layout"
    # near count short of its triangles, with no far flag (the far level as it would be with it)
    with_far = identity_part(sq)
    with_far.triangles = sq.surfaces + [(0, 1, 3)]
    with_far.far = 2
    assert decode(driver_exe, tmp_path, stock, geom_bytes([with_far]), lmuv_bytes([with_far]))[0][0] == "ok"
    # (a far triangle's corner past the part's vertices, though the far level is not drawn)
    bad_far = identity_part(sq)
    bad_far.triangles = sq.surfaces + [(0, 1, 9)]
    bad_far.far = 2
    assert decode(driver_exe, tmp_path, stock, geom_bytes([bad_far]), lmuv_bytes([bad_far]))[0][0] == "layout"
    no_flag = bytearray(geom_bytes([with_far]))
    struct.pack_into("<I", no_flag, 20 + 40, 0)
    assert decode(driver_exe, tmp_path, stock, bytes(no_flag), lmuv_bytes([with_far]))[0][0] == "layout"
    # (the same with no far columns either: the near count alone)
    short_near = identity_part(sq)
    short_near.triangles = sq.surfaces + [(0, 1, 3)]
    short = bytearray(geom_bytes([short_near]))
    struct.pack_into("<I", short, 20 + 32, 2)
    assert decode(driver_exe, tmp_path, stock, bytes(short), lmuv_bytes([short_near]))[0][0] == "layout"
    # version 2: no stock lightmap vertices; a stock surface's corner past the vertices
    part = square_part(sq)
    unlit = Material(0, 0, sq.vertices, sq.surfaces, None)
    assert decode(driver_exe, tmp_path, stock_bytes([sq]), geom_bytes([part]), lmuv_bytes([part], 2))[0][0] == "ok"
    assert decode(driver_exe, tmp_path, stock_bytes([unlit]), geom_bytes([part]), lmuv_bytes([part], 2),
                  budget=1 << 30)[0][0] == "reference"
    assert LAST["bytes"] == 0, "refused before its block was sized"
    for corner in range(3):
        surfaces = [list(sq.surfaces[0]), list(sq.surfaces[1])]
        surfaces[1][corner] = 4
        broken = Material(0, 0, sq.vertices, [tuple(s) for s in surfaces], sq.lightmap_vertices)
        assert decode(driver_exe, tmp_path, stock_bytes([broken]), geom_bytes([part]),
                      lmuv_bytes([part], 2))[0][0] == "reference", corner
