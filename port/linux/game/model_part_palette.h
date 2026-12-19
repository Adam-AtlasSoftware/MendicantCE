/*
MODEL_PART_PALETTE.H

A model part's vertices' nodes as the raster skins them
(port/linux/game/model_part_palette.c): a part of a model of more nodes than
the vertex shader skins at once names them through its part's palette, kept
by its vertex buffer, as rasterizer_model_part_skinning takes it. Read so by
the ray-traced lighting's mesh (world_rt_game.c), debug.rt_export's
(rt_export.c), an object's drawn surface (object_mesh.c: its vertices'
nodes are first_person_legs.c's; world_proxies_game.c and vr_holster.c read
its positions alone), the loading screen's scene (loading_scene.c, a
vertex's first node) and a transparent part's bounds against planar glass
(rasterizer_xbox_transparent_geometry.c).
*/

#ifndef __MODEL_PART_PALETTE_H
#define __MODEL_PART_PALETTE_H
#pragma once

struct vertex_buffer;

/* The nodes a part of a model of `node_count` nodes names, by its vertex
buffer, whichever loader kept them (an MCC map's first, then a Custom
Edition map's or a mod's), as the raster takes them: their number, or 0
(`*nodes` NULL) for a part whose vertices name the model's own nodes (every
part of a model of fewer than RASTERIZER_MAXIMUM_NODES_PER_MODEL, which is
not asked). The loaders clear the part's local nodes flag, so it is asked
whatever the flag says. */
short model_part_palette(
	struct vertex_buffer const *vertex_buffer,
	long node_count,
	byte const **nodes);

/* A part's vertex's nodes (`*node0`, `*node1` and node0's weight `*weight`,
as its vertex buffer has them) as the model's: through the part's palette
(`palette`, `palette_count` of them, model_part_palette's) when it has
one; else, for a part flagged as naming its own nodes, its centroid's node
`centroid_node`; and any node past the model's `node_count`, node 0 (or a
second node past them, the first, whole). */
void model_part_palette_vertex_nodes(
	byte const *palette,
	short palette_count,
	boolean local_nodes,
	short centroid_node,
	long node_count,
	long *node0,
	long *node1,
	real *weight);

#endif
