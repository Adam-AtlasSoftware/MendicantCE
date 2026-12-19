/*
MODEL_PART_PALETTE.C

A model part's vertices' nodes as the raster skins them
(model_part_palette.h). A model of more nodes than the vertex shader skins
at once (a Custom Edition map's, a mod's or an MCC map's: 44 or more) is
drawn a part's own nodes at a time: its vertices name nodes of the part's
palette, which custom_edition_geometry.c, mod_models.c and mcc_geometry.c
keep by the part's vertex buffer, clearing the part's local nodes flag as
they load it. rasterizer_model_part_skinning takes the palette by the vertex
buffer; whatever else reads a part's vertices as posed must too, or its
vertices follow the model's first nodes instead of their own.
*/

#include "cseries.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_geometry.h"

#include "custom_edition_cache.h"
#include "mcc_cache.h"
#include "model_part_palette.h"

/* ---------- public code */

short model_part_palette(
	struct vertex_buffer const *vertex_buffer,
	long node_count,
	byte const **nodes)
{
	short count;

	/* (a model of fewer nodes is skinned whole, as the raster skins it:
	rasterizer_model_begin's gate, which the loaders' share) */
	if (node_count < RASTERIZER_MAXIMUM_NODES_PER_MODEL)
	{
		*nodes = NULL;
		return 0;
	}
	/* (an MCC map's part's first, as the raster has it: mcc_cache.c) */
	count = mcc_cache_part_palette(vertex_buffer, nodes);
	if (count > 0 && *nodes)
		return count;
	/* (a Custom Edition map's, or a mod's: custom_edition_geometry.c) */
	count = custom_edition_part_palette(vertex_buffer, nodes);
	if (count > 0 && *nodes)
		return count;
	*nodes = NULL;

	return 0;
}

void model_part_palette_vertex_nodes(
	byte const *palette,
	short palette_count,
	boolean local_nodes,
	short centroid_node,
	long node_count,
	long *node0,
	long *node1,
	real *weight)
{
	if (palette && palette_count > 0)
	{
		*node0 = VALID_INDEX(*node0, palette_count) ? (long)palette[*node0] : 0;
		*node1 = VALID_INDEX(*node1, palette_count) ? (long)palette[*node1] : *node0;
	}
	else if (local_nodes)
	{
		/* (past the model's nodes, node 0, as any node is below) */
		*node0 = *node1 = centroid_node;
		*weight = 1.0f;
	}
	if (!VALID_INDEX(*node0, node_count))
		*node0 = 0;
	if (!VALID_INDEX(*node1, node_count))
	{
		*node1 = *node0;
		*weight = 1.0f;
	}

	return;
}
