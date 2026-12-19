/*
XGPU_VULKAN_MOD_SKIN.H

A mod's model's parts skinned to its rig's bones (xgpu_stream.h's MOD_SKIN
records, docs/mods.md): each draw of a part with a palette has its vertex
stream 0 replaced by the part's vertices skinned by that palette, on the
GPU (lt/mod_skin.comp, in the early commands, once a submission for each
part and palette, and by the frame before's palette for its motion), into
the stock compressed vertices in the world, drawn with node 0 as none
(xgpu_vulkan_stream.c's draw_input); a draw for which there is no room is
drawn by its nodes. Nothing for any other draw; nothing at all without the
records. Render thread alone.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_MOD_SKIN_H
#define __HALO_LINUX_XGPU_VULKAN_MOD_SKIN_H

#include "xgpu_vulkan.h"

struct xgpu_stream_mod_skin;

/* a MOD_SKIN record played, its data (the host's pointer to it; NULL none) */
void xgpu_vulkan_mod_skin_record(const struct xgpu_stream_mod_skin *record, const void *data);
/* whether a draw whose vertex stream 0 is at offset of the mirror's
segment `segment` (-1: not the mirror's), stride bytes a vertex, bytes of
them, draws the part the records name with a palette: then its vertices
are skinned (xgpu_vulkan_mod_skin_range) and node 0 is none */
int xgpu_vulkan_mod_skin_drawn(int32_t segment, uint32_t offset, uint32_t stride, uint32_t bytes);
/* (in the draw, after xgpu_vulkan_mod_skin_drawn's 1) its stream 0's
range: the part's vertices skinned (now, in the early commands, unless they
were this submission by this palette), from its vertices as the mirror's
segment has them, `segment_bytes` of its contents; and *previous, its
vertices skinned by the frame before's palette, for their motion (*range's
where none was given: the draw moves with the camera alone); 0 if they
cannot be (a ring with no room: the draw then by its nodes) */
int xgpu_vulkan_mod_skin_range(const unsigned char *segment_bytes, uint32_t segment_size,
	struct xgpu_vulkan_range *range, struct xgpu_vulkan_range *previous);
/* (the device's end) everything let go */
void xgpu_vulkan_mod_skin_destroy(void);

#endif
