/*
STRUCTURE_GEOMETRY.H

The structure BSP's render geometry from a provider (structure_geometry.c):
debug.structure_geometry_provider.
*/

#ifndef STRUCTURE_GEOMETRY_H
#define STRUCTURE_GEOMETRY_H

struct render_camera;
struct structure_bsp;
struct vertex_buffer;

/* the game's (scenario.c, scenario_switch_structure_bsp): a BSP loaded, the
first of a map (the setting read) or not; and (cache_files.c,
scenario_structure_bsp_unload) the BSP let go of */
void structure_geometry_structure_bsp_loaded(short structure_bsp_index, struct structure_bsp const *structure_bsp,
	boolean first_of_map);
void structure_geometry_structure_bsp_unloaded(void);
/* the game's (scenario.c, scenario_unload): the map going, before its bsps'
copies and tags: every decode stopped and let go of, every buffer and
pointer into the bsp */
void structure_geometry_map_unloaded(void);
/* the game's (render.c, render_frame, once the ray-traced lighting is
decided for the frame): a decode ready taken, the lighting's state followed,
the frame's passes forgotten */
void structure_geometry_frame_begin(void);

/* (rasterizer_xbox_draw_primitives.c, rasterizer_dynamic_geometry_begin) a
rasterizer window begun: its dynamic triangles' indices start again, and the
passes kept are forgotten */
void structure_geometry_window_begin(void);
/* (render.c, render_window) a view drawn: a window's (window_index) screen
(kind 0), mirror (1), Spartan link feed (2) or other (3: a target other than
the screen's, the VR mode's scope), its camera; the surfaces' far levels are
chosen from it once for the view, each view with its own hysteresis */
void structure_geometry_view_begin(short window_index, short kind, struct render_camera const *camera);

/* (structure_render.c, structure_render_pass) the dynamic triangles a pass
draws, each the surface of the same place in surface_indices, kept until the
rasterizer window ends (its transparent materials are drawn later in it) */
void structure_geometry_pass_surfaces(long dynamic_triangles_index, long const *surface_indices, long surface_count);

/* (rasterizer_xbox_draw_primitives.c) a draw of dynamic triangles with a
structure material's vertices (and its lightmap vertices, or the vertices
again, second: else NULL): TRUE if the provider drew its own in their place */
boolean structure_geometry_draw(long dynamic_triangles_index, long first_triangle_index, long triangle_count,
	struct vertex_buffer const *vertex_buffer0, struct vertex_buffer const *vertex_buffer1);

#endif
