/*
MOD_MODELS_LAYOUT.H

Where a mod model's parts go in its geometry (mod_models.c's
geometries_make). The renderer's mirror of contiguous memory is kept in
segments of MOD_MODELS_SEGMENT_BYTES (xgpu_backend.h's
XGPU_MIRROR_SEGMENT_SIZE), and a draw's vertices or indices that span two of
them cannot be drawn from it: they are copied into the stream every time
they are drawn (d3d8_device.c's mirror_range). A heavy model's part of
27,000 vertices, drawn a few dozen times a frame (once for each of its
palette's draws), streamed 32 MB a frame, 6.5 ms. Each part's vertices and
each part's strip are therefore placed so that none spans two segments, in
a geometry whose start is aligned so that the layout's segments are the
mirror's. Pure, so that the layout can be tested alone
(port/linux/tests/mod_models_layout_test.c).
*/

#ifndef MOD_MODELS_LAYOUT_H
#define MOD_MODELS_LAYOUT_H

/* (the same as the mirror's, which d3d8_device.c checks as it is built) */
#define MOD_MODELS_SEGMENT_BYTES 0x400000UL
/* the least a geometry's start is aligned to (a page) */
#define MOD_MODELS_ALIGNMENT_LEAST 0x1000UL

struct mod_models_layout_part
{
	unsigned long vertex_bytes, strip_bytes;
};

/* where a block of bytes goes at offset in a geometry whose start is
aligned to a segment: there, or the next segment's start if it would span
two (a block longer than a segment spans them anyway) */
static inline unsigned long mod_models_layout_place(unsigned long offset, unsigned long bytes)
{
	if (bytes && bytes <= MOD_MODELS_SEGMENT_BYTES &&
		offset / MOD_MODELS_SEGMENT_BYTES != (offset + bytes - 1) / MOD_MODELS_SEGMENT_BYTES)
		offset = (offset / MOD_MODELS_SEGMENT_BYTES + 1) * MOD_MODELS_SEGMENT_BYTES;

	return offset;
}

/* Every part's vertices in order, then every part's strip, each placed
(mod_models_layout_place). The offsets of part i's vertices and strip in
vertex_offsets[i] and strip_offsets[i]; the geometry's bytes returned, and
its start's alignment in *alignment: a segment, or for a geometry that fits
one, the power of two it fits (at least a page), inside which no segment's
boundary falls. A geometry whose parts all fit a segment, that is, is laid
out as the parts one after the other, vertices then strips, as it was before
the placement. */
static inline unsigned long mod_models_layout(const struct mod_models_layout_part *parts, long count,
	unsigned long *vertex_offsets, unsigned long *strip_offsets, unsigned long *alignment)
{
	unsigned long offset = 0;
	long index;

	for (index = 0; index < count; index++)
	{
		offset = mod_models_layout_place(offset, parts[index].vertex_bytes);
		vertex_offsets[index] = offset;
		offset += parts[index].vertex_bytes;
	}
	for (index = 0; index < count; index++)
	{
		offset = mod_models_layout_place(offset, parts[index].strip_bytes);
		strip_offsets[index] = offset;
		offset += parts[index].strip_bytes;
	}
	/* (the geometry is one byte more than its layout: made->geometry_size) */
	for (*alignment = MOD_MODELS_ALIGNMENT_LEAST; *alignment < MOD_MODELS_SEGMENT_BYTES && *alignment < offset + 1;
		*alignment <<= 1)
		;

	return offset;
}

#endif
