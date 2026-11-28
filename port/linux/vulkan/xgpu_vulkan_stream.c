/*
XGPU_VULKAN_STREAM.C

The Vulkan backend as the command stream's backend table (struct
host_render_backend, port/android/host/host_render_stream.h): each record's
entry, in terms of xgpu_vulkan.h's functions, called by the render thread
in the records' order. As the Metal backend's (port/macos/xgpu_metal_stream.m),
with OpenCE's OpenGL backend's ways where the two differ: the backend these
were made to draw as.

What the records name, this file keeps: the game's render targets (by its
numbers) as images, a multisampled one's attachment beside its texture,
resolved into it (before anything reads the texture); the
mirror's segments as buffers; the vertex programs, the pipelines'
definitions and the shaders made for each (SPIR-V, port/linux/src/xgpu_spirv.c);
the vertex input of the last set_vertices. A draw's pipeline is the
pipeline's fixed-function part with the attributes its vertex shader reads,
from the streams that feed them or from the inputs' values.

The shaders depend on the draw besides the pipeline's key where the device
lacks what it needs: the unnormalized shorts read as integers (no SSCALED
vertex formats) and the border colours drawn by the shader (no custom border
colours). The stages' textures are the cache's (xgpu_vulkan_textures.c);
a stage that samples the target the draw draws into samples a copy of it; a
render target sampled with its mip levels (the game's levels drawn one by
one) samples a composite of them, the levels past them made from the last.

The VR host supplies the eyes' targets and transforms, and consumes their
images for the OpenXR layers. The enhanced dynamic lights' block and cells
are the draw set's, and their glows a pass of their own; in the VR mode's
eyes, the light each bolt scatters toward each eye. The VR mode's
effects (a pipeline whose pixel key has vr_effect: xgpu_spirv.h) sample the
scene's depth (texture 2, in a pass that writes none: xgpu_vulkan_draw's
reads_depth) and their bitmap's thickness (texture 3, baked by the texture
cache), and reconstruct the world from each view's unprojection
(xgpu_vulkan_effects.h) in their uniforms.
Anti-aliasing's passes are xgpu_vulkan_post.c's, over the target's pixels as
the record names them, in its first layer.

display.hdr (docs/hdr.md): where the core's draws can read their colour
attachment (its capabilities' color_read: the desktop's), the stream says it
draws HDR. The front end's back buffer is then RGBA16F, read where it is
drawn; a draw whose tag blends in its shader has its pipeline's blending
off and reads the pixel it draws over (xgpu_spirv.c); the tone map is a
draw in the view's pass (xgpu_vulkan_post.c), the encoding the core's, for
its swapchain.
*/

#include "host.h"
#include "host_load_trace.h"
#include "host_render_stream.h"
#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_dynamic_lights_world.h"
#include "xgpu_hdr.h"
#include "xgpu_shader.h"
#include "xgpu_spirv.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_effects.h"
#include "xgpu_vulkan_loading.h"
#include "xgpu_vulkan_post.h"
#include "xgpu_vulkan_stream.h"
#include "xgpu_vulkan_textures.h"
#include "xgpu_vulkan_store.h"
#include "xgpu_geometry.h"
#include "xgpu_vulkan_meshes.h"
#include "xgpu_vulkan_rt.h"
#include "xgpu_vulkan_bake.h"
#include "xgpu_vulkan_pt.h"
#include "xgpu_vulkan_scene.h"
#include "xgpu_vulkan_upscale.h"
#include "xgpu_vulkan_terrain.h"
#include "xgpu_vulkan_water.h"
#ifdef HALO_VR
#include "host_vulkan_vr.h"
#endif

#include <SDL3/SDL.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (the occlusion's set, as the shaders read it) */
_Static_assert(XGPU_SPIRV_SET_OCCLUSION == XGPU_VULKAN_SET_OCCLUSION &&
	XGPU_SPIRV_BINDING_WORLD_SDF == XGPU_VULKAN_BINDING_WORLD_SDF &&
	XGPU_SPIRV_BINDING_WORLD_AO == XGPU_VULKAN_BINDING_WORLD_AO &&
	XGPU_SPIRV_BINDING_WORLD_SDF_TABLE == XGPU_VULKAN_BINDING_WORLD_SDF_TABLE &&
	XGPU_SPIRV_BINDING_WORLD_AO_SCENERY == XGPU_VULKAN_BINDING_WORLD_AO_SCENERY &&
	XGPU_SPIRV_BINDING_WORLD_AO_OBJECTS == XGPU_VULKAN_BINDING_WORLD_AO_OBJECTS &&
	XGPU_SPIRV_BINDING_WORLD_CASCADES == XGPU_VULKAN_BINDING_WORLD_CASCADES,
	"display.ambient_occlusion \"world\"'s bindings");

/* the mirror's segments: 4 MB of the contiguous window each */
#define MIRROR_SEGMENT_SIZE 0x400000u
#define MIRROR_SEGMENT_MAXIMUM 64
#define PROGRAM_BUCKETS 256
/* the uniforms' and constants' sizes in the ring: the draw set's ranges
(xgpu_vulkan.c draw_set_make) */
/* (2304: PRISM's overlay, material and G-buffer members past GOAT H1's dynamic_light_tint) */
#define UNIFORMS_RANGE 2304
#define CONSTANTS_RANGE (192 * 16)

_Static_assert(sizeof(struct xgpu_spirv_uniforms) <= UNIFORMS_RANGE, "the uniforms' range");
_Static_assert(XGPU_VULKAN_ADDRESS_REGION == XGPU_ADDRESS_REGION, "XGPU_ADDRESS_REGION's number");
_Static_assert(XGPU_VULKAN_ADDRESS_MSDF == XGPU_ADDRESS_MSDF, "XGPU_ADDRESS_MSDF's number");
_Static_assert(sizeof(struct xgpu_stream_dynamic_state) == sizeof(struct xgpu_vulkan_dynamic_state),
	"the dynamic state's layouts");
/* the stream's copies of the intermediate form's pieces are their bytes */
_Static_assert(sizeof(struct xgpu_vertex_instruction) == XGPU_STREAM_VERTEX_INSTRUCTION_SIZE, "vertex instruction");
_Static_assert(sizeof(struct xgpu_texture_stage) == XGPU_STREAM_TEXTURE_STAGE_SIZE, "texture stage");
_Static_assert(sizeof(struct xgpu_combiner_stage) == XGPU_STREAM_COMBINER_STAGE_SIZE, "combiner stage");
_Static_assert(sizeof(struct xgpu_final_combiner) == XGPU_STREAM_FINAL_COMBINER_SIZE, "final combiner");
_Static_assert(XGPU_VERTEX_PROGRAM_MAXIMUM == XGPU_STREAM_VERTEX_PROGRAM_MAXIMUM, "vertex program");

/* ---------- the interface's values (xgpu_backend.h) */

enum
{
	_primitive_points, _primitive_lines, _primitive_line_loop, _primitive_line_strip, _primitive_triangles,
	_primitive_triangle_strip, _primitive_triangle_fan,
};

enum
{
	_filter_none, _filter_point, _filter_linear, _filter_anisotropic,
};

enum
{
	_source_none, _source_texture, _source_target,
};

enum
{
	_vertex_none, _vertex_float1, _vertex_float2, _vertex_float3, _vertex_float4, _vertex_color,
	_vertex_short1, _vertex_short2, _vertex_short3, _vertex_short4,
	_vertex_normshort1, _vertex_normshort2, _vertex_normshort3, _vertex_normshort4,
	_vertex_byte1, _vertex_byte2, _vertex_byte3, _vertex_byte4, _vertex_packed3, _vertex_float2h,
};

enum
{
	_lighting_none, _lighting_model, _lighting_model_point, _lighting_environment, _lighting_model_split,
};

/* ---------- state */

/* every stage's texture looked at again (stream.textures_dirty) */
#define TEXTURES_ALL 15u

/* (debug.pass_times, the performance overlay) the graphics settings whose
passes are labeled by them (xgpu_vulkan_pass_owner): display.anti_aliasing
(FXAA, SMAA, MSAA's resolve), display.panini, display.ambient_occlusion's
pre-pass, and the frame's last pass (its composition, encoding, present) */
#define PASS_OWNER_FXAA "FXAA"
#define PASS_OWNER_SMAA "SMAA"
#define PASS_OWNER_MSAA_RESOLVE "MSAA RESOLVE"
#define PASS_OWNER_PANINI "PANINI"
#define PASS_OWNER_AO "AO"
#define PASS_OWNER_FINAL "FINAL PASS"
/* (the terrain overhaul's HQ layers, T1) */
#define PASS_OWNER_TERRAIN "TERRAIN"
#define PASS_OWNER_WATER "WATER"

struct stream_target
{
	struct xgpu_vulkan_image *image;
	/* its multisampled attachment (samples > 1), drawn into since it was
	last resolved into image */
	struct xgpu_vulkan_image *multisampled;
	int samples, unresolved;
	uint32_t width, height, layers;
	int depth, borrowed;
	/* its colour's XGPU_VULKAN_FORMAT_* (display.hdr's back buffer:
	RGBA16F, read where it is drawn) */
	uint8_t format;
	/* counts the draws and clears into it */
	uint32_t written;
};

/* what a pipeline's shaders are made for besides its key */
struct variant
{
	uint16_t integer_attributes;
	uint8_t border[4];
	/* (display.prism_shadows "cascaded": a caster's shadow twin) */
	uint8_t foveated, shadow;
	/* (display.lighting "ce_deferred": a G-buffer twin, an object's or the
	level's: XGPU_SPIRV_GBUFFER_*, 0 none; and drawn by its material's
	maps, the pack's or a mod's: its family's uber-shader) */
	uint8_t gbuffer, gbuffer_pack, unused[2];
};

/* the most world pipelines waiting for their shaders, and the most made a
frame (after the load: never in it) */
#define WORLD_WAITING_MOST 1024
#define WORLD_MADE_A_FRAME 2

struct stream_pipeline
{
	/* XGPU_STREAM_PIPELINE_* */
	uint8_t state;
	VkShaderModule vertex_shader, pixel_shader;
	/* the inputs its vertex shader reads */
	uint16_t inputs;
	struct variant variant;
	/* its pixel shader is a VR effect's (XGPU_SPIRV_EFFECT_*: it samples
	the scene's depth and the bitmap's thickness) */
	uint8_t effect;
	/* and a z-sprite's (xgpu_shader.h, xgpu_pixel_program_depth_stage),
	which tests the depth itself, by its fade: xgpu_spirv.c */
	uint8_t effect_tests_depth;
	/* display.hdr: its pixel shader blends in the shader, interlocked
	(interlocked): it writes its target as a storage image */
	uint8_t interlocked;
	/* the vertex constants its vertex shader reads (xgpu_spirv_module's),
	and the run of registers from the first of them to the last */
	uint64_t constants_read[3], constants_run[3];
	uint8_t constants_first, constants_end;
};

struct program_entry
{
	struct program_entry *next;
	uint64_t hash;
	void *record;
};

/* where a stream's vertices are: the mirror's segment at offset, or data
(host memory, bytes of it), copied into the ring once a submission (the
range it was copied to, for the submission uploaded) */
struct vertex_source
{
	struct xgpu_vulkan_buffer *segment;
	uint32_t offset;
	const void *data;
	uint32_t bytes;
	struct xgpu_vulkan_range range;
	uint64_t uploaded;
};

/* a render target's mip levels in one image (mip_composite_get) */
struct composite
{
	struct composite *next;
	uint32_t data, width, height, levels, layers;
	uint8_t format;
	struct xgpu_vulkan_image *image;
	uint32_t rendered_levels;
	uint32_t level_targets[XGPU_STREAM_MIP_LEVELS], level_written[XGPU_STREAM_MIP_LEVELS];
};

/* display.prism_materials: a material as MATERIAL_DEFINE gave it */
struct stream_material
{
	uint32_t flags;
	uint32_t textures[XGPU_STREAM_MATERIAL_IMAGES];
	float uniforms[XGPU_STREAM_MATERIAL_UNIFORMS][4];
};
_Static_assert(XGPU_STREAM_MATERIAL_IMAGES == XGPU_VULKAN_MATERIAL_IMAGES, "the materials' images");
_Static_assert(XGPU_STREAM_MATERIAL_UNIFORMS == XGPU_MATERIAL_UNIFORM_COUNT, "the materials' uniform");

static struct
{
	struct xgpu_vulkan_capabilities capabilities;
	unsigned char *ring;
	uint32_t ring_size;
	struct stream_target **targets;
	uint32_t target_count;
	struct xgpu_vulkan_buffer *segments[MIRROR_SEGMENT_MAXIMUM];
	/* (display.prism_rt's capture: each mirror segment's writes counted, so
	that an object's acceleration structure, kept from frame to frame, is
	made again when its vertices or indices are written: xgpu_vulkan_rt.c) */
	uint32_t segment_writes[MIRROR_SEGMENT_MAXIMUM];
	struct program_entry *programs[PROGRAM_BUCKETS], *lightings[PROGRAM_BUCKETS];
	struct stream_pipeline pipelines[XGPU_STREAM_PIPELINES];

	/* the draws' pipeline: its number and definition, its fixed-function
	part */
	uint32_t pipeline_id;
	const struct xgpu_stream_pipeline_define *definition;
	struct xgpu_vulkan_pipeline_description pipeline;

	/* the uniforms' inputs, and their upload (made again where an input
	changed or another submission reads them) */
	struct xgpu_stream_draw_uniforms uniforms;
	uint32_t uniforms_serial;
	int uniforms_set, uniforms_dirty;
	/* (the constant depth bias the uniforms were made with) */
	float depth_bias;
	/* the uniforms uploaded have the VR effects' views (effect_views: 1,
	the eyes'; 2, a flat screen's one), for
	the projection as it is; and the views, made for the projection, the
	screen conversion, the viewport, the depth range and the eyes as they
	are (effect_valid), and the conversion's uniforms they were made for */
	int uniforms_effect, effect_valid;
	float effect_unproject[4][4][4], effect_eye[4][4];
	float effect_scale[4], effect_offset[4], effect_screen_offset;
	/* (and made for a flat screen's one view: effect_views) */
	int effect_flat;
	float constants[192][4];
	/* the registers set since the constants were last uploaded, and those
	that upload has (bit n of word n / 64: c[n], from c[-96]) */
	uint64_t constants_changed[3], constants_valid[3];
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_range uniforms_range, constants_range;
	uint64_t uniforms_uploaded, constants_uploaded;
	/* the enhanced dynamic lights' tint, and the colour it is of */
	float tint[3], tint_from[4];
	int tint_valid;

	/* the stages as set, their samplers' border axes the shader draws, and
	what is bound for them (looked at again where a stage changed, a
	watched page was written, or a target drawn into is sampled): the
	stages to look at again (bits; TEXTURES_ALL) */
	struct host_render_texture_stage stages[4];
	uint8_t border[4];
	/* each stage's sampler, and the sampler and border axes it was made
	for (until the frame's end) */
	struct xgpu_stream_sampler sampler_from[4];
	uint8_t sampler_axes[4], sampler_valid[4];
	VkSampler sampler_made[4];
	unsigned int textures_dirty;
	int feedback_bound;
	uint32_t textures_serial;
	/* display.prism_textures: the texture store's epoch the stages were
	looked at with (xgpu_vulkan_store_epoch) */
	uint32_t store_epoch;
	struct xgpu_vulkan_texture textures[4];
	/* display.prism_material_overlay's, as last sent (its images looked up
	at each draw that reads them: the cache keeps those it is asked for) */
	struct xgpu_stream_material_overlay overlay;
	/* display.prism_materials: the materials defined (by id, XGPU_STREAM_
	MATERIALS + 1 of them, made at the first; flags 0: none), the one
	bound, and what its draws read of the store as last looked up (its
	images and samplers, each drawn or not yet: the uniform's [5], [6]) at
	the store's epoch */
	struct stream_material *materials;
	uint32_t material_bound;
	struct xgpu_vulkan_texture material_images[XGPU_VULKAN_MATERIAL_IMAGES];
	float material_resident[XGPU_VULKAN_MATERIAL_IMAGES];
	float material_levels;
	uint32_t material_looked, material_epoch, material_frame;
	/* the copy of a target drawn into that a draw samples: of which
	target, as of which of its draws */
	struct xgpu_vulkan_image *feedback;
	uint32_t feedback_target, feedback_written;
	/* texture 0's thickness, for the VR effects (effect_textures), and the
	stage, the watched pages' serial and the texture cache's thickness epoch
	it was looked up for (it is looked up again once any changes: the
	texture another, or read again, or the image destroyed: its texture let
	go of, which may come back for the same stage and serial) */
	struct xgpu_vulkan_image *thickness;
	int thickness_known;
	struct xgpu_stream_texture_stage thickness_stage;
	uint32_t thickness_serial, thickness_epoch;
	struct composite *composites;

	/* the vertex input: each input's attribute, the streams, the inputs'
	values; streamed data's guest addresses, copied into the ring for a
	submission at its first draw */
	struct xgpu_vulkan_attribute attributes[16];
	uint16_t strides[16];
	uint16_t integer_attributes;
	uint32_t present;
	struct vertex_source streams[16];
	float constant_attributes[16][4];

	uint32_t color, depth, samples;
	uint32_t views, base;
	int hud_group;
	uint32_t back_buffer;
	/* display.hdr: the frames are HDR (stream_hdr) */
	int hdr_active;
	int preparing, prepared;
	uint64_t prepare_pipelines;
	/* the dynamic lights' glows' shaders for 1, 2 and 4 layers
	(halo_shaders) */
	VkShaderModule halo_vertex[3], halo_pixel[3];
	int halo_failed[3];
	int trace_preparing, trace_pipeline_descriptions, trace_frames;
	struct xgpu_vulkan_statistics trace_statistics;
	struct xgpu_vulkan_texture_statistics trace_textures;
	/* (debug.load_trace: the textures made in the frames after a map's
	preparation, until these are drawn: textures it left to play) */
	struct xgpu_vulkan_texture_statistics after_textures;
	uint32_t after_frames;
	double trace_seconds[4];
	uint64_t trace_counts[4];
	uint32_t pipeline_misses;
	/* display.ambient_occlusion "world": each pipeline's definition as last
	bound, and its stand-in (0 none: PIPELINE_STAND_IN), which draws until
	its own is made (prepared only where its own cannot be); the pipelines whose
	shaders wait to be made after the load (and in which variant) */
	const struct xgpu_stream_pipeline_define *definitions[XGPU_STREAM_PIPELINES];
	uint16_t stand_ins[XGPU_STREAM_PIPELINES];
	struct
	{
		uint16_t id;
		struct variant variant;
	} world_waiting[WORLD_WAITING_MOST];
	uint32_t world_waiting_count;
	/* the debugging settings (xgpu_vulkan_stream_debug): the statistics
	logged, the folder the shader modules are written into (NULL: none) */
	int statistics;
	const char *shader_folder;
	/* display.prism_models' wide layout for a material's draws (not
	HALO_MESH_WIDE_OFF): 1 on, 2 off, 0 not read yet */
	int mesh_wide;
} stream;

/* display.ambient_occlusion "world" found once a pixel (xgpu_stream.h's
WORLD_AO_PREPASS): the pre-pass is drawing (into inputs and depth, its own
targets of the window's target's size); each pipeline's twin, made of its
definition (xgpu_stream_world_ao_twin) and its shaders when first drawn, a
few a frame, or as a map is prepared (twins: its draws are the pre-pass's
in play, XGPU_WORLD_AO_PREPASS_TWINS); the occlusion, and the pass's
shaders, sampler and pipeline's description */
#define WORLD_AO_TWINS_A_FRAME 4
static struct
{
	int active, failed, twins;
	uint32_t width, height, twins_made;
	/* (display.prism_rt: the windows' pre-passes counted, a mesh's pieces
	captured once in each) */
	uint32_t window;
	struct xgpu_vulkan_image *inputs, *depth, *pixels;
	/* the previous pass's occlusion (the history the next reprojects:
	the two in turn), and the cascades' linear sampler */
	struct xgpu_vulkan_image *history;
	VkSampler linear;
	struct xgpu_stream_pipeline_define *definitions;
	struct stream_pipeline *entries;
	/* (draw_pipeline: the twin's entry drawn with, in place of the
	pipeline's own) */
	struct stream_pipeline *drawing;
	VkShaderModule shaders[2];
	VkSampler sampler;
	struct xgpu_vulkan_pipeline_description pass;
	/* display.ambient_occlusion "ray_traced": the pass's pixel shader and
	pipeline with ray queries, where the device has them (0: none) */
	VkShaderModule rays_shader;
	struct xgpu_vulkan_pipeline_description rays;
	int rays_drawn;
} prepass;

/* display.prism_shadows "cascaded" (xgpu_stream.h's PRISM_SHADOWS): the
pass is drawing (into the moving casters' atlas, or the structure's), each
draw's shadow twin (xgpu_stream_prism_shadow_twin, its shaders made a few a
frame, never while a map is prepared) drawn once a cascade into its tile;
the atlases (resolution * cascades by resolution, the depth format), the
pass's block (its cascades' matrices) and the camera's projection undone
(the vertex constants' first four rows, inverted once as they change), the
twin drawing and its cascade's matrix (its clip space from the camera's,
column-major: the uniforms' eye_correction[0]) */
#define SHADOW_TWINS_A_FRAME 8
_Static_assert(XGPU_SPIRV_SHADOWS_CASCADES == XGPU_PRISM_SHADOWS_CASCADES_MOST &&
	XGPU_SPIRV_SHADOWS_BLOCK_VECTORS * 16 == sizeof(struct xgpu_prism_shadows_block) &&
	XGPU_VULKAN_SHADOWS_BLOCK_BYTES == sizeof(struct xgpu_prism_shadows_block) &&
	XGPU_SPIRV_SET_SHADOWS == XGPU_VULKAN_SET_SHADOWS &&
	XGPU_SPIRV_BINDING_SHADOWS_MOVING == XGPU_VULKAN_BINDING_SHADOWS_MOVING &&
	XGPU_SPIRV_BINDING_SHADOWS_MOVING_DEPTH == XGPU_VULKAN_BINDING_SHADOWS_MOVING_DEPTH &&
	XGPU_SPIRV_BINDING_SHADOWS_STRUCTURE == XGPU_VULKAN_BINDING_SHADOWS_STRUCTURE &&
	XGPU_SPIRV_BINDING_SHADOWS_BLOCK == XGPU_VULKAN_BINDING_SHADOWS_BLOCK, "display.prism_shadows' set");
static struct
{
	int active, structure, failed;
	uint32_t resolution, cascades, twins_made;
	struct xgpu_vulkan_image *atlases[2];
	struct xgpu_prism_shadows_block block;
	float camera[4][4];
	double undo[4][4];
	int undo_valid;
	struct xgpu_stream_pipeline_define *definitions;
	struct stream_pipeline *entries;
	struct stream_pipeline *drawing;
	float matrix[16];
	/* (debug.gpu_stats: the twins drawn, those not made yet and the
	receivers' draws, logged every 600 passes) */
	uint32_t passes, twins_drawn, twins_waiting, receivers, refused;
} shadow;

/* display.lighting "ce_deferred" (PRISM v4 M1's "CE light, deferred";
port/linux/game/prism_deferred.c): between GBUFFER_PHASE's base and its
resolve, the draws to the colour target it began on go to the base image
(the diffuse texture pass and the decals over it) or the additions' (the
specular and reflection passes); the resolve makes the colour target light x
base + additions (xgpu_vulkan_post_deferred_resolve). The images are the
colour target's size and format; a multisampled target is drawn as before */
static struct
{
	/* XGPU_GBUFFER_PHASE_BASE or _ADDITIONS, 0 none; the target begun on */
	uint32_t phase, color;
	struct xgpu_vulkan_image *base, *additions;
	uint32_t width, height;
	uint8_t format;
	int refused;
	/* after a resolve with a view (debug.gbuffer_view): nothing more drawn
	into the colour target this frame */
	int hold;
	/* (PRISM v4 M4) the maps' base colour put over the base this phase
	(BASE_TEXTURED): not again at the resolve */
	int albedo_over;
} deferred;

/* display.lighting "ce_deferred"'s G-buffer pass (xgpu_stream.h's
GBUFFER_BEGIN): between its begin and end, each opaque draw's G-buffer
twin (xgpu_stream_gbuffer_twin) drawn into the G-buffer's words and a depth
target of their own, the colour target's size, every other draw and clear
skipped; the material table (SCENE_MATERIAL, each material resolved at its
automatic tier as it arrives) and the draws' material and instance
(GBUFFER_DRAW), which their uniforms carry */
#define GBUFFER_MATERIALS 4096
/* SCENE_INSTANCE's ids at most (1 + MAXIMUM_OBJECTS_PER_MAP's datum index) */
#define GBUFFER_INSTANCES 2048
struct gbuffer_instance
{
	uint32_t pass, flags, node_count;
	struct xgpu_stream_scene_node nodes[XGPU_SCENE_INSTANCE_NODES];
};
struct gbuffer_material
{
	uint8_t known, family, model, flags;
	/* (the terrain overhaul, T0: CE's material type, SCENE_MATERIAL's,
	255 past a byte; its surface classes are xgpu_vulkan_terrain.c's) */
	uint8_t material_type;
	float roughness, metal, specular;
	/* (PRISM v4 M4: its maps, where a pack or a mod gives it them:
	SCENE_MATERIAL_MAPS' tier, XGPU_GBUFFER_TIER_PACK or _MOD, 0 none; its
	model (XGPU_SCENE_MAPS_MODEL_AUTO: the automatic tier's), flags, the
	texture store's ids and the numbers) */
	uint8_t maps_tier, maps_model;
	uint32_t maps_flags;
	uint32_t maps[XGPU_SCENE_MATERIAL_MAPS];
	float maps_scalars[XGPU_SCENE_MATERIAL_MAP_SCALARS];
};
static struct
{
	/* in the pass (its draws skipped, or drawn where ready: its targets
	made), and drawn for the frame */
	int active, ready, drawn;
	/* (its pass begun this frame, its words emptied: the terrain overhaul's
	water layer reads them where nothing opaque was drawn) */
	int begun;
	/* the colour target it was drawn for (the window's) */
	uint32_t color;
	struct xgpu_vulkan_image *words, *depth;
	uint32_t width, height;
	struct xgpu_stream_pipeline_define *definitions;
	struct stream_pipeline *entries;
	/* the twin drawn now (draw_pipeline's), and its kind */
	struct stream_pipeline *drawing;
	uint8_t kind;
	/* GBUFFER_DRAW's (with the level's draw's lightmap page + 1), and the
	uniforms' last made of them */
	uint32_t material, instance, flags, lightmap;
	uint32_t uniform_key[3];
	struct gbuffer_material materials[GBUFFER_MATERIALS];
	uint32_t material_count, twins, refused;
	/* the second target (motion, emissive light, distance: xgpu_stream.h's
	GBUFFER_BEGIN); SCENE_VIEW's cameras; SCENE_INSTANCE's instances, by
	their ids (1 to GBUFFER_INSTANCES), each with the frame it came in (the
	G-buffer passes counted); the motion's uniforms last made (a change
	makes the draw's uniforms again) */
	struct xgpu_vulkan_image *extras;
	struct xgpu_stream_scene_view view;
	int view_known;
	struct gbuffer_instance *instances;
	uint32_t pass_number;
	float motion[XGPU_SPIRV_GBUFFER_UNIFORMS - 2][4];
	int motion_history;
	/* port: display.lighting "pathtraced": this pass's object draws
	captured for the path tracer (xgpu_vulkan_rt_objects_only) */
	int objects;
	/* (PRISM v4 M4) the materials with maps (the pass then has the albedo
	target, its third: RGBA8, the maps' base colour, its alpha their
	occlusion, 0 where none), whether a twin of theirs drew into it this
	pass, the twin drawn now is one (its family's uber-shader), and its
	images and their residence (XGPU_SPIRV_PACK_IMAGE_* bits) */
	uint32_t pack_materials;
	struct xgpu_vulkan_image *albedo;
	int albedo_bound, albedo_drawn, pack;
	struct xgpu_vulkan_texture pack_images[XGPU_SPIRV_PACK_IMAGES];
	uint32_t pack_resident;
} gbuffer;

static double preparation_start(void)
{
	return stream.trace_preparing ? host_load_trace_clock(CLOCK_MONOTONIC) : -1.0;
}

static void preparation_end(int stage, double started)
{
	double finished;

	if (started < 0.0)
		return;
	finished = host_load_trace_clock(CLOCK_MONOTONIC);
	if (finished >= started)
	{
		stream.trace_seconds[stage] += finished - started;
		stream.trace_counts[stage]++;
	}
}

/* ---------- vertex programs and lightings, by their hash */

static struct program_entry *program_find(struct program_entry **buckets, uint64_t hash)
{
	struct program_entry *entry;

	for (entry = buckets[hash % PROGRAM_BUCKETS]; entry; entry = entry->next)
	{
		if (entry->hash == hash)
			return entry;
	}
	return NULL;
}

static void program_keep(struct program_entry **buckets, uint64_t hash, const void *record, size_t size)
{
	struct program_entry *entry = program_find(buckets, hash);
	void *copy = malloc(size);

	if (!copy)
		return;
	memcpy(copy, record, size);
	if (!entry)
	{
		entry = calloc(1, sizeof(*entry));
		if (!entry)
		{
			free(copy);
			return;
		}
		entry->hash = hash;
		entry->next = buckets[hash % PROGRAM_BUCKETS];
		buckets[hash % PROGRAM_BUCKETS] = entry;
	}
	free(entry->record);
	entry->record = copy;
}

/* ---------- targets */

static struct stream_target *target_get(uint32_t number)
{
	return number && number < stream.target_count ? stream.targets[number] : NULL;
}

static struct xgpu_vulkan_image *target_image(uint32_t number)
{
	struct stream_target *target = target_get(number);

	return target ? target->image : NULL;
}

/* a multisampled target's pixels drawn since, into its texture */
static void target_resolve(struct stream_target *target)
{
	if (!target || !target->unresolved || !target->multisampled)
		return;
	target->unresolved = 0;
	xgpu_vulkan_image_resolve(target->multisampled, target->image);
}

static void composites_forget(uint32_t number)
{
	struct composite *composite;
	uint32_t level;

	for (composite = stream.composites; composite; composite = composite->next)
	{
		for (level = 0; level < composite->rendered_levels && level < XGPU_STREAM_MIP_LEVELS; level++)
		{
			if (composite->level_targets[level] == number)
			{
				composite->rendered_levels = ~0u;
				break;
			}
		}
	}
}

static void target_forget(uint32_t number)
{
	struct stream_target *target = target_get(number);

	if (!target)
		return;
	if (!target->borrowed)
		xgpu_vulkan_image_destroy(target->image);
	xgpu_vulkan_image_destroy(target->multisampled);
	free(target);
	stream.targets[number] = NULL;
	composites_forget(number);
	if (stream.feedback_target == number)
		stream.feedback_target = 0;
	stream.textures_dirty = TEXTURES_ALL;
}

static struct xgpu_vulkan_image *target_image_make(const struct stream_target *target, int samples)
{
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = target->layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
	description.format = target->depth ? XGPU_VULKAN_FORMAT_D24S8 :
		target->format == XGPU_VULKAN_FORMAT_RGBA16F || target->format == XGPU_VULKAN_FORMAT_RGBA16 ? target->format :
		XGPU_VULKAN_FORMAT_BGRA8;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	if (description.format == XGPU_VULKAN_FORMAT_RGBA16F)
		description.usage |= XGPU_VULKAN_USAGE_INPUT;
	description.samples = (uint8_t)(samples > 1 ? samples : 0);
	description.width = target->width;
	description.height = target->height;
	description.depth_or_layers = target->layers > 1 ? target->layers : 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static void stream_target_create(void *context, const struct xgpu_stream_target_create *record)
{
	struct stream_target *target;

	(void)context;
	if (!record->target || record->target > 0xffff)
		return;
	target_forget(record->target);
	if (record->target >= stream.target_count)
	{
		uint32_t count = stream.target_count ? stream.target_count : 64;
		struct stream_target **grown;

		while (count <= record->target)
			count *= 2;
		grown = realloc(stream.targets, count * sizeof(*grown));
		if (!grown)
			return;
		memset(grown + stream.target_count, 0, (count - stream.target_count) * sizeof(*grown));
		stream.targets = grown;
		stream.target_count = count;
	}
	target = calloc(1, sizeof(*target));
	if (!target)
		return;
	target->width = record->width;
	target->height = record->height;
	target->layers = record->layers ? record->layers : 1;
	target->depth = record->depth != 0;
	target->format = record->format == XGPU_FORMAT_RGBA16F && stream.capabilities.color_read && !target->depth ?
		XGPU_VULKAN_FORMAT_RGBA16F : record->format == XGPU_FORMAT_RGBA16 && stream.capabilities.deep_sdr &&
		!target->depth ? XGPU_VULKAN_FORMAT_RGBA16 : XGPU_VULKAN_FORMAT_BGRA8;
	target->image = target_image_make(target, 0);
	if (!target->image)
	{
		free(target);
		return;
	}
	stream.targets[record->target] = target;
	stream.textures_dirty = TEXTURES_ALL;
}

struct xgpu_vulkan_image *xgpu_vulkan_stream_target(uint32_t number)
{
	struct stream_target *target = target_get(number);

	target_resolve(target);
	return target ? target->image : NULL;
}

unsigned char *xgpu_vulkan_stream_read(uint32_t number, uint32_t *width, uint32_t *height)
{
	struct stream_target *target = target_get(number);
	unsigned char *pixels;

	if (!target || target->depth)
		return NULL;
	target_resolve(target);
	*width = target->width;
	*height = target->height;
	pixels = malloc((size_t)target->width * target->height * 4);
	if (pixels && !xgpu_vulkan_read_pixels(target->image, 0, pixels, target->width * 4, 1))
	{
		free(pixels);
		pixels = NULL;
	}
	return pixels;
}

int xgpu_vulkan_stream_shot(uint32_t number, const char *path)
{
	uint32_t width, height;
	unsigned char *pixels = xgpu_vulkan_stream_read(number, &width, &height);
	SDL_Surface *surface;
	size_t pixel;
	int written;

	if (!pixels)
		return 0;
	/* (the frame's alpha is the game's scratch, not transparency) */
	for (pixel = 0; pixel < (size_t)width * height; pixel++)
		pixels[pixel * 4 + 3] = 0xff;
	surface = SDL_CreateSurfaceFrom((int)width, (int)height, SDL_PIXELFORMAT_BGRA32, pixels, (int)(width * 4));
	written = surface && SDL_SavePNG(surface, path);
	SDL_DestroySurface(surface);
	free(pixels);
	return written;
}

/* the ID buffer's target (0 none), whose image or multisampled image the
draws are looked at in */
static uint32_t ids_target;

int xgpu_vulkan_stream_ids_begin(uint32_t number, uint32_t depth)
{
	ids_target = number;
	return xgpu_vulkan_inspect_begin(depth);
}

void xgpu_vulkan_stream_ids_draw(uint32_t index)
{
	struct stream_target *target = target_get(ids_target);

	xgpu_vulkan_inspect_next(index, target ? target->image : NULL, target ? target->multisampled : NULL);
}

uint32_t *xgpu_vulkan_stream_ids_read(uint32_t number, uint32_t *width, uint32_t *height)
{
	struct stream_target *target = target_get(number);

	return target ? xgpu_vulkan_inspect_read(target->image, width, height) : NULL;
}

void xgpu_vulkan_stream_ids_end(void)
{
	ids_target = 0;
	xgpu_vulkan_inspect_end();
}

void xgpu_vulkan_stream_set_vr_target(uint32_t number, struct xgpu_vulkan_image *image)
{
	const struct xgpu_vulkan_image_description *description;
	struct stream_target *target;

	if (!image || !number)
		return;
	description = xgpu_vulkan_image_description(image);
	target = target_get(number);
	if (!target)
	{
		struct xgpu_stream_target_create record;

		memset(&record, 0, sizeof(record));
		record.target = number;
		record.width = description->width;
		record.height = description->height;
		record.layers = description->depth_or_layers;
		stream_target_create(NULL, &record);
		target = target_get(number);
	}
	if (!target)
		return;
	if (target->image != image)
	{
		if (!target->borrowed)
			xgpu_vulkan_image_destroy(target->image);
		target->image = image;
	}
	target->borrowed = 1;
	target->width = description->width;
	target->height = description->height;
	target->layers = description->type == XGPU_VULKAN_IMAGE_2D_ARRAY ? description->depth_or_layers : 1;
	target->written++;
	stream.textures_dirty = TEXTURES_ALL;
	stream.uniforms_dirty = 1;
	stream.uniforms_effect = stream.effect_valid = 0;
}

void xgpu_vulkan_stream_vr_changed(void)
{
	stream.uniforms_dirty = 1;
	stream.textures_dirty = TEXTURES_ALL;
	stream.uniforms_effect = stream.effect_valid = 0;
}

static void stream_target_delete(void *context, uint32_t target)
{
	(void)context;
	target_forget(target);
}

static void stream_target_multisample(void *context, const struct xgpu_stream_target_multisample *record)
{
	struct stream_target *target = target_get(record->target);
	int samples = record->samples > 1 ? record->samples : 0;

	(void)context;
	if (!target || target->samples == samples)
		return;
	/* (its pixels resolved first; the new attachment's are cleared: the
	front end changes it between frames, which clear the screen's targets
	before they draw) */
	target_resolve(target);
	xgpu_vulkan_image_destroy(target->multisampled);
	target->multisampled = samples ? target_image_make(target, samples) : NULL;
	target->samples = target->multisampled ? samples : 0;
	target->unresolved = 0;
}

static void stream_target_resolve(void *context, uint32_t number)
{
	(void)context;
	/* (debug.pass_times: display.anti_aliasing's MSAA, its resolve where
	it is no part of the pass before it) */
	xgpu_vulkan_pass_owner(PASS_OWNER_MSAA_RESOLVE);
	target_resolve(target_get(number));
	xgpu_vulkan_pass_owner(NULL);
}

/* the images draws go to: the targets' multisampled attachments where the
record says so */
static void targets_bind(void)
{
	struct stream_target *color = target_get(stream.color), *depth = target_get(stream.depth);
	struct xgpu_vulkan_image *color_image = color ? color->image : NULL, *depth_image = depth ? depth->image : NULL;

	/* (display.ambient_occlusion "world"'s pre-pass draws into its own) */
	if (prepass.active)
	{
		xgpu_vulkan_set_target_views(prepass.inputs, prepass.depth, 0, 1);
		return;
	}
	/* (display.prism_shadows "cascaded"'s pass into its atlases) */
	if (shadow.active)
	{
		xgpu_vulkan_set_target_views(NULL, shadow.atlases[shadow.structure], 0, 1);
		return;
	}
	/* (display.lighting "ce_deferred"'s G-buffer pass: its words and depth,
	and its albedo target where it has one) */
	if (gbuffer.active && gbuffer.ready)
	{
		xgpu_vulkan_set_target_views(gbuffer.words, gbuffer.depth, 0, 1);
		xgpu_vulkan_set_second_target(gbuffer.extras);
		xgpu_vulkan_set_third_target(gbuffer.albedo_bound ? gbuffer.albedo : NULL);
		return;
	}
	/* (display.lighting "ce_deferred"'s phases: the base or the additions in
	the colour target's place) */
	if (deferred.phase && stream.color == deferred.color && !stream.samples)
	{
		xgpu_vulkan_set_target_views(deferred.phase == XGPU_GBUFFER_PHASE_BASE ? deferred.base : deferred.additions,
			depth_image, stream.base, stream.views);
		return;
	}

	if (stream.samples)
	{
		if (color && color->multisampled)
		{
			color_image = color->multisampled;
			color->unresolved = 1;
		}
		if (depth && depth->multisampled)
		{
			depth_image = depth->multisampled;
			depth->unresolved = 1;
		}
	}
#ifdef HALO_VR
	if (stream.hud_group >= 0)
	{
		struct xgpu_vulkan_image *group = host_vulkan_vr_hud_group(stream.color, stream.hud_group);

		if (group)
			color_image = group;
	}
#endif
	xgpu_vulkan_set_target_views(color_image, depth_image, stream.base, stream.views);
}

static void prepass_prepare(void);

static void stream_set_targets(void *context, const struct xgpu_stream_set_targets *record)
{
	(void)context;
	stream.color = record->color;
	stream.depth = record->depth;
	stream.samples = record->samples;
	stream.views = record->views > 1 ? (uint32_t)record->views : 1;
	stream.base = record->views == -2 ? 1 : record->base;
	stream.hud_group = record->hud_group;
	/* (whether a stage samples the target drawn into: the stages of
	targets and images looked at again; a texture's stage is not the
	targets', and the guest sets the targets before most draws) */
	{
		int index;

		for (index = 0; index < 4; index++)
		{
			if (stream.stages[index].stage.source != _source_texture)
				stream.textures_dirty |= 1u << index;
		}
	}
	targets_bind();
	/* (display.ambient_occlusion "world"'s passes' pipelines, as the map's
	are made) */
	if (stream.preparing)
		prepass_prepare();
	/* The game's clears of some of the colour's channels are of alpha alone
	(a fog screen's, and a split screen's window's end, which the map's
	enumeration may not reach): their pipeline is made for each of the
	targets the map's draws go to, as the map loads. */
	if (stream.preparing)
		(void)xgpu_vulkan_clear_prepare(XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_ALPHA);
}

static void stream_clear(void *context, const struct xgpu_stream_clear *record)
{
	uint32_t parts = record->flags & 0xff;
	uint64_t before;

	(void)context;
	/* (none in the pre-pass, nor the sun's shadows' pass, nor
	display.lighting "ce_deferred"'s G-buffer pass; none into the window
	after the resolve drew a view) */
	if (prepass.active || shadow.active || gbuffer.active || (deferred.hold && stream.color == deferred.color))
		return;
	if (target_get(stream.color))
		target_get(stream.color)->written++;
	targets_bind();
	/* Preparation clears nothing: the enumeration's frame is not seen, and
	its draws are not drawn, so its clears were its only GPU work, each a
	pass of the whole target that a tiler loads and stores (1585 passes for
	Blood Gulch, 0.4 s of the Steam Frame's preparation). Some of the
	colour's channels are drawn, through a pipeline made now. */
	if (stream.preparing)
	{
		if ((parts & XGPU_VULKAN_CLEAR_COLOR) && (parts & XGPU_VULKAN_CLEAR_CHANNELS) != XGPU_VULKAN_CLEAR_CHANNELS)
			(void)xgpu_vulkan_clear_prepare(parts);
		return;
	}
	before = xgpu_vulkan_pipeline_count();
	xgpu_vulkan_clear((const int32_t (*)[4])record->rectangles, record->count, parts, record->color, record->depth,
		record->stencil);
	if (!stream.preparing && stream.prepared && xgpu_vulkan_pipeline_count() != before)
	{
		stream.pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: a clear of channels %x, views %u, "
			"samples %u, total %u", (unsigned)(parts & XGPU_VULKAN_CLEAR_CHANNELS), (unsigned)stream.views,
			(unsigned)stream.samples, stream.pipeline_misses);
	}
}

static void stream_clear_target(void *context, const struct xgpu_stream_clear_target *record)
{
	struct stream_target *target = target_get(record->target);
	int32_t whole[1][4];

	(void)context;
	if (!target || prepass.active || shadow.active || gbuffer.active)
		return;
	target->written++;
	/* (not while preparing, as stream_clear) */
	if (stream.preparing)
		return;
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)target->width;
	whole[0][3] = (int32_t)target->height;
	xgpu_vulkan_set_targets(target->image, NULL, 0);
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, record->color,
		1.0f, 0);
	targets_bind();
}

static int stream_read_target(void *context, const struct xgpu_stream_read_target *record)
{
	struct stream_target *target = target_get(record->target);

	(void)context;
	if (!target || target->depth || !record->pixels || (uint64_t)target->width * target->height * 4 > record->size)
		return 0;
	target_resolve(target);
	return xgpu_vulkan_read_pixels(target->image, record->layer > 0 ? (uint32_t)record->layer : 0,
		host_pointer(record->pixels), target->width * 4, record->tone_map != 0);
}

/* ---------- textures */

/* the axes (bit 0 u, 1 v, 2 w) whose border colour the shader draws: none
where the device's samplers have any colour; else every axis addressed by
the border, whatever its colour (the uniforms'), so that the pipeline is the
same for every colour: a draw's is the stage's as the draw before left it
where the game's code sets none, and a pipeline told apart by it (the
device's own colours drawn by the sampler, the others by the shader) was
made as the map was prepared for one colour and missed in play for another
(xgpu_metal_pipeline.m's xgpu_metal_border_axes) */
static uint8_t border_axes(const struct xgpu_stream_sampler *sampler)
{
	uint8_t axes = 0;
	int axis;

	/* (a region of a 2D texture: its border on u and v, the shader's
	whatever the sampler can do) */
	if (sampler->address[0] == XGPU_VULKAN_ADDRESS_REGION)
		return 3 | XGPU_BORDER_REGION;
	/* (the high-res text's distance fields: the shader's, whatever the
	sampler can do) */
	if (sampler->address[2] == XGPU_VULKAN_ADDRESS_MSDF)
		return XGPU_BORDER_MSDF;
	/* (a ground shader's detail map under the terrain's HQ layers, which the
	game marks by a border colour its wrapped addressing never shows: the
	shader's near fade, xgpu_shader.h) */
	if (sampler->border_color == XGPU_TERRAIN_FADE_BORDER_COLOR && sampler->address[0] == XGPU_VULKAN_ADDRESS_WRAP &&
		sampler->address[1] == XGPU_VULKAN_ADDRESS_WRAP)
		return XGPU_BORDER_TERRAIN_FADE;
	if (stream.capabilities.custom_border_colors)
		return 0;
	for (axis = 0; axis < 3; axis++)
	{
		if (sampler->address[axis] == XGPU_VULKAN_ADDRESS_BORDER)
			axes |= (uint8_t)(1u << axis);
	}
	return axes;
}

/* the sampler the record describes; axes: those whose border the shader
draws, clamped to the edge here; min_lod and max_lod (the texture store's,
max_lod 0: none) the levels sampled, else the record's first */
static VkSampler sampler_get_levels(const struct xgpu_stream_sampler *from, uint8_t axes, float min_lod, float max_lod)
{
	struct xgpu_vulkan_sampler_description to;
	int axis;

	memset(&to, 0, sizeof(to));
	to.minify = from->minify == _filter_point ? XGPU_VULKAN_FILTER_POINT : XGPU_VULKAN_FILTER_LINEAR;
	to.magnify = from->magnify == _filter_point ? XGPU_VULKAN_FILTER_POINT : XGPU_VULKAN_FILTER_LINEAR;
	to.mip = from->mip == _filter_none ? XGPU_VULKAN_MIP_NONE : from->mip == _filter_point ? XGPU_VULKAN_MIP_POINT :
		XGPU_VULKAN_MIP_LINEAR;
	for (axis = 0; axis < 3; axis++)
		to.address[axis] = (axes & (1u << axis)) ? XGPU_VULKAN_ADDRESS_CLAMP : from->address[axis];
	to.anisotropy = (uint8_t)(from->minify == _filter_anisotropic && from->anisotropy > 1 ?
		(from->anisotropy > 16 ? 16 : from->anisotropy) : 1);
	to.lod_bias = from->lod_bias;
	to.min_lod = max_lod > 0.0f ? min_lod : (float)from->first_level;
	to.max_lod = max_lod;
	to.border_color = from->border_color;
	return xgpu_vulkan_sampler(&to);
}

static VkSampler sampler_get(const struct xgpu_stream_sampler *from, uint8_t axes)
{
	return sampler_get_levels(from, axes, 0.0f, 0.0f);
}

/* the image's level a store view is drawn from as its most detailed: its
shown level (the fade's, xgpu_texture_store.h) where that is above
min_lod, no more than last; rounded up to a whole level once the device's
samplers are many (each step of a fade is a sampler of its own) */
static float store_shown(const struct xgpu_texture_store_view *view, float min_lod, uint32_t last)
{
	float shown = view->shown - (float)view->top;

	if (shown > min_lod)
	{
		if (shown != (float)(uint32_t)shown && !xgpu_vulkan_sampler_room())
			shown = (float)((uint32_t)shown + 1u);
		min_lod = shown;
	}
	if (min_lod > (float)last)
		min_lod = (float)last;
	return min_lod;
}

/* display.prism_textures: a stage of an Xbox texture with a store id whose
replacement is usable, and whose stage is the stock bitmap's it was made
for (its size and kind: the texture cache may have put another bitmap at
its header since), drawn with the replacement: its image, and a sampler of
the levels that stand for the stock's (an image's level j + scale is the
stock's level j, its levels above the stock's first sampled only where the
game samples its first: MAXMIPLEVEL 0) that are resident; 1 if it is */
static int store_bind(const struct host_render_texture_stage *source, struct xgpu_vulkan_texture *texture, uint8_t axes)
{
	const struct xgpu_stream_texture_stage *stage = &source->stage;
	struct xgpu_texture_store_view view;
	struct xgpu_texture_description description;
	uint32_t resident, first, last, stock_levels;
	float min_lod, max_lod;

	if (!source->store || !xgpu_vulkan_store_use(source->store, &view))
		return 0;
	xgpu_texture_describe(stage->resource_format, stage->resource_size, &description);
	if (description.width != view.stock.width || description.height != view.stock.height ||
		(description.cube_map != 0) != (view.cube != 0) || description.depth > 1 || description.linear)
		return 0;
	resident = view.resident - view.top;
	first = stage->sampler.first_level ? stage->sampler.first_level + view.scale : 0;
	first = first > view.top ? first - view.top : 0;
	if (first < resident)
		first = resident;
	stock_levels = description.levels ? (uint32_t)description.levels : 1;
	last = stock_levels - 1 + view.scale;
	last = last > view.top ? last - view.top : 0;
	if (last >= view.levels - view.top)
		last = view.levels - view.top - 1;
	if (last < first)
		last = first;
	min_lod = (float)first;
	/* (display.prism_texture_fade: the level shown, blended toward the
	resident one as it came in; whole levels where the samplers are many) */
	min_lod = store_shown(&view, min_lod, last);
	/* (max_lod 0 is none: a level's 0 is a thousandth past it) */
	max_lod = (float)last + 0.001f;
	if (stage->sampler.mip == _filter_none)
	{
		/* (a stage the game samples without mip levels samples the stock's
		first level alone: the replacement's levels from the resident one
		down to the one of the stock's size, mipmapped between them, so that
		minified it looks as the stock does, not as a 4096-texel image
		sampled without levels) */
		struct xgpu_stream_sampler sampler = stage->sampler;
		uint32_t stock_first = view.scale > view.top ? view.scale - view.top : 0;

		if (stock_first < first)
			stock_first = first;
		sampler.mip = stage->sampler.minify == _filter_point ? _filter_point : _filter_linear;
		texture->image = view.image;
		texture->sampler = sampler_get_levels(&sampler, axes, min_lod, (float)stock_first + 0.001f);
		return 1;
	}
	texture->image = view.image;
	texture->sampler = sampler_get_levels(&stage->sampler, axes, min_lod, max_lod);
	return 1;
}

/* a stage of a palettized Xbox texture, whose palette's colours are read as
its texture is looked for (xgpu_vulkan_textures.c): a palette is not
watched, so such a stage is looked at again whenever the stages are set,
as every stage was */
static int stage_palettized(const struct xgpu_stream_texture_stage *stage)
{
	return stage->source == _source_texture && stage->palette &&
		((stage->resource_format & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == 0x0b;
}

static void stream_set_textures(void *context, const struct host_render_texture_stage stages[4])
{
	int index;

	(void)context;
	xgpu_vulkan_meshes_state_changed();
	for (index = 0; index < 4; index++)
	{
		const struct xgpu_stream_texture_stage *stage = &stages[index].stage;

		/* (only the stages that changed are looked at again, and copied: the
		guest sends all four when any changes, and a draw's textures were a
		noticeable part of the render thread's time on a headset) */
		if (!memcmp(&stream.stages[index], &stages[index], sizeof(stages[index])))
		{
			if (stage_palettized(stage))
				stream.textures_dirty |= 1u << index;
			continue;
		}
		if (memcmp(&stream.stages[index].stage.sampler, &stage->sampler, sizeof(stage->sampler)))
			stream.uniforms_dirty = 1;
		stream.textures_dirty |= 1u << index;
		stream.stages[index] = stages[index];
		/* (the shader draws the border of a 2D or 3D texture's sampler) */
		stream.border[index] = stage->source != _source_none && stage->sampler_type != _xgpu_sampler_cube &&
			stage->sampler_type != _xgpu_sampler_2d_layered ? border_axes(&stage->sampler) : 0;
	}
}

/* a copy of a target the draw draws into, which it samples (Vulkan cannot
sample an attachment of the pass): copied again once the target has been
drawn into since */
static struct xgpu_vulkan_image *feedback_copy(uint32_t number, struct stream_target *target)
{
	const struct xgpu_vulkan_image_description *description;
	const struct xgpu_vulkan_image_description *source = xgpu_vulkan_image_description(target->image);

	if (target->depth)
		return target->image;
	description = stream.feedback ? xgpu_vulkan_image_description(stream.feedback) : NULL;
	if (!description || description->width != target->width || description->height != target->height ||
		description->depth_or_layers != target->layers || description->format != source->format)
	{
		struct xgpu_vulkan_image_description made;

		xgpu_vulkan_image_destroy(stream.feedback);
		memset(&made, 0, sizeof(made));
		made.type = target->layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
		made.format = source->format;
		made.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		made.width = target->width;
		made.height = target->height;
		made.depth_or_layers = target->layers;
		made.levels = 1;
		stream.feedback = xgpu_vulkan_image_create(&made);
		stream.feedback_target = 0;
	}
	if (stream.feedback && (stream.feedback_target != number || stream.feedback_written != target->written))
	{
		uint32_t layer;

		for (layer = 0; layer < target->layers; layer++)
			xgpu_vulkan_image_copy(target->image, 0, layer, stream.feedback, 0, layer);
		stream.feedback_target = number;
		stream.feedback_written = target->written;
	}
	return stream.feedback ? stream.feedback : target->image;
}

/* a render target sampled with its mip levels: its levels' targets copied
into an image of them all, the levels past them made from the last; copied
again only once a level's target has been drawn into since */
static struct xgpu_vulkan_image *composite_get(const struct host_render_texture_stage *source)
{
	const struct xgpu_stream_texture_stage *stage = &source->stage;
	struct composite *composite;
	uint32_t level, rendered = stage->rendered_levels, levels = stage->levels;
	struct stream_target *base = target_get(stage->target);
	uint32_t layers = base ? base->layers : 1;
	uint8_t format = base ? xgpu_vulkan_image_description(base->image)->format : XGPU_VULKAN_FORMAT_BGRA8;
	int changed;

	if (levels > XGPU_STREAM_MIP_LEVELS)
		levels = XGPU_STREAM_MIP_LEVELS;
	if (rendered > levels)
		rendered = levels;
	for (composite = stream.composites; composite; composite = composite->next)
	{
		if (composite->data == stage->data && composite->width == stage->width && composite->height == stage->height &&
			composite->levels == levels && composite->layers == layers && composite->format == format)
			break;
	}
	if (!composite)
	{
		struct xgpu_vulkan_image_description made;

		composite = calloc(1, sizeof(*composite));
		if (!composite)
			return NULL;
		composite->data = stage->data;
		composite->width = stage->width;
		composite->height = stage->height;
		composite->levels = levels;
		composite->layers = layers;
		composite->format = format;
		memset(&made, 0, sizeof(made));
		made.type = layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
		made.format = format;
		made.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		made.width = stage->width;
		made.height = stage->height;
		made.depth_or_layers = layers;
		made.levels = levels ? levels : 1;
		composite->image = xgpu_vulkan_image_create(&made);
		composite->rendered_levels = ~0u;
		composite->next = stream.composites;
		stream.composites = composite;
	}
	if (!composite->image)
		return NULL;
	changed = rendered != composite->rendered_levels;
	for (level = 0; level < rendered && !changed; level++)
	{
		changed = source->levels[level].target != composite->level_targets[level] ||
			source->levels[level].written != composite->level_written[level];
	}
	if (!changed)
		return composite->image;
	composite->rendered_levels = rendered;
	for (level = 0; level < rendered; level++)
	{
		struct stream_target *target = target_get(source->levels[level].target);

		composite->level_targets[level] = source->levels[level].target;
		composite->level_written[level] = source->levels[level].written;
		if (!target)
			continue;
		target_resolve(target);
		{
			uint32_t layer;

			for (layer = 0; layer < target->layers && layer < layers; layer++)
				xgpu_vulkan_image_copy(target->image, 0, layer, composite->image, level, layer);
		}
	}
	/* levels the game did not render come from the ones it did */
	if (rendered < composite->levels)
		xgpu_vulkan_image_make_levels(composite->image, rendered ? rendered : 1);
	return composite->image;
}

/* display.prism_material_overlay: the uniform and images of the draws that
follow whose pixel program has it */
static void stream_material_overlay(void *context, const struct xgpu_stream_material_overlay *record)
{
	(void)context;
	xgpu_vulkan_meshes_state_changed();
	if (memcmp(stream.overlay.uniforms, record->uniforms, sizeof(stream.overlay.uniforms)))
		stream.uniforms_dirty = 1;
	stream.overlay = *record;
}

/* ---------- display.prism_materials (xgpu.h's "PBR materials") */

static void stream_material_define(void *context, const struct xgpu_stream_material_define *record)
{
	struct stream_material *material;

	(void)context;
	if (!record->id)
	{
		/* (every material forgotten) */
		free(stream.materials);
		stream.materials = NULL;
		stream.material_looked = 0;
		stream.uniforms_dirty = 1;
		return;
	}
	if (!stream.materials)
	{
		stream.materials = calloc(XGPU_STREAM_MATERIALS + 1, sizeof(*stream.materials));
		if (!stream.materials)
			return;
	}
	material = &stream.materials[record->id];
	material->flags = record->flags;
	memcpy(material->textures, record->textures, sizeof(material->textures));
	memcpy(material->uniforms, record->uniforms, sizeof(material->uniforms));
	if (record->id == stream.material_bound)
	{
		stream.material_looked = 0;
		stream.uniforms_dirty = 1;
	}
}

static void stream_material_bind(void *context, uint32_t id)
{
	(void)context;
	if (id != stream.material_bound)
	{
		stream.material_bound = id;
		stream.material_looked = 0;
		stream.uniforms_dirty = 1;
	}
}

/* the bound material's images (a draw that reads them, each frame it is
drawn: the store streams and keeps what is drawn): its store entries that
are usable, with a sampler of their resident levels, repeating, trilinear
and anisotropic; the others none (the shader's fallback: the uniform says
which, its [5] and [6], marked dirty where that changed) */
static void material_resolve(void)
{
	const struct stream_material *material = stream.materials && stream.material_bound ?
		&stream.materials[stream.material_bound] : NULL;
	const struct xgpu_vulkan_texture *cube = &stream.textures[3];
	float resident[XGPU_VULKAN_MATERIAL_IMAGES];
	float levels = cube->image ? (float)(xgpu_vulkan_image_description(cube->image)->levels - 1) : 0.0f;
	uint32_t epoch = xgpu_vulkan_store_epoch();
	int index;

	/* (the reflection cube's least detailed level, as each draw has it: the
	uniform's [6].z) */
	if (levels != stream.material_levels)
	{
		stream.material_levels = levels;
		stream.uniforms_dirty = 1;
	}
	/* (once a frame, or as the bound material or the store changes) */
	if (stream.material_looked == stream.material_frame + 1 && stream.material_epoch == epoch)
		return;
	stream.material_looked = stream.material_frame + 1;
	stream.material_epoch = epoch;
	memset(stream.material_images, 0, sizeof(stream.material_images));
	for (index = 0; index < XGPU_VULKAN_MATERIAL_IMAGES; index++)
	{
		struct xgpu_texture_store_view view;

		resident[index] = 0.0f;
		stream.material_images[index].kind = XGPU_VULKAN_IMAGE_2D;
		if (!material || !material->textures[index] || !xgpu_vulkan_store_use(material->textures[index], &view) ||
			view.cube || view.top >= view.levels)
			continue;
		{
			struct xgpu_stream_sampler sampler;
			uint32_t first = view.resident > view.top ? view.resident - view.top : 0;
			float shown = store_shown(&view, (float)first, view.levels - view.top - 1);

			memset(&sampler, 0, sizeof(sampler));
			sampler.minify = _filter_anisotropic;
			sampler.magnify = _filter_linear;
			sampler.mip = _filter_linear;
			sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
			sampler.anisotropy = stream.capabilities.anisotropy > 16 ? 16 : stream.capabilities.anisotropy;
			stream.material_images[index].image = view.image;
			stream.material_images[index].sampler = sampler_get_levels(&sampler, 0, shown,
				(float)(view.levels - view.top - 1) + 0.001f);
			resident[index] = 1.0f;
		}
	}
	if (memcmp(resident, stream.material_resident, sizeof(resident)))
	{
		memcpy(stream.material_resident, resident, sizeof(resident));
		stream.uniforms_dirty = 1;
	}
}

/* ...its uniform, as xgpu.h's "PBR materials" has it: the definition's, what
is resident, and the reflection cube's least detailed level (texture 3's,
as material_resolve found it) */
static void material_uniforms(float uniforms[XGPU_MATERIAL_UNIFORM_COUNT][4])
{
	const struct stream_material *material = stream.materials && stream.material_bound ?
		&stream.materials[stream.material_bound] : NULL;
	int index;

	memset(uniforms, 0, XGPU_MATERIAL_UNIFORM_COUNT * sizeof(uniforms[0]));
	if (material)
		memcpy(uniforms, material->uniforms, XGPU_MATERIAL_UNIFORM_COUNT * sizeof(uniforms[0]));
	else
	{
		/* (no material: its fallbacks, CE's masks kept) */
		uniforms[0][0] = uniforms[0][1] = uniforms[0][2] = 1.0f;
		uniforms[2][0] = 1.0f;
		uniforms[2][3] = 1.0f;
		uniforms[3][2] = 0.04f;
		uniforms[7][0] = uniforms[7][1] = uniforms[7][2] = uniforms[7][3] = 1.0f;
	}
	for (index = 0; index < 4; index++)
		uniforms[5][index] = stream.material_resident[index];
	uniforms[6][0] = stream.material_resident[XGPU_MATERIAL_IMAGE_CLEARCOAT];
	uniforms[6][1] = stream.material_resident[XGPU_MATERIAL_IMAGE_DETAIL];
	uniforms[6][2] = stream.material_levels;
}

/* ...its images and samplers, for a draw that reads them (a stand-in where
one is missing: the overlay's tiles of nothing, all 0.5, are not drawn
then, as mod_materials.c arms none before they are made) */
static void overlay_bind(struct xgpu_vulkan_texture overlay[XGPU_VULKAN_OVERLAY_IMAGES])
{
	int index;

	memset(overlay, 0, XGPU_VULKAN_OVERLAY_IMAGES * sizeof(overlay[0]));
	for (index = 0; index < XGPU_VULKAN_OVERLAY_IMAGES; index++)
	{
		const struct xgpu_stream_texture_stage *stage = &stream.overlay.stages[index];

		overlay[index].kind = XGPU_VULKAN_IMAGE_2D;
		if (stage->source != XGPU_STREAM_SOURCE_IMAGE)
			continue;
		overlay[index].sampler = sampler_get(&stage->sampler, 0);
		overlay[index].image = xgpu_vulkan_textures_get(stage);
		if (overlay[index].image && xgpu_vulkan_image_description(overlay[index].image)->type != XGPU_VULKAN_IMAGE_2D)
			overlay[index].image = NULL;
	}
}

/* the stages' images and samplers for a draw */
static void textures_bind(void)
{
	uint32_t serial = host_memory_watch_serial();
	unsigned int dirty = stream.textures_dirty;
	int index;

	/* (a watched page written: any texture may be read again; a target
	drawn into sampled: its copy is checked at each draw. Otherwise the
	stages that did not change keep what they have: each stage's image
	and sampler are its own stage's alone, and the targets' changes mark
	them all) */
	if (serial != stream.textures_serial || stream.feedback_bound || xgpu_vulkan_store_epoch() != stream.store_epoch)
		dirty = TEXTURES_ALL;
	if (!dirty)
		return;
	stream.textures_dirty = 0;
	stream.textures_serial = serial;
	stream.store_epoch = xgpu_vulkan_store_epoch();
	stream.feedback_bound = 0;
	for (index = 0; index < 4; index++)
	{
		const struct host_render_texture_stage *source = &stream.stages[index];
		const struct xgpu_stream_texture_stage *stage = &source->stage;
		struct xgpu_vulkan_texture *texture = &stream.textures[index];

		if (!(dirty & (1u << index)))
			continue;
		texture->image = NULL;
		texture->kind = stage->sampler_type == _xgpu_sampler_3d ? XGPU_VULKAN_IMAGE_3D :
			stage->sampler_type == _xgpu_sampler_cube ? XGPU_VULKAN_IMAGE_CUBE :
			stage->sampler_type == _xgpu_sampler_2d_layered ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
		/* (the sampler kept while its stage's is the same: most changes of
		a stage are of its texture) */
		if (stage->source == _source_none)
		{
			texture->sampler = VK_NULL_HANDLE;
		}
		else if (stream.sampler_valid[index] && stream.sampler_axes[index] == stream.border[index] &&
			!memcmp(&stream.sampler_from[index], &stage->sampler, sizeof(stage->sampler)))
		{
			texture->sampler = stream.sampler_made[index];
		}
		else
		{
			texture->sampler = sampler_get(&stage->sampler, stream.border[index]);
			memcpy(&stream.sampler_from[index], &stage->sampler, sizeof(stage->sampler));
			stream.sampler_axes[index] = stream.border[index];
			stream.sampler_made[index] = texture->sampler;
			stream.sampler_valid[index] = 1;
		}
		if (stage->source == _source_target)
		{
			struct stream_target *target = target_get(stage->target);

			if (!target)
				continue;
			target_resolve(target);
			if (stage->levels)
			{
				texture->image = composite_get(source);
			}
			else if (stage->drawn && stage->drawn == stage->target && stage->target == stream.color)
			{
				/* (drawn into by this draw: its copy, checked at each draw) */
				texture->image = feedback_copy(stage->target, target);
				stream.feedback_bound = 1;
			}
			else
			{
				texture->image = target->image;
			}
		}
		else if (stage->source == _source_texture && source->store && store_bind(source, texture, stream.border[index]))
		{
			/* (display.prism_textures: the replacement, the stock texture not
			looked for) */
		}
		else if (stage->source == _source_texture || stage->source == XGPU_STREAM_SOURCE_IMAGE)
		{
			texture->image = xgpu_vulkan_textures_get(stage);
		}
		/* (an image of another kind than the shader samples: none) */
		if (texture->image)
		{
			const struct xgpu_vulkan_image_description *description = xgpu_vulkan_image_description(texture->image);
			uint8_t kind = description->type;

			if (kind != texture->kind && !(kind == XGPU_VULKAN_IMAGE_2D_ARRAY && texture->kind == XGPU_VULKAN_IMAGE_2D))
				texture->image = NULL;
		}
	}
	/* (the images' uploads may have ended the targets' pass) */
	targets_bind();
}

/* ---------- pipelines */

/* the per-pixel lighting's lights' registers (xgpu_backend.h's
XGPU_MODEL_LIGHT_REGISTER: c[-82], c[-79] to c[-69], c[-57]) */
#define MODEL_LIGHT_FIRST (96 - 82)
#define MODEL_LIGHT_LAST (96 - 69)
#define MODEL_LIGHT_OWN_LIGHTS (96 - 57)
/* the screen conversion's registers (c[-38], c[-37]) */
#define SCREEN_CONVERSION (96 - 38)

/* bits first to end - 1 of a mask of the 192 registers */
static void registers_mask(uint32_t first, uint32_t end, uint64_t mask[3])
{
	int word;

	for (word = 0; word < 3; word++)
	{
		uint32_t low = first > (uint32_t)word * 64 ? first - (uint32_t)word * 64 : 0;
		uint32_t high = end < (uint32_t)word * 64 + 64 ? (end > (uint32_t)word * 64 ? end - (uint32_t)word * 64 : 0) : 64;

		mask[word] = low >= high ? 0 : (high - low == 64 ? ~(uint64_t)0 : (((uint64_t)1 << (high - low)) - 1) << low);
	}
}

static void stream_set_constants(void *context, const struct xgpu_stream_constants *record)
{
	uint32_t count = record->count;
	uint64_t changed[3];

	(void)context;
	if (record->first >= 192)
		return;
	if (count > 192 - record->first)
		count = 192 - record->first;
	if (!memcmp(stream.constants[record->first], record->values, (size_t)count * sizeof(stream.constants[0])))
		return;
	memcpy(stream.constants[record->first], record->values, (size_t)count * sizeof(stream.constants[0]));
	/* (uploaded again for the draws that read them) */
	registers_mask(record->first, record->first + count, changed);
	stream.constants_changed[0] |= changed[0];
	stream.constants_changed[1] |= changed[1];
	stream.constants_changed[2] |= changed[2];
	xgpu_vulkan_meshes_state_changed();
	/* (the world's projection or the screen conversion: the effects' views) */
	if (record->first < 4 || (record->first <= SCREEN_CONVERSION + 1 && record->first + count > SCREEN_CONVERSION))
		stream.uniforms_effect = stream.effect_valid = 0;
	if ((record->first <= MODEL_LIGHT_LAST && record->first + count > MODEL_LIGHT_FIRST) ||
		(record->first <= MODEL_LIGHT_OWN_LIGHTS && record->first + count > MODEL_LIGHT_OWN_LIGHTS))
		stream.uniforms_dirty = 1;
}

static void stream_vertex_program(void *context, const struct xgpu_stream_vertex_program *record)
{
	uint64_t hash = record->hash[0] | ((uint64_t)record->hash[1] << 32);

	(void)context;
	program_keep(stream.programs, hash, record, XGPU_STREAM_HEADER_SIZE(record->header));
}

static void stream_vertex_lighting(void *context, const struct xgpu_stream_vertex_lighting *record)
{
	uint64_t hash = record->hash[0] | ((uint64_t)record->hash[1] << 32);

	(void)context;
	program_keep(stream.lightings, hash, record, sizeof(*record));
}

static void stream_pipeline_define(void *context, const struct xgpu_stream_pipeline_define *record)
{
	(void)context;
	/* (a number defined again is another pipeline) */
	if (record->id && record->id < XGPU_STREAM_PIPELINES)
	{
		stream.pipelines[record->id].state = XGPU_STREAM_PIPELINE_UNKNOWN;
		stream.stand_ins[record->id] = 0;
	}
	if (record->id == stream.pipeline_id)
		stream.pipeline_id = 0;
}

/* ---------- the shaders (SPIR-V, xgpu_spirv.c)

The stream sends the vertex programs and pixel programs as the guest's
structures' bytes (xgpu_stream.h): they become the host's structures
(xgpu_shader.h, whose unsigned longs are 8 bytes here) field by field. */

static void vertex_program_convert(const struct xgpu_stream_vertex_program *record, struct xgpu_vertex_program *program)
{
	uint32_t count = record->instruction_count;

	memset(program, 0, sizeof(*program));
	if (count > XGPU_VERTEX_PROGRAM_MAXIMUM)
		count = XGPU_VERTEX_PROGRAM_MAXIMUM;
	program->instruction_count = count;
	memcpy(program->instructions, record->instructions, (size_t)count * sizeof(program->instructions[0]));
	program->hash = record->hash[0] | ((unsigned long long)record->hash[1] << 32);
	program->projects = (unsigned char)(record->projects != 0);
}

static void vertex_lighting_convert(const struct xgpu_stream_vertex_lighting *record,
	struct nv2a_vertex_lighting *lighting)
{
	memset(lighting, 0, sizeof(*lighting));
	if (!record)
		return;
	lighting->lights = record->lights;
	lighting->normal_instruction = record->normal_instruction;
	lighting->normal_register = record->normal_register;
	lighting->position_instruction = record->position_instruction;
	lighting->position_register = record->position_register;
	lighting->world_found = record->world_found != 0;
	lighting->world_instruction = record->world_instruction;
	lighting->world_register = record->world_register;
}

static void pixel_program_convert(const struct xgpu_stream_pixel_program *wire, struct xgpu_pixel_program *program)
{
	memset(program, 0, sizeof(*program));
	memcpy(program->stages, wire->stages, sizeof(program->stages));
	program->combiner_count = wire->combiner_count <= 8 ? wire->combiner_count : 8;
	memcpy(program->combiners, wire->combiners, sizeof(program->combiners));
	program->mux_msb = wire->mux_msb;
	memcpy(&program->final, wire->final, sizeof(program->final));
	program->fog = wire->fog;
	program->fog_mode = wire->fog_mode;
	program->alpha_test = wire->alpha_test;
	program->alpha_test_samples = wire->alpha_test_samples;
	program->count_samples = wire->count_samples;
	program->coverage_alpha = wire->coverage_alpha;
	program->point_threshold = wire->point_threshold;
	program->per_pixel_lighting = wire->per_pixel_lighting;
	program->dynamic_lights = wire->dynamic_lights;
	program->multiview = wire->multiview;
	program->source_blend = wire->source_blend;
	program->ambient_occlusion = wire->ambient_occlusion;
	program->hdr = wire->hdr;
	program->material_overlay = wire->material_overlay;
	program->lightmap_filter = wire->lightmap_filter;
	program->prism_lighting = wire->prism_lighting;
}

/* debug.gpu_dump_shaders (HALO_VULKAN_SHADERS) writes each module into its
folder as it is made */
static void shader_dump(const char *name, const struct xgpu_spirv_module *module)
{
	char path[1024];
	FILE *file;

	if (!stream.shader_folder)
		return;
	snprintf(path, sizeof(path), "%s/%s.spv", stream.shader_folder, name);
	if ((file = fopen(path, "wb")) != NULL)
	{
		fwrite(module->words, 4, module->count, file);
		fclose(file);
	}
}

static uint32_t bytes_hash(const void *data, size_t size)
{
	const unsigned char *bytes = data;
	uint32_t hash = 2166136261u;
	size_t index;

	for (index = 0; index < size; index++)
		hash = (hash ^ bytes[index]) * 16777619u;
	return hash;
}

/* how a VR effect fades under its pipeline's blend (XGPU_SPIRV_FADE_*): to
its blend's nothing, which leaves the target as it is. The effects' blends
(rasterizer_xbox.c's framebuffer blend functions): alpha blend, multiply,
double multiply, add, subtract, min, max, alpha-multiply add. */
static int effect_fade(const struct xgpu_stream_pipeline_key *key)
{
	if (!key->blend)
		return XGPU_SPIRV_FADE_NONE;
	switch (key->blend_operation)
	{
	case XGPU_BLEND_MIN:
		return XGPU_SPIRV_FADE_TO_WHITE;
	case XGPU_BLEND_MAX:
	case XGPU_BLEND_REVERSE_SUBTRACT:
		return XGPU_SPIRV_FADE_COLOR;
	case XGPU_BLEND_ADD:
		break;
	default:
		return XGPU_SPIRV_FADE_NONE;
	}
	if (key->blend_source == XGPU_BLEND_SOURCE_ALPHA &&
		(key->blend_destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA || key->blend_destination == XGPU_BLEND_ONE))
		return XGPU_SPIRV_FADE_ALPHA;
	if (key->blend_source == XGPU_BLEND_ONE && key->blend_destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
		return XGPU_SPIRV_FADE_COLOR_ALPHA;
	if (key->blend_destination == XGPU_BLEND_ONE)
		return XGPU_SPIRV_FADE_COLOR;
	if ((key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_ZERO) ||
		(key->blend_source == XGPU_BLEND_ZERO && key->blend_destination == XGPU_BLEND_SOURCE_COLOR))
		return XGPU_SPIRV_FADE_TO_WHITE;
	if (key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_SOURCE_COLOR)
		return XGPU_SPIRV_FADE_TO_GREY;
	return XGPU_SPIRV_FADE_NONE;
}

/* the shaders' debugging switches (HALO_GPU_DEBUG_T0, _FLAT), each read once
(the render thread's; Windows's getenv locks and scans the environment);
-1 until read */
static int debug_texture0 = -1, debug_flat = -1;

static int debug_switch(const char *variable, int *cached)
{
	if (*cached < 0)
		*cached = getenv(variable) != NULL;
	return *cached;
}

/* the vertex constants a pipeline's vertex shader reads, and their run */
static void constants_read_set(struct stream_pipeline *entry, const unsigned long long read[3])
{
	int number;

	entry->constants_first = entry->constants_end = 0;
	for (number = 0; number < 3; number++)
		entry->constants_read[number] = (uint64_t)read[number];
	for (number = 0; number < 192; number++)
	{
		if (!(read[number >> 6] & (1ull << (number & 63))))
			continue;
		if (entry->constants_first == entry->constants_end)
			entry->constants_first = (uint8_t)number;
		entry->constants_end = (uint8_t)(number + 1);
	}
	registers_mask(entry->constants_first, entry->constants_end, entry->constants_run);
}


/* display.hdr: a pipeline whose draws blend in the shader orders its own
triangles over the same pixel by the device's fragment shader interlock,
reading and writing its target as a storage image (xgpu_spirv_options
interlock), where the device's reads are not in rasterization order and
the draw can take its depth and stencil tests before its shader: it writes
neither, nor replaces its depth. Not a VR effect's nor a view of several
eyes' (the VR mode draws SDR); a flat screen's soft effect's
(display.soft_particles) can be, its fade before the blend. Else its
triangles over the same pixel are unordered (docs/hdr.md, "ceiling"). */
static int interlocked(const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	struct xgpu_pixel_program pixel;

	if (key->color_format != XGPU_FORMAT_RGBA16F || !stream.capabilities.color_read ||
		!XGPU_HDR_SHADER_BLENDS(key->pixel.hdr) || stream.capabilities.raster_order ||
		!stream.capabilities.pixel_interlock || key->views > 1 ||
		(key->pixel.vr_effect && key->views != XGPU_MULTIVIEW_NONE))
		return 0;
	if (key->depth_test && key->depth_write)
		return 0;
	if (key->stencil_test && (key->stencil_write_mask & 0xff) &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	pixel_program_convert(&definition->pixel_program, &pixel);
	return !xgpu_pixel_program_depth_stage(&pixel);
}

/* a pipeline's shaders for a variant: made if the pipeline has none for it;
0 if they cannot be */
static int pipeline_shaders(struct stream_pipeline *entry, const struct xgpu_stream_pipeline_define *definition,
	const struct variant *variant)
{
	static const struct nv2a_vertex_lighting environment = { XGPU_ENVIRONMENT_LIGHTING };
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	uint64_t hash = key->vertex_program[0] | ((uint64_t)key->vertex_program[1] << 32);
	struct program_entry *program_record = program_find(stream.programs, hash);
	struct program_entry *lighting_record = program_find(stream.lightings, hash);
	struct xgpu_vertex_program *program;
	struct xgpu_pixel_program pixel;
	struct nv2a_vertex_lighting model;
	const struct nv2a_vertex_lighting *lighting;
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	unsigned long packed = key->immediate ? 0 : key->packed_attributes;
	unsigned long integers = key->immediate ? 0 : variant->integer_attributes;
	char name[96];

	if (entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, variant, sizeof(*variant)))
		return 1;
	if (entry->state == XGPU_STREAM_PIPELINE_FAILED || !program_record)
	{
		entry->state = XGPU_STREAM_PIPELINE_FAILED;
		return 0;
	}
	entry->variant = *variant;
	entry->vertex_shader = entry->pixel_shader = VK_NULL_HANDLE;
	/* (a model lighting program's normal and position, or a structure's
	lightmap pass's own) */
	vertex_lighting_convert(lighting_record ? lighting_record->record : NULL, &model);
	/* (display.ambient_occlusion "world": lit for each vertex, the ambient
	light handed on apart) */
	model.split = key->lighting == _lighting_model_split;
	lighting = key->lighting == _lighting_none ? NULL : key->lighting == _lighting_environment ? &environment : &model;
	/* (display.lighting "ce_deferred"'s G-buffer twin: lit where it is not,
	for the world normal alone: the level's lightmap pass by its packed
	normal, as XGPU_LIGHTING_ENVIRONMENT; a model by its program's lighting) */
	if (variant->gbuffer && !lighting)
	{
		if (variant->gbuffer == XGPU_SPIRV_GBUFFER_LEVEL && !key->immediate && (key->packed_attributes & 0xe) == 0xe)
			lighting = &environment;
		else if (variant->gbuffer == XGPU_SPIRV_GBUFFER_OBJECT && lighting_record)
			lighting = &model;
	}
	memset(&options, 0, sizeof(options));
	options.gbuffer = variant->gbuffer;
	options.gbuffer_normal = variant->gbuffer && lighting != NULL;
	options.gbuffer_pack = variant->gbuffer && variant->gbuffer_pack;
	memcpy(options.border, variant->border, sizeof(options.border));
	options.multiview = key->views;
	options.foveated = variant->foveated;
	options.count_samples = key->pixel.count_samples != 0;
	/* (display.hdr: a draw blending in its shader reads its target's
	pixel, each sample's own) */
	options.input_samples = key->samples > 1 ? key->samples : 1;
	/* (and, where the device's reads are not in rasterization order, its
	own triangles over the same pixel ordered by the interlock: interlocked) */
	entry->interlocked = 0;
	if (interlocked(definition))
	{
		options.interlock = options.input_samples > 1 && stream.capabilities.sample_interlock ?
			XGPU_SPIRV_INTERLOCK_SAMPLE : XGPU_SPIRV_INTERLOCK_PIXEL;
		options.interlock_mask = key->color_mask & 15;
		entry->interlocked = 1;
	}
	options.debug_texture0 = debug_switch("HALO_GPU_DEBUG_T0", &debug_texture0);
	options.debug_flat = debug_switch("HALO_GPU_DEBUG_FLAT", &debug_flat);
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	options.subgroups = stream.capabilities.subgroups;
	options.shadow_caster = variant->shadow != 0;
	program = malloc(sizeof(*program));
	if (!program)
		return 0;
	vertex_program_convert(program_record->record, program);
	entry->inputs = (uint16_t)xgpu_spirv_vertex_inputs(program, lighting);
	/* (a pack's twin of the level: the base map's coordinates handed on,
	the vertices' own, where its program reads them) */
	options.gbuffer_base_uv = options.gbuffer_pack && variant->gbuffer == XGPU_SPIRV_GBUFFER_LEVEL &&
		lighting == &environment && (entry->inputs & (1u << 4));
	if (xgpu_spirv_vertex_shader(program, packed, integers, lighting, &options, &module))
	{
		snprintf(name, sizeof(name), "vs%08x%08x_%lx_%lx_%u_view%u_fovea%u%s%s%s", (unsigned)(hash >> 32),
			(unsigned)hash, packed, integers, key->lighting, key->views, variant->foveated, variant->shadow ? "_shadow" : "",
			variant->gbuffer ? "_gbuffer" : "", variant->gbuffer_pack ? "_pack" : "");
		shader_dump(name, &module);
		entry->vertex_shader = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
		constants_read_set(entry, module.constants_read);
	}
	free(program);
	pixel_program_convert(&definition->pixel_program, &pixel);
	/* (display.prism_materials': the key's alone, xgpu_stream.h) */
	pixel.material_pbr = definition->key.pixel.material_pbr;
	/* (a VR effect's, where its program leaves the effects' textures free) */
	entry->effect = entry->effect_tests_depth = 0;
	if (key->pixel.vr_effect && key->pixel.vr_effect <= XGPU_SPIRV_EFFECT_THICK && xgpu_spirv_effect_possible(&pixel))
	{
		entry->effect = key->pixel.vr_effect;
		entry->effect_tests_depth = xgpu_pixel_program_depth_stage(&pixel) != 0;
		options.effect = key->pixel.vr_effect;
		options.effect_fade = effect_fade(key);
	}

	if (xgpu_spirv_pixel_shader(&pixel, &options, &module))
	{
		snprintf(name, sizeof(name), "ps_%08x_%02x%02x%02x%02x_fovea%u_effect%u%u_g%u%s", bytes_hash(&definition->pixel_program,
			sizeof(definition->pixel_program)), options.border[0], options.border[1], options.border[2], options.border[3],
			variant->foveated, (unsigned)options.effect, (unsigned)options.effect_fade, (unsigned)variant->gbuffer,
			variant->gbuffer_pack ? "_pack" : "");
		shader_dump(name, &module);
		entry->pixel_shader = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (entry->vertex_shader && entry->pixel_shader)
	{
		entry->state = XGPU_STREAM_PIPELINE_MADE;
		return 1;
	}
	/* (one that fails is not tried again for every draw) */
	entry->state = XGPU_STREAM_PIPELINE_FAILED;
	host_logf(HOST_LOG_WARN, "vulkan: the shaders of a pipeline (vertex program %08x%08x) cannot be made",
		(unsigned)(hash >> 32), (unsigned)hash);
	return 0;
}

/* a definition whose pixel shader has display.ambient_occlusion "world"'s
light */
static int world_definition(const struct xgpu_stream_pipeline_define *definition)
{
	return (definition->pixel_program.ambient_occlusion & XGPU_AMBIENT_OCCLUSION_WORLD) != 0;
}

/* the variant the draws have now */
static void variant_current(const struct xgpu_stream_pipeline_key *key, struct variant *variant)
{
	memset(variant, 0, sizeof(*variant));
#ifdef HALO_VR
	variant->foveated = host_vulkan_vr_foveated() != 0;
#endif
	variant->integer_attributes = key->immediate ? 0 : stream.integer_attributes;
	memcpy(variant->border, stream.border, sizeof(variant->border));
}

static int stream_pipeline(void *context, uint32_t id, const struct xgpu_stream_pipeline_define *definition)
{
	struct stream_pipeline *entry;
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	struct xgpu_vulkan_pipeline_description *pipeline = &stream.pipeline;

	(void)context;
	stream.pipeline_id = 0;
	xgpu_vulkan_meshes_state_changed();
	if (!id || id >= XGPU_STREAM_PIPELINES)
		return 0;
	entry = &stream.pipelines[id];
	stream.definitions[id] = definition;
	/* (made at first in the variant the draws have now, to tell the guest
	whether it can be; display.ambient_occlusion "world"'s not: made at
	their first draw, or after the load where they have a stand-in) */
	if (entry->state == XGPU_STREAM_PIPELINE_UNKNOWN && !world_definition(definition))
	{
		struct variant variant;

		variant_current(key, &variant);
		pipeline_shaders(entry, definition, &variant);
	}
	if (entry->state != XGPU_STREAM_PIPELINE_MADE &&
		!(entry->state == XGPU_STREAM_PIPELINE_UNKNOWN && world_definition(definition)))
	{
		return 0;
	}
	stream.pipeline_id = id;
	stream.definition = definition;
	memset(pipeline, 0, sizeof(*pipeline));
	pipeline->blend = key->blend;
	pipeline->blend_source = key->blend_source;
	pipeline->blend_destination = key->blend_destination;
	pipeline->blend_operation = key->blend_operation;
	pipeline->color_mask = key->color_mask;
	pipeline->depth_test = key->depth_test;
	pipeline->depth_function = key->depth_function;
	pipeline->depth_write = key->depth_write;
	/* (a VR z-sprite's puff is nearer than its card, which the scene's
	depth would cut where it stands on a floor: its shader tests the depth
	it computes against the scene's, sampled, and writes none) */
	if (entry->effect_tests_depth)
		pipeline->depth_test = pipeline->depth_write = 0;
	pipeline->stencil_test = key->stencil_test;
	pipeline->stencil_function = key->stencil_function;
	pipeline->stencil_fail = key->stencil_fail;
	pipeline->stencil_depth_fail = key->stencil_depth_fail;
	pipeline->stencil_pass = key->stencil_pass;
	pipeline->stencil_read_mask = (uint8_t)key->stencil_read_mask;
	pipeline->stencil_write_mask = (uint8_t)key->stencil_write_mask;
	pipeline->cull = key->cull;
	pipeline->front_counter_clockwise = key->front_counter_clockwise;
	pipeline->cull_front = key->cull_front;
	pipeline->fill = key->fill;
	pipeline->depth_bias = key->depth_bias;
	/* (the targets' formats: XGPU_FORMAT_NONE, _BGRA8, _D24S8, _RGBA16F,
	_RGBA16) */
	pipeline->color_format = key->color_format == XGPU_FORMAT_BGRA8 ? XGPU_VULKAN_FORMAT_BGRA8 :
		key->color_format == XGPU_FORMAT_RGBA16F && stream.capabilities.color_read ? XGPU_VULKAN_FORMAT_RGBA16F :
		key->color_format == XGPU_FORMAT_RGBA16 && stream.capabilities.deep_sdr ? XGPU_VULKAN_FORMAT_RGBA16 :
		XGPU_VULKAN_FORMAT_NONE;
	/* (display.hdr: a tag that blends in the shader, which reads the pixel
	it draws over: the pipeline's blending off) */
	pipeline->color_read = pipeline->color_format == XGPU_VULKAN_FORMAT_RGBA16F &&
		XGPU_HDR_SHADER_BLENDS(key->pixel.hdr);
	pipeline->color_store = pipeline->color_read && entry->interlocked;
	pipeline->depth_format = key->depth_format == 2 ? XGPU_VULKAN_FORMAT_D24S8 : XGPU_VULKAN_FORMAT_NONE;
	pipeline->samples = key->samples > 1 ? key->samples : 1;
	return 1;
}

static void stream_pipeline_stand_in(void *context, uint32_t id, uint32_t stand_in,
	const struct xgpu_stream_pipeline_define *definition)
{
	(void)context;
	stream.stand_ins[id] = (uint16_t)stand_in;
	if (stand_in)
		stream.definitions[stand_in] = definition;
}

static void stream_draw_state(void *context, const struct xgpu_stream_dynamic_state *dynamic,
	const struct xgpu_stream_draw_uniforms *uniforms, uint32_t uniforms_serial)
{
	(void)context;
	xgpu_vulkan_meshes_state_changed();
	if (dynamic)
	{
		if (memcmp(stream.dynamic.blend_color, dynamic->blend_color, sizeof(stream.dynamic.blend_color)))
			stream.uniforms_dirty = 1;
		if (memcmp(stream.dynamic.viewport, dynamic->viewport, sizeof(stream.dynamic.viewport)))
		{
			stream.uniforms_dirty = 1;
			stream.effect_valid = 0;
		}
		/* (the VR effects' views are of the depth range too) */
		if (memcmp(stream.dynamic.depth_range, dynamic->depth_range, sizeof(stream.dynamic.depth_range)))
			stream.uniforms_effect = stream.effect_valid = 0;
		memcpy(&stream.dynamic, dynamic, sizeof(stream.dynamic));
	}
	if (uniforms && (!stream.uniforms_set || uniforms_serial != stream.uniforms_serial))
	{
		stream.uniforms = *uniforms;
		stream.uniforms_serial = uniforms_serial;
		stream.uniforms_set = 1;
		stream.uniforms_dirty = 1;
	}
}

static void color_from_argb(uint32_t argb, float color[4])
{
	color[0] = (float)((argb >> 16) & 0xff) / 255.0f;
	color[1] = (float)((argb >> 8) & 0xff) / 255.0f;
	color[2] = (float)(argb & 0xff) / 255.0f;
	color[3] = (float)(argb >> 24) / 255.0f;
}

/* the VR effects' views (xgpu_vulkan_effects.h) into the uniforms: the
eyes', or foveated the eyes' peripheries and insets, as the uniforms' eye
corrections and insets have them (host_vulkan_vr_uniforms, made first), for
a projection (c[-96] to c[-93], c[-38], c[-37]) and the screen conversion,
in the viewport and depth range drawn with; their clip transforms into
clip (NULL: not wanted). flat: a flat screen's one view instead
(display.soft_particles), the game's own. The count made. */
static int effect_views(const struct xgpu_spirv_uniforms *to, const float projection[6][4], const float scale[4],
	const float offset[4], float screen_offset, int flat, float (*unproject)[4][4], float (*eye)[4], float (*clip)[4][4])
{
	struct xgpu_vulkan_effects_view made;
	float depth_range[2];
#ifdef HALO_VR
	int foveated = host_vulkan_vr_foveated(), view, count = 0;
#endif

	depth_range[0] = stream.dynamic.depth_range[0] >= 0.0f && stream.dynamic.depth_range[0] <= 1.0f ?
		stream.dynamic.depth_range[0] : 0.0f;
	depth_range[1] = stream.dynamic.depth_range[1] >= 0.0f && stream.dynamic.depth_range[1] <= 1.0f ?
		stream.dynamic.depth_range[1] : 1.0f;
	/* (a flat screen's, display.soft_particles: one view, the game's own,
	no eye's correction nor inset) */
	if (flat)
	{
		(void)to;
		if (!xgpu_vulkan_effects_view(projection, scale, offset, screen_offset, NULL, NULL, stream.dynamic.viewport,
			depth_range, &made))
			return 0;
		memcpy(unproject[0], made.unproject, sizeof(made.unproject));
		memcpy(eye[0], made.eye, sizeof(made.eye));
		if (clip)
			memcpy(clip[0], made.clip, sizeof(made.clip));
		return 1;
	}
#ifdef HALO_VR
	for (view = 0; view < (foveated ? 4 : 2); view++)
	{
		if (!xgpu_vulkan_effects_view(projection, scale, offset, screen_offset, to->eye_correction[foveated ? view >> 1 :
			view], foveated ? to->fovea_view[view] : NULL, stream.dynamic.viewport, depth_range, &made))
			continue;
		memcpy(unproject[view], made.unproject, sizeof(made.unproject));
		memcpy(eye[view], made.eye, sizeof(made.eye));
		if (clip)
			memcpy(clip[view], made.clip, sizeof(made.clip));
		count++;
	}
	return count;
#else
	(void)to;
	return 0;
#endif
}

/* display.lighting "ce_deferred": the automatic tier's priors (design
section 5.5) by CE's material type (game_globals.h's 33, in order): the
roughness, and metal (1) or a dielectric (0) */
static const struct
{
	float roughness;
	uint8_t metal;
} gbuffer_priors[] =
{
	{ 0.90f, 0 } /* dirt */, { 0.85f, 0 } /* sand */, { 0.75f, 0 } /* stone */, { 0.60f, 0 } /* snow */,
	{ 0.70f, 0 } /* wood */, { 0.45f, 1 } /* hollow metal */, { 0.40f, 1 } /* thin metal */,
	{ 0.50f, 1 } /* thick metal */, { 0.80f, 0 } /* rubber */, { 0.10f, 0 } /* glass */,
	{ 0.30f, 0 } /* force field */, { 0.70f, 0 } /* grunt */, { 0.45f, 1 } /* hunter armor */,
	{ 0.70f, 0 } /* hunter skin */, { 0.50f, 0 } /* elite */, { 0.70f, 0 } /* jackal */,
	{ 0.30f, 0 } /* jackal energy shield */, { 0.70f, 0 } /* engineer */, { 0.30f, 0 } /* engineer force field */,
	{ 0.65f, 0 } /* flood combat form */, { 0.60f, 0 } /* flood carrier form */, { 0.40f, 1 } /* cyborg */,
	{ 0.30f, 0 } /* cyborg energy shield */, { 0.50f, 0 } /* armored human */, { 0.60f, 0 } /* human */,
	{ 0.40f, 1 } /* sentinel */, { 0.35f, 1 } /* monitor */, { 0.50f, 0 } /* plastic */, { 0.05f, 0 } /* water */,
	{ 0.70f, 0 } /* leaves */, { 0.30f, 0 } /* elite energy shield */, { 0.25f, 0 } /* ice */,
	{ 0.30f, 0 } /* hunter shield */,
};

/* a material resolved at its automatic tier as it arrives: the material
type's prior, smoother where CE's specular is brighter (senv's specular
brightness, its reflection's), metal only where the type is metal and CE
reflected it; the model by the family and flags (foliage where alpha tested
and two-sided or leaves, subsurface where soso's translucency is set,
emissive where it is a light card: radiosity power past 0) */
static void stream_scene_material(void *context, const struct xgpu_stream_scene_material *record)
{
	struct gbuffer_material *material;
	float roughness = 0.6f, specular = 0.5f, reflection;
	uint8_t metal = 0;

	(void)context;
	if (!record->material || record->material >= GBUFFER_MATERIALS)
		return;
	/* (a map's set starts again at 1, with no maps) */
	if (record->material == 1)
	{
		memset(gbuffer.materials, 0, sizeof(gbuffer.materials));
		gbuffer.material_count = 0;
		gbuffer.pack_materials = 0;
	}
	material = &gbuffer.materials[record->material];
	memset(material, 0, sizeof(*material));
	if (record->material_type < sizeof(gbuffer_priors) / sizeof(gbuffer_priors[0]))
	{
		roughness = gbuffer_priors[record->material_type].roughness;
		metal = gbuffer_priors[record->material_type].metal;
	}
	reflection = record->scalars[XGPU_SCENE_SCALAR_REFLECTION_PERPENDICULAR] >
		record->scalars[XGPU_SCENE_SCALAR_REFLECTION_PARALLEL] ?
		record->scalars[XGPU_SCENE_SCALAR_REFLECTION_PERPENDICULAR] :
		record->scalars[XGPU_SCENE_SCALAR_REFLECTION_PARALLEL];
	if (record->family == XGPU_SCENE_FAMILY_SENV)
	{
		float brightness = record->scalars[XGPU_SCENE_SCALAR_SPECULAR_BRIGHTNESS];

		brightness = brightness < 0.0f ? 0.0f : brightness > 1.0f ? 1.0f : brightness;
		roughness *= 1.0f - 0.3f * brightness;
		specular = 0.5f + 0.25f * brightness;
		if (reflection <= 0.0f)
			metal = 0;
	}
	material->roughness = roughness;
	material->metal = metal ? 1.0f : 0.0f;
	material->specular = specular;
	material->family = (uint8_t)record->family;
	material->model = XGPU_GBUFFER_MODEL_OPAQUE;
	if (record->scalars[XGPU_SCENE_SCALAR_RADIOSITY_POWER] > 0.0f)
		material->model = XGPU_GBUFFER_MODEL_EMISSIVE;
	else if ((record->flags & XGPU_SCENE_MATERIAL_FLAG_ALPHA_TESTED) &&
		((record->flags & XGPU_SCENE_MATERIAL_FLAG_TWO_SIDED) || record->material_type == 29))
		material->model = XGPU_GBUFFER_MODEL_FOLIAGE;
	else if (record->family == XGPU_SCENE_FAMILY_SOSO && record->scalars[XGPU_SCENE_SCALAR_TRANSLUCENCY] > 0.0f)
		material->model = XGPU_GBUFFER_MODEL_SUBSURFACE;
	material->flags = (record->flags & XGPU_SCENE_MATERIAL_FLAG_ALPHA_TESTED) ? XGPU_GBUFFER_FLAG_ALPHA_TESTED : 0;
	material->material_type = record->material_type < 255u ? (uint8_t)record->material_type : 255u;
	material->known = 1;
	if (record->material > gbuffer.material_count)
		gbuffer.material_count = record->material;
	/* (the terrain overhaul: its surface classes, by its type and path) */
	xgpu_vulkan_terrain_material(record->material, record->path_hash, record->family, record->material_type);
}

/* SCENE_MATERIAL_MAPS: a material's maps where a pack or a mod gives its
shader PRISM's material (the automatic tier's record forgets them); the
count of the materials with maps kept, which the G-buffer pass's albedo
target follows */
typedef char relief_flag_assert[XGPU_SPIRV_PACK_FLAG_RELIEF == XGPU_SCENE_MAPS_FLAG_RELIEF ? 1 : -1];

static void stream_scene_material_maps(void *context, const struct xgpu_stream_scene_material_maps *record)
{
	struct gbuffer_material *material;
	uint32_t index, count = 0;

	(void)context;
	if (!record->material || record->material >= GBUFFER_MATERIALS)
		return;
	material = &gbuffer.materials[record->material];
	material->maps_tier = record->tier == XGPU_GBUFFER_TIER_PACK || record->tier == XGPU_GBUFFER_TIER_MOD ?
		(uint8_t)record->tier : 0;
	material->maps_model = (uint8_t)(record->model & 15u);
	material->maps_flags = record->flags;
	memcpy(material->maps, record->maps, sizeof(material->maps));
	memcpy(material->maps_scalars, record->scalars, sizeof(material->maps_scalars));
	if (!material->maps_tier)
	{
		memset(material->maps, 0, sizeof(material->maps));
		memset(material->maps_scalars, 0, sizeof(material->maps_scalars));
	}
	for (index = 1; index < GBUFFER_MATERIALS; index++)
		count += gbuffer.materials[index].maps_tier != 0;
	gbuffer.pack_materials = count;
	stream.uniforms_dirty = 1;
}

static void stream_gbuffer_draw(void *context, const struct xgpu_stream_gbuffer_draw *record)
{
	(void)context;
	gbuffer.material = record->material;
	gbuffer.instance = record->instance;
	gbuffer.flags = record->flags;
	gbuffer.lightmap = record->instance ? 0 : record->lightmap;
}

/* SCENE_INSTANCE: an object's nodes this frame and last, kept by its id for
the G-buffer pass's draws of it (the motion's move) */
static void stream_scene_instance(void *context, const struct xgpu_stream_scene_instance *record)
{
	struct gbuffer_instance *instance;

	(void)context;
	if (record->instance > GBUFFER_INSTANCES)
		return;
	if (!gbuffer.instances)
	{
		gbuffer.instances = calloc(GBUFFER_INSTANCES + 1, sizeof(*gbuffer.instances));
		if (!gbuffer.instances)
			return;
	}
	instance = &gbuffer.instances[record->instance];
	instance->pass = gbuffer.pass_number;
	instance->flags = record->flags;
	instance->node_count = record->node_count;
	memcpy(instance->nodes, record->nodes, (size_t)record->node_count * sizeof(record->nodes[0]));
}

/* SCENE_VIEW: the G-buffer pass's window's cameras */
static void stream_scene_view(void *context, const struct xgpu_stream_scene_view *record)
{
	(void)context;
	gbuffer.view = *record;
	gbuffer.view_known = 1;
}

/* a 3x4 affine map's inverse (FALSE: none) */
static int affine_inverse(const float m[3][4], float inverse[3][4])
{
	double a = m[0][0], b = m[0][1], c = m[0][2], d = m[1][0], e = m[1][1], f = m[1][2], g = m[2][0], h = m[2][1],
		i = m[2][2];
	double ca = e * i - f * h, cb = -(d * i - f * g), cc = d * h - e * g, det = a * ca + b * cb + c * cc;
	double r[3][3];
	int row;

	if (!(fabs(det) > 1.0e-12))
		return 0;
	r[0][0] = ca / det;
	r[0][1] = -(b * i - c * h) / det;
	r[0][2] = (b * f - c * e) / det;
	r[1][0] = cb / det;
	r[1][1] = (a * i - c * g) / det;
	r[1][2] = -(a * f - c * d) / det;
	r[2][0] = cc / det;
	r[2][1] = -(a * h - b * g) / det;
	r[2][2] = (a * e - b * d) / det;
	for (row = 0; row < 3; row++)
	{
		inverse[row][0] = (float)r[row][0];
		inverse[row][1] = (float)r[row][1];
		inverse[row][2] = (float)r[row][2];
		inverse[row][3] = (float)-(r[row][0] * m[0][3] + r[row][1] * m[1][3] + r[row][2] * m[2][3]);
	}
	return 1;
}

/* the G-buffer twin's motion's uniforms (xgpu_spirv.c's gbuffer_extras:
the uniforms' [2] to [5]) and whether it has history: the map from this
frame's pixel to last frame's, of the cameras and the draw's move: the
level's none; an object's, its SCENE_INSTANCE node the draw's part hangs
from (the one whose matrix this frame is the draw's first node's, the
vertex constants' c[60] to c[62]: the part's rigid node; node 0 where none
is), last frame's matrix by this frame's inverse; the first-person weapon
none on the screen (it is drawn where the camera is) */
static int gbuffer_motion(float motion[XGPU_SPIRV_GBUFFER_UNIFORMS - 2][4])
{
	double move[3][4], now[3][4], last[3][3], k[3][4];
	int history = gbuffer.view_known && (gbuffer.view.flags & XGPU_SCENE_VIEW_HISTORY);
	int row, column, axis;

	memset(motion, 0, (XGPU_SPIRV_GBUFFER_UNIFORMS - 2) * sizeof(motion[0]));
	if (!gbuffer.view_known)
		return 0;
	/* (the first-person weapon: where it was on the screen, it is) */
	if (gbuffer.instance == XGPU_GBUFFER_INSTANCE_FIRST_PERSON)
	{
		motion[0][0] = motion[1][1] = motion[2][2] = 1.0f;
		return history;
	}
	memset(move, 0, sizeof(move));
	for (row = 0; row < 3; row++)
		move[row][row] = 1.0;
	if (gbuffer.instance && gbuffer.instance != XGPU_GBUFFER_INSTANCE_FIRST_PERSON)
	{
		const struct gbuffer_instance *instance = gbuffer.instances && gbuffer.instance <= GBUFFER_INSTANCES ?
			&gbuffer.instances[gbuffer.instance] : NULL;
		float inverse[3][4];
		uint32_t node, best = 0;
		float best_error = 1.0e30f;

		if (!instance || instance->pass != gbuffer.pass_number || !instance->node_count ||
			(instance->flags & XGPU_SCENE_INSTANCE_NO_HISTORY))
			history = 0;
		else
		{
			for (node = 0; node < instance->node_count; node++)
			{
				float error = 0.0f;

				for (row = 0; row < 3; row++)
					for (column = 0; column < 4; column++)
						error += fabsf(instance->nodes[node].now[row][column] - stream.constants[60 + row][column]);
				if (error < best_error)
				{
					best_error = error;
					best = node;
				}
			}
			/* (no node's matrix the draw's: its root's) */
			if (best_error > 1.0e-2f)
				best = 0;
			if (affine_inverse(instance->nodes[best].now, inverse))
			{
				const float (*was)[4] = instance->nodes[best].last;

				for (row = 0; row < 3; row++)
					for (column = 0; column < 4; column++)
						move[row][column] = (double)was[row][0] * inverse[0][column] +
							(double)was[row][1] * inverse[1][column] + (double)was[row][2] * inverse[2][column] +
							(column == 3 ? (double)was[row][3] : 0.0);
			}
		}
	}
	/* this frame's camera as a map of h = (d x, d y, d, 1) to the world: its
	columns the screen's x and y steps, the axis, the eye */
	for (axis = 0; axis < 3; axis++)
	{
		now[axis][0] = gbuffer.view.now[2][axis];
		now[axis][1] = gbuffer.view.now[3][axis];
		now[axis][2] = gbuffer.view.now[1][axis];
		now[axis][3] = gbuffer.view.now[0][axis];
	}
	/* last frame's camera as the map from a point less its eye to (d x, d y,
	d): each step over its own length squared (the steps and the axis are
	square to each other) */
	for (row = 0; row < 3; row++)
	{
		const float *v = gbuffer.view.last[row == 2 ? 1 : row + 2];
		double length2 = (double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2];

		for (axis = 0; axis < 3; axis++)
			last[row][axis] = length2 > 1.0e-20 ? v[axis] / length2 : 0.0;
	}
	/* k = last . (move . now - the last eye) */
	for (row = 0; row < 3; row++)
		for (column = 0; column < 4; column++)
		{
			double sum = 0.0;

			for (axis = 0; axis < 3; axis++)
			{
				double moved = move[axis][0] * now[0][column] + move[axis][1] * now[1][column] +
					move[axis][2] * now[2][column] + (column == 3 ? move[axis][3] - gbuffer.view.last[0][axis] : 0.0);

				sum += last[row][axis] * moved;
			}
			k[row][column] = sum;
		}
	/* in the target's pixels: this frame's place (x, y) is the screen's
	-1 + 2 (x - left) / width, last frame's the screen's at left + width
	(s + 1) / 2 (its view's corners) */
	{
		double left = gbuffer.view.corners[0], top = gbuffer.view.corners[1];
		double width = gbuffer.view.corners[2] - left, height = gbuffer.view.corners[3] - top;
		double last_left = gbuffer.view.last_corners[0], last_top = gbuffer.view.last_corners[1];
		double last_width = gbuffer.view.last_corners[2] - last_left;
		double last_height = gbuffer.view.last_corners[3] - last_top;
		double pixel[3][4];

		if (!(width > 0.0) || !(height > 0.0) || !(last_width > 0.0) || !(last_height > 0.0))
			return 0;
		for (row = 0; row < 3; row++)
		{
			pixel[row][0] = k[row][0] * 2.0 / width;
			pixel[row][1] = k[row][1] * 2.0 / height;
			pixel[row][2] = k[row][2] - k[row][0] * (2.0 * left / width + 1.0) - k[row][1] * (2.0 * top / height + 1.0);
			pixel[row][3] = k[row][3];
		}
		for (column = 0; column < 4; column++)
		{
			motion[0][column] = (float)(pixel[0][column] * last_width * 0.5 + pixel[2][column] * (last_left +
				last_width * 0.5));
			motion[1][column] = (float)(pixel[1][column] * last_height * 0.5 + pixel[2][column] * (last_top +
				last_height * 0.5));
			motion[2][column] = (float)pixel[2][column];
		}
	}
	return history;
}

/* the G-buffer twin's uniforms' fourth word, low and high halves: the
material, its tier and present, and the instance */
static void gbuffer_key(uint32_t key[3], const struct gbuffer_material **material)
{
	const struct gbuffer_material *found = gbuffer.material && gbuffer.material < GBUFFER_MATERIALS &&
		gbuffer.materials[gbuffer.material].known ? &gbuffer.materials[gbuffer.material] : NULL;
	uint32_t tier = !found ? XGPU_GBUFFER_TIER_NONE : stream.definition && stream.definition->key.pixel.material_pbr ?
		XGPU_GBUFFER_TIER_MOD : gbuffer.pack ? found->maps_tier : XGPU_GBUFFER_TIER_AUTO;

	key[0] = (gbuffer.material & 0xfffu) | (tier << 12) | XGPU_GBUFFER_PRESENT;
	key[1] = gbuffer.instance & 0xffffu;
	key[2] = gbuffer.kind == XGPU_SPIRV_GBUFFER_LEVEL ? gbuffer.lightmap & 0x7fffu : 0;
	if (material)
		*material = found;
}

static void gbuffer_uniforms(float uniforms[XGPU_SPIRV_GBUFFER_UNIFORMS][4])
{
	const struct gbuffer_material *material;
	uint32_t key[3], flags;

	gbuffer_key(key, &material);
	flags = (gbuffer.kind == XGPU_SPIRV_GBUFFER_LEVEL ? XGPU_GBUFFER_FLAG_LEVEL : 0) |
		(gbuffer.instance == XGPU_GBUFFER_INSTANCE_FIRST_PERSON ? XGPU_GBUFFER_FLAG_FIRST_PERSON : 0) |
		(material ? material->flags : 0);
	uniforms[0][0] = material ? material->roughness : 1.0f;
	uniforms[0][1] = material ? material->metal : 0.0f;
	uniforms[0][2] = material ? material->specular : 0.5f;
	uniforms[0][3] = (float)((material ? (gbuffer.pack && material->maps_model != XGPU_SCENE_MAPS_MODEL_AUTO ?
		material->maps_model : material->model) : 0) | (flags << 4)) / 255.0f;
	uniforms[1][0] = (float)key[0];
	uniforms[1][1] = (float)key[1];
	uniforms[1][2] = (float)gbuffer_motion(gbuffer.motion);
	/* (the level's draw's lightmap page + 1, which its twin writes beside its
	lightmap coordinates: xgpu_spirv.c's gbuffer_extras) */
	uniforms[1][3] = (float)key[2];
	memcpy(uniforms + 2, gbuffer.motion, sizeof(gbuffer.motion));
}

/* the material whose maps the twin drawn now takes (its family's
uber-shader): the draw's material's, where it has maps, its shader's family
is the twin's (an environment shader's on the level, a model shader's on an
object) and display.prism_materials gives it none; else NULL */
static const struct gbuffer_material *gbuffer_pack_material(void)
{
	const struct gbuffer_material *material = gbuffer.material && gbuffer.material < GBUFFER_MATERIALS &&
		gbuffer.materials[gbuffer.material].known ? &gbuffer.materials[gbuffer.material] : NULL;

	if (!material || !material->maps_tier || !gbuffer.albedo_bound ||
		(stream.definition && stream.definition->key.pixel.material_pbr))
		return NULL;
	if (gbuffer.kind == XGPU_SPIRV_GBUFFER_LEVEL ? material->family != XGPU_SCENE_FAMILY_SENV :
		material->family != XGPU_SCENE_FAMILY_SOSO)
		return NULL;
	return material;
}

/* ... its images (each drawn, its store entry's every resident level, with
a sampler that repeats, trilinear and anisotropic, as display.prism_materials'
are: material_resolve's), the bits of those resident */
static void gbuffer_pack_resolve(const struct gbuffer_material *material)
{
	static const int maps[XGPU_SPIRV_PACK_IMAGES] = { XGPU_SCENE_MAP_ALBEDO, XGPU_SCENE_MAP_NORMAL, XGPU_SCENE_MAP_ORM,
		XGPU_SCENE_MAP_PRIMARY_DETAIL, XGPU_SCENE_MAP_SECONDARY_DETAIL, XGPU_SCENE_MAP_MICRO_DETAIL };
	uint32_t resident = 0;
	int index;

	memset(gbuffer.pack_images, 0, sizeof(gbuffer.pack_images));
	for (index = 0; index < XGPU_SPIRV_PACK_IMAGES; index++)
	{
		struct xgpu_texture_store_view view;
		uint32_t id = material ? material->maps[maps[index]] : 0;

		gbuffer.pack_images[index].kind = XGPU_VULKAN_IMAGE_2D;
		if (!id || !xgpu_vulkan_store_use(id, &view) || view.cube || view.top >= view.levels)
			continue;
		{
			struct xgpu_stream_sampler sampler;
			uint32_t first = view.resident > view.top ? view.resident - view.top : 0;
			float shown = store_shown(&view, (float)first, view.levels - view.top - 1);

			memset(&sampler, 0, sizeof(sampler));
			sampler.minify = _filter_anisotropic;
			sampler.magnify = _filter_linear;
			sampler.mip = _filter_linear;
			sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
			sampler.anisotropy = stream.capabilities.anisotropy > 16 ? 16 : stream.capabilities.anisotropy;
			gbuffer.pack_images[index].image = view.image;
			gbuffer.pack_images[index].sampler = sampler_get_levels(&sampler, 0, shown,
				(float)(view.levels - view.top - 1) + 0.001f);
			resident |= 1u << index;
		}
	}
	if (resident != gbuffer.pack_resident)
	{
		gbuffer.pack_resident = resident;
		stream.uniforms_dirty = 1;
	}
}

/* ... and its numbers, in the uniforms' material member (xgpu_spirv.h's
XGPU_SPIRV_PACK_*), with SCENE_VIEW's camera for an object's frame */
static void gbuffer_pack_uniforms(const struct gbuffer_material *material, float uniforms[XGPU_MATERIAL_UNIFORM_COUNT][4])
{
	const float *scalars = material->maps_scalars;
	int axis;

	memset(uniforms, 0, XGPU_MATERIAL_UNIFORM_COUNT * sizeof(uniforms[0]));
	memcpy(uniforms[0], &scalars[XGPU_SCENE_MAPS_SCALAR_ALBEDO], 3 * sizeof(float));
	uniforms[0][3] = scalars[XGPU_SCENE_MAPS_SCALAR_NORMAL_SCALE];
	uniforms[1][0] = scalars[XGPU_SCENE_MAPS_SCALAR_ROUGHNESS];
	uniforms[1][1] = scalars[XGPU_SCENE_MAPS_SCALAR_METAL];
	uniforms[1][2] = scalars[XGPU_SCENE_MAPS_SCALAR_OCCLUSION];
	uniforms[1][3] = scalars[XGPU_SCENE_MAPS_SCALAR_SPECULAR];
	memcpy(uniforms[2], &scalars[XGPU_SCENE_MAPS_SCALAR_PRIMARY_DETAIL], 2 * sizeof(float));
	memcpy(&uniforms[2][2], &scalars[XGPU_SCENE_MAPS_SCALAR_SECONDARY_DETAIL], 2 * sizeof(float));
	memcpy(uniforms[3], &scalars[XGPU_SCENE_MAPS_SCALAR_MICRO_DETAIL], 2 * sizeof(float));
	uniforms[3][2] = (float)(material->maps_flags & 0xffffu);
	uniforms[3][3] = (float)gbuffer.pack_resident;
	if (gbuffer.view_known)
	{
		for (axis = 0; axis < 3; axis++)
		{
			uniforms[4][axis] = gbuffer.view.now[1][axis];
			uniforms[5][axis] = gbuffer.view.now[2][axis];
			uniforms[6][axis] = gbuffer.view.now[3][axis];
		}
		for (axis = 0; axis < 4; axis++)
			uniforms[7][axis] = gbuffer.view.corners[axis];
	}
}

/* the vertex constants a pipeline reads, in the ring for this submission:
uploaded again only where one of them was set since the last upload, or
that upload lacks one, and then only the run from the first of them to the
last (the range bound is the 192 registers', but the shader reads no
other) */
static int constants_update(const struct stream_pipeline *entry, uint64_t serial)
{
	const uint64_t *read = entry->constants_read;
	uint8_t *to;
	int word;

	if (stream.constants_uploaded == serial &&
		!(read[0] & (stream.constants_changed[0] | ~stream.constants_valid[0])) &&
		!(read[1] & (stream.constants_changed[1] | ~stream.constants_valid[1])) &&
		!(read[2] & (stream.constants_changed[2] | ~stream.constants_valid[2])))
		return 1;
	to = xgpu_vulkan_upload(CONSTANTS_RANGE, 256, &stream.constants_range);
	if (!to)
		return 0;
	if (entry->constants_end > entry->constants_first)
		memcpy(to + (size_t)entry->constants_first * sizeof(stream.constants[0]), stream.constants[entry->constants_first],
			(size_t)(entry->constants_end - entry->constants_first) * sizeof(stream.constants[0]));
	for (word = 0; word < 3; word++)
	{
		stream.constants_valid[word] = entry->constants_run[word];
		stream.constants_changed[word] = 0;
	}
	stream.constants_uploaded = serial;
	return 1;
}

/* port: every vertex constant in the ring for this submission, for a draw
that no pipeline draws (gbuffer_draw's XGPU_GBUFFER_FLAG_TRACE_ONLY) */
static int constants_whole(uint64_t serial)
{
	uint8_t *to = xgpu_vulkan_upload(CONSTANTS_RANGE, 256, &stream.constants_range);
	int word;

	if (!to)
		return 0;
	memcpy(to, stream.constants, CONSTANTS_RANGE);
	for (word = 0; word < 3; word++)
	{
		stream.constants_valid[word] = ~(uint64_t)0;
		stream.constants_changed[word] = 0;
	}
	stream.constants_uploaded = serial;
	return 1;
}

/* the uniforms both stages read and the vertex constants, in the ring for
this submission (with the VR effects' views, for a VR effect's draw) */
static int uniforms_update(const struct stream_pipeline *entry)
{
	uint64_t serial = xgpu_vulkan_serial();
	int effect = entry->effect;
	/* (display.soft_particles: a flat screen's effect, of no views) */
	int effect_flat = effect && stream.definition && stream.definition->key.views == XGPU_MULTIVIEW_NONE;
	/* (the constant depth bias, reversed depth's: the pipeline's and the
	dynamic state's) */
	float depth_bias = XGPU_VULKAN_REVERSED_DEPTH && stream.definition ?
		xgpu_reversed_depth_bias(stream.definition->key.depth_bias, stream.dynamic.depth_bias[1]) : 0.0f;

	if (effect && stream.uniforms_effect != 1 + effect_flat)
		stream.uniforms_dirty = 1;
	if (depth_bias != stream.depth_bias)
	{
		stream.depth_bias = depth_bias;
		stream.uniforms_dirty = 1;
	}
	if (stream.uniforms_dirty || stream.uniforms_uploaded != serial)
	{
		const struct xgpu_stream_draw_uniforms *from = &stream.uniforms;
		struct xgpu_spirv_uniforms *to = xgpu_vulkan_upload(UNIFORMS_RANGE, 256, &stream.uniforms_range);
		int stage, light;

		if (!to)
			return 0;
		memset(to, 0, sizeof(*to));
		memcpy(to->viewport_scale, from->viewport_scale, sizeof(to->viewport_scale));
		memcpy(to->viewport_offset, from->viewport_offset, sizeof(to->viewport_offset));
		to->point_size = from->point_size;
		to->screen_offset = from->screen_offset;
		to->alpha_reference = from->alpha_reference;
#ifdef HALO_VR
		host_vulkan_vr_uniforms(to, stream.dynamic.viewport);
#endif
		to->visibility_counter = (float)xgpu_vulkan_visibility_counter();
		to->depth_bias = stream.depth_bias;
		memcpy(to->ps_c0, from->ps_c0, sizeof(to->ps_c0));
		memcpy(to->ps_c1, from->ps_c1, sizeof(to->ps_c1));
		memcpy(to->ps_final_c0, from->ps_final_c0, sizeof(to->ps_final_c0));
		memcpy(to->ps_final_c1, from->ps_final_c1, sizeof(to->ps_final_c1));
		memcpy(to->fog_color, from->fog_color, sizeof(to->fog_color));
		memcpy(to->fog_parameters, from->fog_parameters, sizeof(to->fog_parameters));
		memcpy(to->bump_matrix, from->bump_matrix, sizeof(to->bump_matrix));
		memcpy(to->bump_luminance, from->bump_luminance, sizeof(to->bump_luminance));
		memcpy(to->texture_scale, from->texture_scale, sizeof(to->texture_scale));
		/* (display.ambient_occlusion "world": the draw's object) */
		to->world_ao[0] = from->world_ao[0];
		to->world_ao[1] = from->world_ao[1];
		to->world_ao[2] = from->world_ao[2];
		to->world_ao[3] = from->world_ao[3];
		/* (the enhanced dynamic lights' tint, in linear light: worked out
		again where the colour changed) */
		if (!stream.tint_valid || memcmp(stream.tint_from, from->ps_final_c0, sizeof(stream.tint_from)))
		{
			for (stage = 0; stage < 3; stage++)
				stream.tint[stage] = powf(from->ps_final_c0[stage], 2.2f);
			memcpy(stream.tint_from, from->ps_final_c0, sizeof(stream.tint_from));
			stream.tint_valid = 1;
		}
		memcpy(to->dynamic_light_tint, stream.tint, 3 * sizeof(to->dynamic_light_tint[0]));
		to->dynamic_light_tint[3] = 1.0f;
		/* (display.prism_material_overlay's, read by its shaders alone) */
		memcpy(to->material_overlay, stream.overlay.uniforms, sizeof(to->material_overlay));
		/* (display.prism_materials', alike: whatever the draw's pipeline,
		as the range may serve the material's draws that follow; none where
		no material is defined) */
		if (stream.materials)
			material_uniforms(to->material);
		/* (display.lighting "ce_deferred"'s G-buffer twins': the draw's
		material and instance; a pack's twin's maps' numbers, in the
		material member, which no twin's own use has) */
		if (gbuffer.drawing)
		{
			const struct gbuffer_material *material = gbuffer.pack ? gbuffer_pack_material() : NULL;

			gbuffer_uniforms(to->gbuffer);
			if (material)
				gbuffer_pack_uniforms(material, to->material);
		}
		memcpy(to->blend_constant, stream.dynamic.blend_color, sizeof(to->blend_constant));
		for (stage = 0; stage < 4; stage++)
		{
			const struct xgpu_stream_sampler *sampler = &stream.stages[stage].stage.sampler;

			color_from_argb(sampler->border_color, to->texture_border[stage]);
			to->texture_border_linear[stage] = sampler->magnify >= _filter_linear || sampler->minify >= _filter_linear ?
				1.0f : 0.0f;
		}
		/* (display.prism_shadows "cascaded": a shadow twin's cascade, its clip
		space from the camera's) */
		if (shadow.drawing)
			memcpy(to->eye_correction[0], shadow.matrix, sizeof(shadow.matrix));
		/* the per-pixel lighting's lights: vertex constants (xgpu_backend.h) */
		for (light = 0; light < XGPU_MODEL_LIGHT_COUNT; light++)
			memcpy(to->model_lights[light], stream.constants[XGPU_MODEL_LIGHT_REGISTER(light)], sizeof(to->model_lights[0]));
		stream.uniforms_effect = 0;
		if (effect)
		{
			/* (made again only where what they are made of changed) */
			if (!stream.effect_valid || memcmp(stream.effect_scale, from->viewport_scale, sizeof(stream.effect_scale)) ||
				memcmp(stream.effect_offset, from->viewport_offset, sizeof(stream.effect_offset)) ||
				stream.effect_screen_offset != from->screen_offset || stream.effect_flat != effect_flat)
			{
				float projection[6][4];

				memcpy(projection, stream.constants[0], 4 * sizeof(projection[0]));
				memcpy(projection[4], stream.constants[SCREEN_CONVERSION], 2 * sizeof(projection[0]));
				memset(stream.effect_unproject, 0, sizeof(stream.effect_unproject));
				memset(stream.effect_eye, 0, sizeof(stream.effect_eye));
				effect_views(to, (const float (*)[4])projection, from->viewport_scale, from->viewport_offset,
					from->screen_offset, effect_flat, stream.effect_unproject, stream.effect_eye, NULL);
				memcpy(stream.effect_scale, from->viewport_scale, sizeof(stream.effect_scale));
				memcpy(stream.effect_offset, from->viewport_offset, sizeof(stream.effect_offset));
				stream.effect_screen_offset = from->screen_offset;
				stream.effect_flat = effect_flat;
				stream.effect_valid = 1;
			}
			memcpy(to->effect_unproject, stream.effect_unproject, sizeof(to->effect_unproject));
			memcpy(to->effect_eye, stream.effect_eye, sizeof(to->effect_eye));
			stream.uniforms_effect = 1 + effect_flat;
		}
		stream.uniforms_dirty = 0;
		stream.uniforms_uploaded = serial;
	}
	if (!constants_update(entry, serial))
		return 0;
	/* (the constants' upload may have begun another submission) */
	return stream.uniforms_uploaded == xgpu_vulkan_serial();
}

/* ---------- vertices */

static struct xgpu_vulkan_buffer *segment_buffer(int32_t segment)
{
	if (segment < 0 || segment >= MIRROR_SEGMENT_MAXIMUM)
		return NULL;
	if (!stream.segments[segment])
		stream.segments[segment] = xgpu_vulkan_buffer_create(MIRROR_SEGMENT_SIZE);
	return stream.segments[segment];
}

static void stream_mirror_write(void *context, const struct xgpu_stream_mirror_write *record)
{
	(void)context;
	if ((uint64_t)record->offset + record->size > MIRROR_SEGMENT_SIZE)
		return;
	xgpu_vulkan_buffer_write(segment_buffer((int32_t)record->segment), record->offset, host_pointer(record->data),
		record->size, record->unused != 0);
	if (record->segment < MIRROR_SEGMENT_MAXIMUM)
		stream.segment_writes[record->segment]++;
}

/* a hash of a sample of bytes the host has (display.prism_rt's capture: the
identity of a draw's vertices or indices that are not in the mirror, which
the stream copies each frame to another place, and which are a model's
own, as a rule, and so the same from frame to frame):
their first and last 64 and 256 words between */
static uint32_t sample_hash(const void *data, uint32_t bytes)
{
	const uint8_t *from = data;
	uint32_t hash = 2166136261u ^ bytes, word, at, count, index;

	if (!from || !bytes)
		return hash;
	count = bytes / 4;
	for (index = 0; index < 16 && index < count; index++)
	{
		memcpy(&word, from + index * 4, 4);
		hash = (hash ^ word) * 16777619u;
		memcpy(&word, from + (count - 1 - index) * 4, 4);
		hash = (hash ^ word) * 16777619u;
	}
	for (index = 0; count > 32 && index < 256; index++)
	{
		at = 16 + (uint32_t)((uint64_t)(count - 32) * index / 256);
		memcpy(&word, from + at * 4, 4);
		hash = (hash ^ word) * 16777619u;
	}
	return hash;
}

/* a mirror segment's writes so far (display.prism_rt's capture), and its
number (-1: not a segment) */
static int32_t segment_number(const struct xgpu_vulkan_buffer *buffer, uint32_t *writes)
{
	int32_t segment;

	*writes = 0;
	if (!buffer)
		return -1;
	for (segment = 0; segment < MIRROR_SEGMENT_MAXIMUM; segment++)
		if (stream.segments[segment] == buffer)
		{
			*writes = stream.segment_writes[segment];
			return segment;
		}
	return -1;
}

/* an element's vertex format; the unnormalized shorts read as integers where
there are no SSCALED formats */
static VkFormat element_format(uint8_t format, int *integers)
{
	int scaled = stream.capabilities.scaled_shorts;

	*integers = 0;
	switch (format)
	{
	case _vertex_float1: return VK_FORMAT_R32_SFLOAT;
	case _vertex_float2: return VK_FORMAT_R32G32_SFLOAT;
	case _vertex_float3: case _vertex_float2h: return VK_FORMAT_R32G32B32_SFLOAT;
	case _vertex_float4: return VK_FORMAT_R32G32B32A32_SFLOAT;
	case _vertex_color: return VK_FORMAT_B8G8R8A8_UNORM;
	case _vertex_short1: *integers = !scaled; return scaled ? VK_FORMAT_R16_SSCALED : VK_FORMAT_R16_SINT;
	case _vertex_short2: *integers = !scaled; return scaled ? VK_FORMAT_R16G16_SSCALED : VK_FORMAT_R16G16_SINT;
	case _vertex_short3: *integers = !scaled; return scaled ? VK_FORMAT_R16G16B16_SSCALED : VK_FORMAT_R16G16B16_SINT;
	case _vertex_short4: *integers = !scaled; return scaled ? VK_FORMAT_R16G16B16A16_SSCALED : VK_FORMAT_R16G16B16A16_SINT;
	case _vertex_normshort1: return VK_FORMAT_R16_SNORM;
	case _vertex_normshort2: return VK_FORMAT_R16G16_SNORM;
	case _vertex_normshort3: return VK_FORMAT_R16G16B16_SNORM;
	case _vertex_normshort4: return VK_FORMAT_R16G16B16A16_SNORM;
	case _vertex_byte1: return VK_FORMAT_R8_UNORM;
	case _vertex_byte2: return VK_FORMAT_R8G8_UNORM;
	case _vertex_byte3: return VK_FORMAT_R8G8B8_UNORM;
	case _vertex_byte4: return VK_FORMAT_R8G8B8A8_UNORM;
	case _vertex_packed3: return VK_FORMAT_R32_UINT;
	default: return VK_FORMAT_UNDEFINED;
	}
}

static void stream_set_vertices(void *context, const struct host_render_vertex_input *input)
{
	uint32_t integers = 0, index;

	(void)context;
	memset(stream.attributes, 0, sizeof(stream.attributes));
	if (input->layout)
	{
		for (index = 0; index < input->layout->element_count; index++)
		{
			const struct xgpu_stream_vertex_element *element = &input->layout->elements[index];
			int integer;

			if (element->reg >= 16 || element->stream >= 16 || !(input->present & (1u << element->stream)))
				continue;
			stream.attributes[element->reg].format = (uint32_t)element_format(element->format, &integer);
			stream.attributes[element->reg].binding = element->stream;
			stream.attributes[element->reg].offset = element->offset;
			if (integer)
				integers |= 1u << element->reg;
		}
	}
	stream.integer_attributes = (uint16_t)integers;
	stream.present = input->present;
	for (index = 0; index < 16; index++)
	{
		const struct xgpu_stream_vertex_stream *source = &input->streams[index];
		struct vertex_source *to = &stream.streams[index];

		memset(to, 0, sizeof(*to));
		if (!(input->present & (1u << index)))
			continue;
		stream.strides[index] = (uint16_t)source->stride;
		if (source->segment >= 0)
		{
			to->segment = segment_buffer(source->segment);
			to->offset = source->offset;
		}
		else
		{
			to->data = host_pointer(source->data);
			to->bytes = source->bytes;
		}
	}
	memcpy(stream.constant_attributes, input->attributes, sizeof(stream.constant_attributes));
}

/* a stream's vertices for the draw: the mirror's segment, or the data
copied into the ring (once a submission) */
static int source_range(struct vertex_source *source, struct xgpu_vulkan_range *range)
{
	if (source->segment)
	{
		range->buffer = xgpu_vulkan_buffer_handle(source->segment);
		range->offset = source->offset;
		return range->buffer != VK_NULL_HANDLE;
	}
	if (source->uploaded != xgpu_vulkan_serial())
	{
		void *to;

		if (!source->data || !source->bytes)
			return 0;
		to = xgpu_vulkan_upload(source->bytes, 16, &source->range);
		if (!to)
			return 0;
		memcpy(to, source->data, source->bytes);
		source->uploaded = xgpu_vulkan_serial();
	}
	*range = source->range;
	return 1;
}

static uint8_t primitive_class(uint32_t primitive)
{
	return primitive == _primitive_points ? XGPU_VULKAN_CLASS_POINTS : primitive <= _primitive_line_strip ?
		XGPU_VULKAN_CLASS_LINES : XGPU_VULKAN_CLASS_TRIANGLES;
}

static uint8_t primitive_topology(uint32_t primitive)
{
	switch (primitive)
	{
	case _primitive_points: return XGPU_VULKAN_TOPOLOGY_POINTS;
	case _primitive_lines: case _primitive_line_loop: return XGPU_VULKAN_TOPOLOGY_LINES;
	case _primitive_line_strip: return XGPU_VULKAN_TOPOLOGY_LINE_STRIP;
	case _primitive_triangle_strip: return XGPU_VULKAN_TOPOLOGY_TRIANGLE_STRIP;
	case _primitive_triangle_fan: return XGPU_VULKAN_TOPOLOGY_TRIANGLE_FAN;
	default: return XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	}
}

/* a draw's vertices and indices: the layout's attributes and the streams'
strides, the streams (bits of present), the inputs' values; count vertices,
or indices (16-bit: in host memory, copied into the ring, or in a buffer
range already, with their bytes for a loop's) */
struct draw_input
{
	const struct xgpu_vulkan_attribute *attributes;
	const uint16_t *strides;
	uint32_t present;
	struct vertex_source *sources;
	const float (*values)[4];
	uint16_t integers;
	uint32_t primitive, count;
	const uint16_t *indices;
	struct xgpu_vulkan_range index_range;
	int32_t vertex_offset;
	/* (display.prism_rt's capture: the indices' bytes as the CPU has them,
	the host's (cpu_indices) or the mirror's (index_segment at
	index_segment_offset, read through its copy); none) */
	const uint16_t *cpu_indices;
	const struct xgpu_vulkan_buffer *index_segment;
	uint32_t index_segment_offset;
};

/* the draw's indices in the ring: as they are, or a line loop made a list
of lines, which Vulkan has not */
static int indices_upload(const struct draw_input *input, struct xgpu_vulkan_draw *draw)
{
	uint16_t *to;
	uint32_t index, count = input->count;

	if (input->primitive == _primitive_line_loop)
	{
		if (count < 2 || count > 65536)
			return 0;
		to = xgpu_vulkan_upload(count * 2 * sizeof(*to), 16, &draw->indices);
		if (!to)
			return 0;
		for (index = 0; index < count; index++)
		{
			to[index * 2] = input->indices ? input->indices[index] : (uint16_t)index;
			to[index * 2 + 1] = input->indices ? input->indices[(index + 1) % count] : (uint16_t)((index + 1) % count);
		}
		draw->count = count * 2;
		return 1;
	}
	if (input->index_range.buffer)
	{
		draw->indices = input->index_range;
		return 1;
	}
	if (!input->indices)
		return 1;
	to = xgpu_vulkan_upload(count * 2, 16, &draw->indices);
	if (!to)
		return 0;
	memcpy(to, input->indices, count * 2);
	return 1;
}

/* A map's enumeration should exercise every native pipeline before play
(and again as a setting changes them: render_enumerate.c). Keep first-use
misses visible, including the key and layout that need it. A pipeline
missed is made on the compilers and its draws skipped until it is (a frame
or two), as Metal's are, never compiled on the render thread: a pipeline is
a compile of tens of milliseconds, and a burst of them waited for stopped
the frame for 230 ms. */
static void pipeline_missed(const struct xgpu_vulkan_pipeline_description *pipeline, uint64_t vertex_program)
{
	const struct xgpu_stream_pipeline_key *key = &stream.definition->key;

	stream.pipeline_misses++;
	host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: vertex %08x%08x, "
		"views %u/%u, layout %08x/%08x, key %08x (textures %u, coverage %u, threshold %u; lighting %u, "
		"occlusion %u, hdr %x, per-pixel %u, lights %u, samples %u/%u, colour %u, depth %u), total %u",
		(unsigned)(vertex_program >> 32), (unsigned)vertex_program, (unsigned)key->views,
		(unsigned)pipeline->view_mask, bytes_hash(pipeline->attributes, sizeof(pipeline->attributes)),
		bytes_hash(pipeline->strides, sizeof(pipeline->strides)), bytes_hash(key, sizeof(*key)),
		(unsigned)key->pixel.texture_modes, (unsigned)key->pixel.coverage_alpha,
		(unsigned)key->pixel.point_threshold, (unsigned)key->lighting, (unsigned)key->pixel.ambient_occlusion,
		(unsigned)key->pixel.hdr, (unsigned)key->pixel.per_pixel_lighting, (unsigned)key->pixel.dynamic_lights,
		(unsigned)key->samples, (unsigned)key->pixel.alpha_test_samples, (unsigned)key->color_format,
		(unsigned)key->depth_format, stream.pipeline_misses);
}

/* ... and shaders not made as the map was prepared, which a world
pipeline's draws (its stand-in's drawn until they are: world_wait) or a
twin's (nothing drawn) wait for */
static void shaders_missed(const char *whose, const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;

	stream.pipeline_misses++;
	host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: %s shaders, vertex %08x%08x, key %08x "
		"(lighting %u, occlusion %u), total %u", whose, (unsigned)key->vertex_program[1],
		(unsigned)key->vertex_program[0], bytes_hash(key, sizeof(*key)), (unsigned)key->lighting,
		(unsigned)key->pixel.ambient_occlusion, stream.pipeline_misses);
}

/* A native key can depend on backend state absent from the manifest.
Detailed traces retain every newly compiled description for comparison
with a later miss in this process; shader handles are process-local. */
static void pipeline_description_trace(const struct xgpu_vulkan_pipeline_description *pipeline,
	uint64_t vertex_program, const struct variant *variant)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *bytes = (const unsigned char *)pipeline;
	char description[sizeof(*pipeline) * 2 + 1];
	size_t index;

	if (!stream.trace_pipeline_descriptions)
		return;
	for (index = 0; index < sizeof(*pipeline); index++)
	{
		description[index * 2] = hex[bytes[index] >> 4];
		description[index * 2 + 1] = hex[bytes[index] & 15];
	}
	description[sizeof(*pipeline) * 2] = 0;
	host_logf(HOST_LOG_INFO, "vulkan: pipeline description: preparing=%d vertex=%08x%08x key=%08x "
		"integers=%x foveated=%u border=%u,%u,%u,%u native=%s", stream.preparing,
		(unsigned)(vertex_program >> 32), (unsigned)vertex_program,
		bytes_hash(&stream.definition->key, sizeof(stream.definition->key)),
		(unsigned)variant->integer_attributes, (unsigned)variant->foveated,
		(unsigned)variant->border[0], (unsigned)variant->border[1], (unsigned)variant->border[2],
		(unsigned)variant->border[3], description);
}

/* a VR effect's textures (xgpu_spirv.h): the stages' and past them the
scene's depth, the views' layers of the depth target drawn into (in a pass
that writes none of it: returns 1, the draw's reads_depth; or a multisampled
target's, resolved), and its bitmap's thickness (the texture cache's, baked
the first time: xgpu_vulkan_effects.h). Before the draw's uploads: the
resolve and the bake are ordered among the stream's work. */
static int effect_textures(struct xgpu_vulkan_texture textures[4])
{
	struct stream_target *depth = target_get(stream.depth);
	struct xgpu_vulkan_sampler_description sampler;
	int reads_depth = 0;

	memcpy(textures, stream.textures, sizeof(stream.textures));
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	/* (a flat screen's, display.soft_particles: its one layer, as the
	shader samples it: xgpu_spirv.c's effect_depth_arrayed) */
	textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].kind = stream.definition &&
		stream.definition->key.views == XGPU_MULTIVIEW_NONE ? XGPU_VULKAN_IMAGE_2D : XGPU_VULKAN_IMAGE_2D_ARRAY;
	textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].image = NULL;
	if (depth && depth->depth)
	{
		if (depth->multisampled && stream.samples)
			target_resolve(depth);
		else
			reads_depth = 1;
		textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].image = depth->image;
	}
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
	textures[XGPU_SPIRV_EFFECT_THICKNESS_BINDING].kind = XGPU_VULKAN_IMAGE_2D;
	textures[XGPU_SPIRV_EFFECT_THICKNESS_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	if (!stream.thickness_known || stream.thickness_serial != stream.textures_serial ||
		stream.thickness_epoch != xgpu_vulkan_textures_thickness_epoch() ||
		memcmp(&stream.thickness_stage, &stream.stages[0].stage, sizeof(stream.thickness_stage)))
	{
		stream.thickness = xgpu_vulkan_textures_thickness(&stream.stages[0].stage);
		stream.thickness_stage = stream.stages[0].stage;
		stream.thickness_serial = stream.textures_serial;
		/* (after the lookup, which may bake again) */
		stream.thickness_epoch = xgpu_vulkan_textures_thickness_epoch();
		stream.thickness_known = 1;
	}
	textures[XGPU_SPIRV_EFFECT_THICKNESS_BINDING].image = stream.thickness;
	return reads_depth;
}

/* a draw of the current pipeline, made and drawn: its shaders for the
draw's variant, its pipeline for the vertex layout, its textures and
uniforms, its vertices and indices; nothing if it cannot be drawn. Apart
(a world pipeline that has a stand-in): its shaders not made here, its
pipeline made apart from the draws (xgpu_vulkan_pipeline_ready), and FALSE
before anything is done where either is not made yet; else TRUE */
static int draw_pipeline(const struct draw_input *input, int apart)
{
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct xgpu_vulkan_draw draw;
	struct xgpu_vulkan_texture effect_draw_textures[4];
	struct stream_pipeline *entry;
	struct variant variant;
	uint32_t index, attempt;
	double traced;
	/* display.prism_models: what the draw is, by the part it is of
	(xgpu_vulkan_meshes.h), and whether its pieces are drawn by the
	pipeline's wide variant */
	int mesh_verdict = XGPU_VULKAN_MESHES_STOCK, mesh_wide = 0, mesh_nodes = -1, mesh_weight = -1;
	VkPipeline stock_pipeline = VK_NULL_HANDLE;
	uint32_t stock_bindings = 0;

	if (!stream.pipeline_id || !stream.definition || !input->count)
		return 1;
	entry = prepass.drawing ? prepass.drawing : shadow.drawing ? shadow.drawing : gbuffer.drawing ? gbuffer.drawing :
		&stream.pipelines[stream.pipeline_id];
	variant_current(&stream.definition->key, &variant);
	variant.integer_attributes = stream.definition->key.immediate ? 0 : input->integers;
	variant.shadow = shadow.drawing != NULL;
	variant.gbuffer = gbuffer.drawing ? gbuffer.kind : 0;
	variant.gbuffer_pack = gbuffer.drawing && gbuffer.pack;
	if (apart && (entry->state != XGPU_STREAM_PIPELINE_MADE || memcmp(&entry->variant, &variant, sizeof(variant))))
		return 0;
	if (!pipeline_shaders(entry, stream.definition, &variant))
		return 1;
	pipeline.vertex_shader = entry->vertex_shader;
	pipeline.pixel_shader = entry->pixel_shader;
	pipeline.primitive_class = primitive_class(input->primitive);
	memset(&draw, 0, sizeof(draw));
	for (index = 0; index < 16; index++)
	{
		const struct xgpu_vulkan_attribute *attribute = &input->attributes[index];

		if (!(entry->inputs & (1u << index)))
			continue;
		if (attribute->format != VK_FORMAT_UNDEFINED)
		{
			pipeline.attributes[index] = *attribute;
			pipeline.strides[attribute->binding] = input->strides[attribute->binding];
			draw.bindings |= 1u << attribute->binding;
		}
		else
		{
			/* (the input's value, every vertex the same: a NORMPACKED3
			input's, its value's bits) */
			pipeline.attributes[index].format = (stream.definition->key.packed_attributes & (1u << index)) &&
				!stream.definition->key.immediate ? VK_FORMAT_R32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
			pipeline.attributes[index].binding = XGPU_VULKAN_BINDING_CONSTANT;
			pipeline.attributes[index].offset = (uint16_t)(index * 16);
			pipeline.strides[XGPU_VULKAN_BINDING_CONSTANT] = 0;
			draw.bindings |= 1u << XGPU_VULKAN_BINDING_CONSTANT;
		}
	}
	/* (a binding the pipeline reads that has no stream: not drawn) */
	for (index = 0; index < 16; index++)
	{
		if ((draw.bindings & (1u << index)) && !(input->present & (1u << index)))
			return 1;
	}
	pipeline.view_mask = stream.views > 1 ? (uint8_t)((1u << stream.views) - 1) : 0;
	if (target_image(stream.color))
		pipeline.color_format = xgpu_vulkan_image_description(target_image(stream.color))->format;
	/* (display.hdr: the target's half floats read where it is drawn) */
	pipeline.color_read = pipeline.color_format == XGPU_VULKAN_FORMAT_RGBA16F && stream.capabilities.color_read &&
		XGPU_HDR_SHADER_BLENDS(stream.definition->key.pixel.hdr);
	pipeline.color_store = pipeline.color_read && entry->interlocked;
	/* (a twin in the pre-pass: into its inputs, one sample, nothing blended) */
	if (prepass.drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
	}
	/* (a G-buffer twin: into the G-buffer's words, one sample, nothing
	blended, its own depth) */
	if (gbuffer.drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.color2_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		/* (with its albedo target: written by a pack's twin alone) */
		pipeline.color3_format = gbuffer.albedo_bound ? XGPU_VULKAN_FORMAT_RGBA8 : XGPU_VULKAN_FORMAT_NONE;
		pipeline.color3_mask = gbuffer.albedo_bound && gbuffer.pack ? 15 : 0;
		pipeline.color_read = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
	}
	/* (a shadow twin: into an atlas's depth alone, one sample, both faces,
	nearer the sun wins) */
	if (shadow.drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_NONE;
		pipeline.color_read = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 0;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_test = 1;
		pipeline.depth_write = 1;
		pipeline.depth_function = XGPU_STREAM_COMPARE_LESS;
		pipeline.stencil_test = 0;
		pipeline.stencil_write_mask = 0;
		pipeline.cull = 0;
		pipeline.depth_bias = 0;
	}
#ifdef HALO_VR
	pipeline.depth_clamp = host_vulkan_vr_sky() != 0;
#endif
	{
		uint64_t before = xgpu_vulkan_pipeline_count();
		uint64_t vertex_program = stream.definition->key.vertex_program[0] |
			((uint64_t)stream.definition->key.vertex_program[1] << 32);

		if (stream.preparing)
			(void)xgpu_vulkan_pipeline_prepare(&pipeline);
		else if (apart)
			draw.pipeline = xgpu_vulkan_pipeline_ready(&pipeline);
		/* (a G-buffer twin made as it is first drawn, waited for: the
		G-buffer has every surface from its first frame, run after run) */
		else if (stream.prepared && !gbuffer.drawing)
			draw.pipeline = xgpu_vulkan_pipeline_ready(&pipeline);
		else
			draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
		if (xgpu_vulkan_pipeline_count() != before)
			pipeline_description_trace(&pipeline, vertex_program, &variant);
		/* (a world pipeline or a twin made apart too: its stand-in drawn,
		or nothing, until it is made, but missed all the same) */
		if (!stream.preparing && stream.prepared && xgpu_vulkan_pipeline_count() != before && !gbuffer.drawing)
			pipeline_missed(&pipeline, vertex_program);
		if (apart && !stream.preparing && !draw.pipeline)
			return 0;
	}
	if (stream.preparing)
	{
		/* Preparation needs the pipeline and resident textures. Transient
		vertex and uniform uploads cannot survive until play, and drawing
		the enumeration does not make either resource more ready. */
		traced = preparation_start();
		textures_bind();
		/* (a VR effect's bitmap's thickness baked now, as the map is
		prepared, not as it is first drawn in play) */
		if (entry->effect)
			(void)xgpu_vulkan_textures_thickness(&stream.stages[0].stage);
		preparation_end(0, traced);
		return 1;
	}
	if (!draw.pipeline)
		return 1;
	/* (display.prism_models: a part a mesh replaces, drawn as its pieces,
	or not at all; in the occlusion's pre-pass too, by the stock layout's
	swap (its twins have no wide variant): before, the pre-pass drew the
	stock part, so a remodel's pixels read the occlusion, distance and
	normal of CE's shape about them, a shell of its facings that shimmered
	as the upsample's nearest texel changed) */
	{
		mesh_verdict = xgpu_vulkan_meshes_verdict(&pipeline, draw.bindings,
			primitive_class(input->primitive) == XGPU_VULKAN_CLASS_TRIANGLES);
		if (mesh_verdict == XGPU_VULKAN_MESHES_SKIP)
			return 1;
		/* (with a material: the wide layout's pipeline, where it is made:
		the stock layout's but for the texture coordinates, two floats at
		byte 24 (uv0 over the base map scale, unclamped and whole) in place
		of the int16 coordinates, nodes and weight, which are constants then
		(node 0, weight 1); else the stock layout's swap) */
		if (!stream.mesh_wide)
			stream.mesh_wide = getenv("HALO_MESH_WIDE_OFF") ? 2 : 1;
		if (mesh_verdict == XGPU_VULKAN_MESHES_SWAP && stream.definition->key.pixel.material_pbr &&
			stream.mesh_wide == 1 && !prepass.drawing)
		{
			struct xgpu_vulkan_pipeline_description wide = pipeline;
			unsigned long special = stream.definition->key.immediate ? 0 :
				(unsigned long)stream.definition->key.packed_attributes | input->integers;
			VkPipeline made = VK_NULL_HANDLE;
			int uv = -1, nodes = -1, weight = -1;

			for (index = 0; index < 16; index++)
			{
				const struct xgpu_vulkan_attribute *attribute = &pipeline.attributes[index];

				if (!attribute->format || attribute->binding != 0)
					continue;
				if (attribute->offset == 24 && attribute->format == VK_FORMAT_R16G16_SNORM)
					uv = (int)index;
				else if (attribute->offset >= 24)
				{
					if (attribute->offset == 28 && attribute->format == VK_FORMAT_R8G8_UNORM && !(special & (1ul << index)))
						nodes = (int)index;
					else if (attribute->offset == 30 && attribute->format == VK_FORMAT_R16_SNORM &&
						!(special & (1ul << index)))
						weight = (int)index;
					else
						uv = -2;
				}
			}
			if (uv >= 0)
			{
				wide.attributes[uv].format = VK_FORMAT_R32G32_SFLOAT;
				if (nodes >= 0)
				{
					wide.attributes[nodes].format = VK_FORMAT_R32G32B32A32_SFLOAT;
					wide.attributes[nodes].binding = XGPU_VULKAN_BINDING_CONSTANT;
					wide.attributes[nodes].offset = (uint16_t)(nodes * 16);
				}
				if (weight >= 0)
				{
					wide.attributes[weight].format = VK_FORMAT_R32G32B32A32_SFLOAT;
					wide.attributes[weight].binding = XGPU_VULKAN_BINDING_CONSTANT;
					wide.attributes[weight].offset = (uint16_t)(weight * 16);
				}
				if (nodes >= 0 || weight >= 0)
					wide.strides[XGPU_VULKAN_BINDING_CONSTANT] = 0;
				made = stream.prepared ? xgpu_vulkan_pipeline_ready(&wide) : xgpu_vulkan_pipeline(&wide);
			}
			if (made)
			{
				stock_pipeline = draw.pipeline;
				stock_bindings = draw.bindings;
				draw.pipeline = made;
				if (nodes >= 0 || weight >= 0)
					draw.bindings |= 1u << XGPU_VULKAN_BINDING_CONSTANT;
				mesh_wide = 1;
				mesh_nodes = nodes;
				mesh_weight = weight;
			}
		}
	}
	draw.topology = primitive_topology(input->primitive);
	draw.count = input->count;
	draw.vertex_offset = input->vertex_offset;
	/* everything the draw reads of the ring in the same submission: an
	upload that submits the recording to make room begins them again */
	for (attempt = 0; attempt < 3; attempt++)
	{
		uint64_t serial;

		traced = preparation_start();
		textures_bind();
		if (entry->effect)
			draw.reads_depth = (uint8_t)effect_textures(effect_draw_textures);
		/* (display.prism_materials: the material's images looked up, its
		uniform marked where what is resident changed) */
		if (stream.definition->key.pixel.material_pbr && !prepass.drawing)
			material_resolve();
		preparation_end(0, traced);
		serial = xgpu_vulkan_serial();
		traced = preparation_start();
		if (!uniforms_update(entry))
		{
			preparation_end(1, traced);
			continue;
		}
		preparation_end(1, traced);
		traced = preparation_start();
		for (index = 0; index < 16; index++)
		{
			if ((draw.bindings & (1u << index)) && !source_range(&input->sources[index], &draw.vertices[index]))
			{
				preparation_end(2, traced);
				return 1;
			}
		}
		if (draw.bindings & (1u << XGPU_VULKAN_BINDING_CONSTANT))
		{
			void *to = xgpu_vulkan_upload(16 * 16, 16, &draw.vertices[XGPU_VULKAN_BINDING_CONSTANT]);

			if (!to)
			{
				preparation_end(2, traced);
				return 1;
			}
			memcpy(to, input->values, 16 * 16);
			/* (the wide layout's nodes and weight: node 0, weight 1, as the
			stock layout's two bytes and short read, the components they
			lack 0, 0, 1: the model's program takes the second node's weight
			as w - x) */
			if (mesh_wide && mesh_nodes >= 0)
			{
				memset((float *)to + mesh_nodes * 4, 0, 16);
				((float *)to)[mesh_nodes * 4 + 3] = 1.0f;
			}
			if (mesh_wide && mesh_weight >= 0)
			{
				memset((float *)to + mesh_weight * 4, 0, 16);
				((float *)to)[mesh_weight * 4] = 1.0f;
				((float *)to)[mesh_weight * 4 + 3] = 1.0f;
			}
		}
		if (!indices_upload(input, &draw))
		{
			preparation_end(2, traced);
			return 1;
		}
		/* (display.prism_models: the mesh skinned and the constants of its
		pieces, in the same submission; drawn stock where they cannot be) */
		if (mesh_verdict == XGPU_VULKAN_MESHES_SWAP &&
			!xgpu_vulkan_meshes_prepare((const float (*)[4])stream.constants, CONSTANTS_RANGE / 16, mesh_wide) &&
			serial == xgpu_vulkan_serial())
		{
			mesh_verdict = XGPU_VULKAN_MESHES_STOCK;
			xgpu_vulkan_meshes_note_drawn(0);
		}
		preparation_end(2, traced);
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3)
		return 1;
	/* (a swap drawn stock after all: by the stock pipeline, with its own
	bindings) */
	if (mesh_wide && mesh_verdict != XGPU_VULKAN_MESHES_SWAP)
	{
		draw.pipeline = stock_pipeline;
		draw.bindings = stock_bindings;
	}
	memcpy(draw.textures, stream.textures, sizeof(draw.textures));
	/* (display.prism_material_overlay's images, where its shader reads
	them) */
	draw.material_overlay = stream.definition->pixel_program.material_overlay != 0 && !prepass.drawing &&
		!shadow.drawing;
	if (draw.material_overlay)
		overlay_bind(draw.overlay);
	/* (display.prism_materials' images, where its shader reads them: the
	overlay's bindings written too, stand-ins where it has none) */
	draw.material = stream.definition->key.pixel.material_pbr != 0 && !prepass.drawing;
	if (draw.material)
	{
		if (!draw.material_overlay)
			memset(draw.overlay, 0, sizeof(draw.overlay));
		memcpy(draw.material_images, stream.material_images, sizeof(draw.material_images));
	}
	/* (a pack's twin's maps, in the same bindings) */
	if (gbuffer.drawing && gbuffer.pack)
	{
		draw.material = 1;
		if (!draw.material_overlay)
			memset(draw.overlay, 0, sizeof(draw.overlay));
		memcpy(draw.material_images, gbuffer.pack_images, sizeof(draw.material_images));
	}
	draw.constants = stream.constants_range;
	draw.uniforms = stream.uniforms_range;
	draw.dynamic = &stream.dynamic;
	draw.dynamic_lights = stream.definition->pixel_program.dynamic_lights != 0;
	/* (display.ambient_occlusion "world"'s set: its light, or PRISM v2's
	shadows, which trace its cascades: xgpu.h) */
	draw.ambient_occlusion = stream.definition->pixel_program.ambient_occlusion != 0 ||
		(XGPU_PRISM_SHADOWS_TRACES(stream.definition->pixel_program.prism_lighting) && draw.material_overlay);
	draw.reads_color = pipeline.color_read;
	/* (display.prism_shadows "cascaded": the sun's shadows read, as
	xgpu_spirv.c's pixel shader declares them: a model's with the overlay, a
	lightmap pass's) */
	{
		const struct xgpu_stream_pixel_program *program = &stream.definition->pixel_program;

		draw.prism_shadows = XGPU_PRISM_SHADOWS_OF(program->prism_lighting) == XGPU_PRISM_SHADOWS_CASCADED &&
			!prepass.drawing && !shadow.drawing;
		shadow.receivers += draw.prism_shadows;
	}
	draw.stores_color = pipeline.color_store;
	{
		const struct xgpu_stream_pipeline_key *key = &stream.definition->key;

		draw.kind[0] = stream.definition->pixel_program.ambient_occlusion;
		draw.kind[1] = key->lighting;
		draw.kind[2] = stream.definition->pixel_program.per_pixel_lighting;
		draw.kind[3] = (uint8_t)(XGPU_VULKAN_DRAW_GAME | (key->depth_write ? 1 : 0) | (key->blend ? 2 : 0) |
			(stream.definition->pixel_program.dynamic_lights ? 4 : 0));

		draw.writes_depth = (key->depth_test && key->depth_write && !entry->effect_tests_depth) ||
			(key->stencil_test && key->stencil_write_mask &&
			(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
			key->stencil_pass != XGPU_STENCIL_KEEP));
	}
	if (entry->effect)
		memcpy(draw.textures, effect_draw_textures, sizeof(draw.textures));
	/* (a multisampled depth target written: resolved again for the
	effects that sample it; none of the game's targets by the pre-pass) */
	if (!prepass.drawing && !shadow.drawing && draw.writes_depth && stream.samples && target_get(stream.depth) &&
		target_get(stream.depth)->multisampled)
		target_get(stream.depth)->unresolved = 1;
	if (!prepass.drawing && !shadow.drawing && !gbuffer.drawing && target_get(stream.color))
		target_get(stream.color)->written++;
	traced = preparation_start();
	if (mesh_verdict == XGPU_VULKAN_MESHES_SWAP)
	{
		struct xgpu_vulkan_draw piece;
		uint32_t piece_index;

		for (piece_index = 0; piece = draw, xgpu_vulkan_meshes_piece(piece_index, &piece); piece_index++)
			xgpu_vulkan_draw(&piece);
	}
	else
		xgpu_vulkan_draw(&draw);
	preparation_end(3, traced);
	return 1;
}

/* display.ambient_occlusion "world": a world pipeline's shaders to be made
after the load, in this variant (once) */
static void world_wait(uint32_t id, const struct variant *variant)
{
	uint32_t index;

	for (index = 0; index < stream.world_waiting_count; index++)
	{
		if (stream.world_waiting[index].id == id && !memcmp(&stream.world_waiting[index].variant, variant,
			sizeof(*variant)))
		{
			return;
		}
	}
	if (stream.world_waiting_count == WORLD_WAITING_MOST)
		return;
	/* (its shaders not made as the map was prepared: a miss, as a
	pipeline's) */
	if (stream.prepared && !stream.preparing)
		shaders_missed("a world pipeline's", stream.definition);
	stream.world_waiting[stream.world_waiting_count].id = (uint16_t)id;
	stream.world_waiting[stream.world_waiting_count].variant = *variant;
	stream.world_waiting_count++;
}

/* (each frame, never while a map is prepared) a few of the world
pipelines' shaders made; their pipelines are made apart from the draws as
they are next drawn (draw_pipeline) */
static void world_make_some(void)
{
	uint32_t made = 0;

	while (stream.world_waiting_count && made < WORLD_MADE_A_FRAME && !stream.preparing)
	{
		uint32_t id = stream.world_waiting[0].id;
		struct variant variant = stream.world_waiting[0].variant;
		struct stream_pipeline *entry = &stream.pipelines[id];

		memmove(&stream.world_waiting[0], &stream.world_waiting[1],
			(stream.world_waiting_count - 1) * sizeof(stream.world_waiting[0]));
		stream.world_waiting_count--;
		if (!stream.stand_ins[id] || !stream.definitions[id] || entry->state == XGPU_STREAM_PIPELINE_FAILED ||
			(entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, &variant, sizeof(variant))))
		{
			continue;
		}
		pipeline_shaders(entry, stream.definitions[id], &variant);
		made++;
	}
}

/* a draw: with a world pipeline that has a stand-in, the world's where it
is made, else the stand-in's (and the world's made after the load); every
other with its own */
static void prepass_draw(const struct draw_input *input);
static void shadow_draw(const struct draw_input *input);
static void gbuffer_draw(const struct draw_input *input);

/* (a map prepared, where its draws are the pre-pass's in play: the draw's
twin made too) */
static void prepass_twin_prepare(const struct draw_input *input)
{
	if (stream.preparing && prepass.twins)
		prepass_draw(input);
}

static void water_begin_pending(void);

static void draw_input(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id, stand_in = id ? stream.stand_ins[id] : 0;
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_vulkan_pipeline_description pipeline;

	/* (the pre-pass: the twins of the draws with the world's light, read
	from their pixels, alone) */
	if (prepass.active)
	{
		prepass_draw(input);
		return;
	}
	/* (display.prism_shadows "cascaded"'s pass: the casters' twins alone) */
	if (shadow.active)
	{
		shadow_draw(input);
		return;
	}
	/* (display.lighting "ce_deferred"'s G-buffer pass: the opaque draws'
	twins alone; nothing into the window after a view's resolve) */
	if (gbuffer.active)
	{
		gbuffer_draw(input);
		return;
	}
	if (deferred.hold && stream.color == deferred.color)
		return;
	/* (the terrain overhaul's water layer: a group's first capture draw,
	its targets bound now, takes what is behind the water first) */
	water_begin_pending();
	if (!stand_in || !definition || !world_definition(definition) || !stream.definitions[stand_in])
	{
		draw_pipeline(input, 0);
		prepass_twin_prepare(input);
		return;
	}
	/* (a map prepared: the world's pipeline made as the others, and its
	twin; its stand-in only where its shaders cannot be made) */
	if (stream.preparing)
	{
		draw_pipeline(input, 0);
		if (stream.pipelines[id].state != XGPU_STREAM_PIPELINE_FAILED)
		{
			prepass_twin_prepare(input);
			return;
		}
	}
	else if (draw_pipeline(input, 1))
	{
		return;
	}
	{
		struct variant variant;

		variant_current(&definition->key, &variant);
		variant.integer_attributes = definition->key.immediate ? 0 : input->integers;
		world_wait(id, &variant);
	}
	pipeline = stream.pipeline;
	if (stream_pipeline(NULL, stand_in, stream.definitions[stand_in]))
		draw_pipeline(input, 0);
	stream.pipeline_id = id;
	stream.definition = definition;
	stream.pipeline = pipeline;
}

/* the draws of set_vertices's input */
static void input_streams(struct draw_input *input, uint32_t primitive, uint32_t count)
{
	memset(input, 0, sizeof(*input));
	input->attributes = stream.attributes;
	input->strides = stream.strides;
	input->present = stream.present;
	input->sources = stream.streams;
	input->values = (const float (*)[4])stream.constant_attributes;
	input->integers = stream.integer_attributes;
	input->primitive = primitive;
	input->count = count;
}

static void stream_draw(void *context, const struct xgpu_stream_draw *record)
{
	struct draw_input input;

	(void)context;
	input_streams(&input, record->primitive, record->count);
	draw_input(&input);
}

static void stream_draw_indices(void *context, const struct xgpu_stream_draw_indices *record)
{
	struct draw_input input;

	(void)context;
	input_streams(&input, record->primitive, record->count);
	input.indices = host_pointer(record->indices);
	if (!input.indices)
		return;
	input.cpu_indices = input.indices;
	draw_input(&input);
}

static void stream_draw_indexed(void *context, const struct xgpu_stream_draw_indexed *record)
{
	struct draw_input input;

	(void)context;
	input_streams(&input, record->primitive, record->count);
	if (record->segment >= 0)
	{
		struct xgpu_vulkan_buffer *buffer = segment_buffer(record->segment);

		if ((uint64_t)record->offset + record->count * 2 > MIRROR_SEGMENT_SIZE || !buffer || (record->offset & 1))
			return;
		input.index_range.buffer = xgpu_vulkan_buffer_handle(buffer);
		input.index_range.offset = record->offset;
		input.index_segment = buffer;
		input.index_segment_offset = record->offset;
		/* (a loop's indices, made into a list, are read from the mirror's
		bytes; others are not read) */
		if (record->primitive == _primitive_line_loop)
			input.indices = (const uint16_t *)((const unsigned char *)xgpu_vulkan_buffer_contents(buffer) +
				record->offset);
	}
	else
	{
		input.indices = host_pointer(record->indices);
		if (!input.indices)
			return;
		input.cpu_indices = input.indices;
	}
	/* (the streams start at vertex minimum) */
	input.vertex_offset = -(int32_t)record->minimum;
	draw_input(&input);
}

static void stream_draw_immediate(void *context, const struct xgpu_stream_draw_immediate *record,
	const float (*attributes)[4])
{
	struct xgpu_vulkan_attribute layout[16];
	uint16_t strides[16];
	struct vertex_source sources[16];
	struct draw_input input;
	uint32_t index, written = 0;

	(void)context;
	memset(layout, 0, sizeof(layout));
	memset(strides, 0, sizeof(strides));
	memset(sources, 0, sizeof(sources));
	/* the registers written, a vec4 each, in order; the rest from their
	values */
	for (index = 0; index < 16; index++)
	{
		if (record->written & (1u << index))
		{
			layout[index].format = VK_FORMAT_R32G32B32A32_SFLOAT;
			layout[index].binding = 0;
			layout[index].offset = (uint16_t)(written++ * 16);
		}
	}
	if (!written || !record->count)
		return;
	strides[0] = (uint16_t)(written * 16);
	sources[0].data = host_pointer(record->vertices);
	sources[0].bytes = record->count * written * 16;
	memset(&input, 0, sizeof(input));
	input.attributes = layout;
	input.strides = strides;
	input.present = 1;
	input.sources = sources;
	input.values = attributes;
	input.primitive = record->primitive;
	if (record->indices && record->index_count)
	{
		input.indices = host_pointer(record->indices);
		input.count = record->index_count;
	}
	else
	{
		input.count = record->count;
	}
	draw_input(&input);
}

/* ---------- the enhanced dynamic lights (display.dynamic_lights; xgpu.h)

The front end works out the frame's lights and the grid's cells
(d3d8_device.c); the block and the cells are the draw set's (xgpu_vulkan.c),
written in the stream's order, and the glows are drawn here. */

#define DYNAMIC_LIGHTS_CELLS_SIZE XGPU_DYNAMIC_LIGHTS_CELLS_BYTES

_Static_assert(XGPU_DYNAMIC_LIGHTS_GRID_X == 32 && XGPU_DYNAMIC_LIGHTS_GRID_Y == 32 &&
	XGPU_DYNAMIC_LIGHTS_GRID_Z + 1 == XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES &&
	XGPU_DYNAMIC_LIGHTS_WORLD_SLICES == XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_SLICES &&
	XGPU_DYNAMIC_LIGHTS_WORLD_TEXELS == XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS, "the dynamic lights' texture");

_Static_assert(sizeof(struct xgpu_stream_dynamic_lights_block) == sizeof(struct xgpu_dynamic_lights_block),
	"the dynamic lights' block");

/* a glow's vertex: its light's middle and the glow's size, its color, the
corner (xgpu_spirv.h) */
struct halo_vertex
{
	float middle[4];
	float color[4];
	float corner[2];
};

static int stream_dynamic_lights_prepare(void *context)
{
	(void)context;
	/* (made with the device: xgpu_vulkan.c draw_set_make) */
	return 1;
}

/* the world as the GPU has it (xgpu_dynamic_lights_world.h), and the
cells as the GPU has them: the stream's changes applied, with the lights
the world is walked for (made each frame) */
static struct xgpu_dynamic_lights_world lights_world;
static unsigned char *lights_cells;

typedef uint64_t __attribute__((may_alias)) lights_word;

/* whether bytes bytes (a multiple of 16) at a and b are the same: their
words' differences or'd, which the compiler makes vector instructions of
(a C library's memcmp may go a byte at a time) */
static int lights_same(const void *a, const void *b, uint32_t bytes)
{
	const lights_word *x = a, *y = b;
	uint64_t difference = 0;
	uint32_t index;

	for (index = 0; index < bytes / 8; index++)
		difference |= x[index] ^ y[index];
	return !difference;
}

/* the bytes from *low to *high of the cells kept, and of the frame's (b,
which starts at base), narrowed to those from the first texel that differs
to the last (none: *low == *high), a row of 32 texels at a time first */
static void lights_changed(const unsigned char *b, uint32_t base, uint32_t *low, uint32_t *high)
{
	uint32_t from = *low, to = *high;

	while (from + 512 <= to && lights_same(lights_cells + from, b + from - base, 512))
		from += 512;
	while (from < to && lights_same(lights_cells + from, b + from - base, 16))
		from += 16;
	while (to >= from + 512 && lights_same(lights_cells + to - 512, b + to - 512 - base, 512))
		to -= 512;
	while (to > from && lights_same(lights_cells + to - 16, b + to - 16 - base, 16))
		to -= 16;
	*low = from;
	*high = to;
}

/* the frame's cells (the bytes from offset, size of them, as they are
now: the stream's version 22's the whole, a change only those that
changed) into the GPU's: only the bytes from the first texel that changed
to the last that did copied and uploaded, the walk's texels (made here,
not sent) left out of the comparison and made again */
static void dynamic_lights_cells(const struct xgpu_stream_dynamic_lights_block *block, uint32_t count,
	uint32_t offset, uint32_t size, const unsigned char *cells)
{
	enum
	{
		WALK = XGPU_DYNAMIC_LIGHTS_WORLD_WALK_TEXEL * 16,
		WALK_END = WALK + 8 * sizeof(uint32_t),
	};
	uint32_t first = DYNAMIC_LIGHTS_CELLS_SIZE, end = 0, part;
	uint32_t walk[8];

	if (!lights_cells)
		lights_cells = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);
	if (!lights_cells)
	{
		/* (as they come, without the world's walk) */
		if (!offset && size == DYNAMIC_LIGHTS_CELLS_SIZE)
			xgpu_vulkan_dynamic_lights_upload(block, sizeof(*block), cells, 0, DYNAMIC_LIGHTS_CELLS_SIZE);
		return;
	}
	/* (the parts before and after the walk's texels) */
	for (part = 0; part < 2 && size; part++)
	{
		uint32_t low = part ? (offset > WALK_END ? offset : WALK_END) : offset;
		uint32_t high = part ? offset + size : (offset + size < WALK ? offset + size : WALK);

		if (low >= high)
			continue;
		lights_changed(cells, offset, &low, &high);
		if (low < high)
		{
			memcpy(lights_cells + low, cells + low - offset, high - low);
			if (low < first)
				first = low;
			if (high > end)
				end = high;
		}
	}
	xgpu_dynamic_lights_world_walked(&lights_world, (const float (*)[4])block, count, lights_cells, walk);
	if (memcmp(lights_cells + WALK, walk, sizeof(walk)))
	{
		memcpy(lights_cells + WALK, walk, sizeof(walk));
		if (WALK < first)
			first = WALK;
		if (WALK_END > end)
			end = WALK_END;
	}
	xgpu_vulkan_dynamic_lights_upload(block, sizeof(*block), lights_cells, first < end ? first : 0, first < end ? end : 0);
}

static void stream_dynamic_lights_upload(void *context, const struct xgpu_stream_dynamic_lights_upload *record)
{
	const void *cells = host_pointer(record->cells);

	(void)context;
	if (!cells || record->size != DYNAMIC_LIGHTS_CELLS_SIZE)
		return;
	dynamic_lights_cells(&record->block, record->count, 0, DYNAMIC_LIGHTS_CELLS_SIZE, cells);
}

static void stream_dynamic_lights_change(void *context, const struct xgpu_stream_dynamic_lights_change *record)
{
	const void *cells = record->size ? host_pointer(record->cells) : NULL;

	(void)context;
	if (record->size && !cells)
		return;
	dynamic_lights_cells(&record->block, record->count, record->offset, record->size, cells);
}

static void stream_dynamic_lights_world(void *context, const struct xgpu_stream_dynamic_lights_world *record)
{
	const void *texels = host_pointer(record->texels);

	(void)context;
	if (!texels || !record->count || record->count > XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS)
		return;
	if (!xgpu_dynamic_lights_world_convert(&lights_world, (const uint32_t (*)[4])texels, record->count))
		host_logf(HOST_LOG_WARN, "vulkan: the dynamic lights' world (%u texels) could not be made: its lights reach "
			"every cluster", record->count);
	else if (lights_world.game_nodes)
		host_logf(HOST_LOG_INFO, "vulkan: the dynamic lights' world: %u nodes, %u deep (the game's %u, %u deep)",
			lights_world.nodes, lights_world.depth, lights_world.game_nodes, lights_world.game_depth);
	if (lights_world.count)
		xgpu_vulkan_dynamic_lights_world(lights_world.texels, lights_world.count);
}

/* a glow's shaders for its layers' slot (0: the screen's target, 1: the VR
mode's eyes, 2: its eyes foveated: there, the light the bolt scatters toward
each eye), made the first time; 0 if they cannot be */
static int halo_shaders(int slot)
{
	static const char *const names[3] = { "halo", "glow_view1", "glow_view1_fovea1" };
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	char name[32];

	if (stream.halo_vertex[slot] && stream.halo_pixel[slot])
		return 1;
	if (stream.halo_failed[slot])
		return 0;
	stream.halo_failed[slot] = 1;
	memset(&options, 0, sizeof(options));
	options.multiview = slot ? XGPU_MULTIVIEW_EYES : XGPU_MULTIVIEW_NONE;
	options.foveated = slot == 2;
	options.effect = slot ? XGPU_SPIRV_EFFECT_SOFT : XGPU_SPIRV_EFFECT_NONE;
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	if (xgpu_spirv_halo_vertex_shader(&options, &module))
	{
		snprintf(name, sizeof(name), "%s_vertex", names[slot]);
		shader_dump(name, &module);
		stream.halo_vertex[slot] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (xgpu_spirv_halo_pixel_shader(&options, &module))
	{
		snprintf(name, sizeof(name), "%s_pixel", names[slot]);
		shader_dump(name, &module);
		stream.halo_pixel[slot] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (!stream.halo_vertex[slot] || !stream.halo_pixel[slot])
	{
		host_logf(HOST_LOG_WARN, "vulkan: the dynamic lights' glows' shaders cannot be made");
		return 0;
	}
	stream.halo_failed[slot] = 0;
	return 1;
}

/* the depth buffer's value for a distance from the camera, alpha + beta /
distance (beta less than 0: nearer, less), from two points ahead; and the
softness, world units */
static void halo_depth_parameters(const struct xgpu_stream_dynamic_lights_halos *record, float parameters[4])
{
	const float (*c)[4] = (const float (*)[4])record->projection;
	float forward[3], z[2], w[2], a, b, scale_z, near_z, far_z, length;
	int point, axis;

	/* (the camera's forward: the projection's w row) */
	for (axis = 0; axis < 3; axis++)
		forward[axis] = c[3][axis];
	length = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	for (point = 0; point < 2; point++)
	{
		float t = point ? 64.0f : 1.0f;
		float p[3];

		for (axis = 0; axis < 3; axis++)
			p[axis] = record->camera[axis] + forward[axis] / (length > 0.0f ? length : 1.0f) * t;
		z[point] = c[2][0] * p[0] + c[2][1] * p[1] + c[2][2] * p[2] + c[2][3];
		w[point] = c[3][0] * p[0] + c[3][1] * p[1] + c[3][2] * p[2] + c[3][3];
	}
	b = (z[0] / w[0] - z[1] / w[1]) / (1.0f / w[0] - 1.0f / w[1]);
	a = z[0] / w[0] - b / w[0];
	scale_z = record->viewport_scale[2] != 0.0f ? record->viewport_scale[2] : 1.0f;
	near_z = stream.dynamic.depth_range[0] >= 0.0f && stream.dynamic.depth_range[0] <= 1.0f ?
		stream.dynamic.depth_range[0] : 0.0f;
	far_z = stream.dynamic.depth_range[1] >= 0.0f && stream.dynamic.depth_range[1] <= 1.0f ?
		stream.dynamic.depth_range[1] : 1.0f;
	parameters[0] = near_z + (far_z - near_z) * (a * c[4][2] + c[5][2] - record->viewport_offset[2]) / scale_z;
	parameters[1] = (far_z - near_z) * b * c[4][2] / scale_z;
	parameters[2] = record->softness;
	parameters[3] = 0.0f;
}

/* the VR mode's glows' constants and uniforms (xgpu_spirv.h): each view's
clip transform, unprojection and eye; the head's centre and the distance
ahead of it of the quad drawn with the head in a glow (three times the near
plane's), its right, up and forward (the world's projection's w row). 0 if
the views cannot be made. */
static int glow_constants(const struct xgpu_stream_dynamic_lights_halos *record, struct xgpu_spirv_uniforms *uniforms,
	float (*constants)[4])
{
	float clip[4][4][4], forward[3], length, near_point[4], ahead = 0.0f;
	const float (*unproject)[4] = (const float (*)[4])uniforms->effect_unproject[0];
	int views = effect_views(uniforms, (const float (*)[4])record->projection, record->viewport_scale,
		record->viewport_offset, record->screen_offset, 0, uniforms->effect_unproject, uniforms->effect_eye, clip), view, row,
		axis;

	if (!views)
		return 0;
	for (view = 0; view < views; view++)
		for (row = 0; row < 4; row++)
			memcpy(constants[XGPU_SPIRV_GLOW_CLIP + view * 4 + row], clip[view][row], sizeof(clip[0][0]));
	/* the near plane's distance: the middle pixel at the least depth */
	for (axis = 0; axis < 4; axis++)
		near_point[axis] = unproject[0][axis] * ((float)stream.dynamic.viewport[0] + 0.5f * stream.dynamic.viewport[2]) +
			unproject[1][axis] * ((float)stream.dynamic.viewport[1] + 0.5f * stream.dynamic.viewport[3]) +
			unproject[2][axis] * (stream.dynamic.depth_range[0] >= 0.0f && stream.dynamic.depth_range[0] <= 1.0f ?
			stream.dynamic.depth_range[0] : 0.0f) + unproject[3][axis];
	if (near_point[3] != 0.0f)
	{
		for (axis = 0; axis < 3; axis++)
		{
			float offset = near_point[axis] / near_point[3] - uniforms->effect_eye[0][axis];

			ahead += offset * offset;
		}
		ahead = sqrtf(ahead);
	}
	ahead = 3.0f * ahead > 0.01f ? 3.0f * ahead : 0.01f;
	memcpy(constants[XGPU_SPIRV_GLOW_HEAD], record->camera, sizeof(record->camera));
	constants[XGPU_SPIRV_GLOW_HEAD][3] = ahead;
	memcpy(constants[XGPU_SPIRV_GLOW_AXES], record->camera_right, sizeof(record->camera_right));
	memcpy(constants[XGPU_SPIRV_GLOW_AXES + 1], record->camera_up, sizeof(record->camera_up));
	for (axis = 0; axis < 3; axis++)
		forward[axis] = record->projection[3][axis];
	length = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	for (axis = 0; axis < 3; axis++)
		constants[XGPU_SPIRV_GLOW_AXES + 2][axis] = length > 0.0f ? forward[axis] / length : 0.0f;
	return 1;
}

/* the glows of the frame's bolts' lights, into the 3D view, after its
transparent geometry: added to what is there (not its alpha), into the
target without its depth, which the shader samples (resolved, where it is
multisampled), in each of the target's layers (the VR mode's eyes and
insets, in one multiview pass). In the VR mode's eyes the depth stays bound,
untested and unwritten, so that the glows are drawn in the pass the effects
sample the depth in (xgpu_vulkan_draw's reads_depth), where they were drawn
last, without a pass of their own (on a tiled GPU, the target's pixels
written out and read back) */
static void stream_dynamic_lights_halos(void *context, const struct xgpu_stream_dynamic_lights_halos *record)
{
	static const float corners[6][2] =
	{
		{ -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f },
	};
	struct stream_target *color = target_get(record->color), *depth = target_get(record->depth);
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_sampler_description sampler;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	uint32_t layers = record->layers > 1 ? (uint32_t)record->layers : 1, attempt;
	int slot = layers == 1 ? 0 : layers == 2 ? 1 : 2, halo, corner, merged;
	uint64_t before;

	(void)context;
	if (!color || !depth || color->depth || !depth->depth || record->count <= 0 ||
		(layers != 1 && layers != 2 && layers != 4) || color->layers != layers || depth->layers != layers ||
		!halo_shaders(slot))
		return;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.vertex_shader = stream.halo_vertex[slot];
	pipeline.pixel_shader = stream.halo_pixel[slot];
	pipeline.attributes[XGPU_SPIRV_HALO_MIDDLE].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_MIDDLE].offset = (uint16_t)offsetof(struct halo_vertex, middle);
	pipeline.attributes[XGPU_SPIRV_HALO_COLOR].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_COLOR].offset = (uint16_t)offsetof(struct halo_vertex, color);
	pipeline.attributes[XGPU_SPIRV_HALO_CORNER].format = VK_FORMAT_R32G32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_CORNER].offset = (uint16_t)offsetof(struct halo_vertex, corner);
	pipeline.strides[0] = (uint16_t)sizeof(struct halo_vertex);
	pipeline.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline.blend = 1;
	pipeline.blend_source = pipeline.blend_destination = XGPU_BLEND_ONE;
	pipeline.blend_operation = XGPU_BLEND_ADD;
	pipeline.color_mask = 7;
	pipeline.color_format = xgpu_vulkan_image_description(color->image)->format;
	pipeline.samples = (uint8_t)(color->multisampled ? color->samples : 1);
	pipeline.view_mask = layers > 1 ? (uint8_t)((1u << layers) - 1) : 0;
	/* (the VR mode's eyes: drawn with the depth attachment bound, untested
	and unwritten, which the shader samples, as the effects draw: in their
	pass where they were the last drawn, not one of its own) */
	merged = layers > 1 && !color->multisampled && !depth->multisampled;
	if (merged)
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
	before = xgpu_vulkan_pipeline_count();
	if (stream.preparing)
	{
		/* (made as the map loads, as the game's pipelines are) */
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
		return;
	}
	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
	if (stream.prepared && xgpu_vulkan_pipeline_count() != before)
	{
		stream.pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: the dynamic lights' glows, views %u, "
			"samples %u, total %u", (unsigned)layers, (unsigned)pipeline.samples, stream.pipeline_misses);
	}
	if (!draw.pipeline)
		return;
	/* the depth the scene was drawn with, in its texture (its own sampler:
	no filter) */
	target_resolve(depth);
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	draw.textures[0].image = depth->image;
	draw.textures[0].kind = layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = xgpu_vulkan_sampler(&sampler);
	/* (the viewport and depth range the 3D view was drawn with, and no
	scissor) */
	dynamic = stream.dynamic;
	memset(dynamic.scissor, 0, sizeof(dynamic.scissor));
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = (uint32_t)record->count * 6;
	draw.bindings = 1;
	/* the glows' corners, the world's projection, the camera's axes and the
	depth's parameters, and the uniforms, all in the same submission */
	for (attempt = 0; attempt < 3; attempt++)
	{
		uint64_t serial = xgpu_vulkan_serial();
		struct halo_vertex *vertices = xgpu_vulkan_upload(draw.count * (uint32_t)sizeof(*vertices), 16, &draw.vertices[0]);
		float (*constants)[4] = xgpu_vulkan_upload(CONSTANTS_RANGE, 256, &draw.constants);
		struct xgpu_spirv_uniforms *uniforms = xgpu_vulkan_upload(UNIFORMS_RANGE, 256, &draw.uniforms);

		if (!vertices || !constants || !uniforms)
			return;
		if (serial != xgpu_vulkan_serial())
			continue;
		for (halo = 0; halo < record->count; halo++)
		{
			for (corner = 0; corner < 6; corner++)
			{
				struct halo_vertex *vertex = &vertices[halo * 6 + corner];

				memcpy(vertex->middle, record->halos[halo * 2], sizeof(vertex->middle));
				memcpy(vertex->color, record->halos[halo * 2 + 1], sizeof(vertex->color));
				vertex->corner[0] = corners[corner][0];
				vertex->corner[1] = corners[corner][1];
			}
		}
		memset(constants, 0, CONSTANTS_RANGE);
		memcpy(constants[XGPU_SPIRV_HALO_PROJECTION], record->projection, sizeof(record->projection));
		memcpy(constants[XGPU_SPIRV_HALO_CAMERA_AXES], record->camera_right, sizeof(record->camera_right));
		memcpy(constants[XGPU_SPIRV_HALO_CAMERA_AXES + 1], record->camera_up, sizeof(record->camera_up));
		halo_depth_parameters(record, constants[XGPU_SPIRV_HALO_DEPTH]);
		memset(uniforms, 0, sizeof(*uniforms));
		memcpy(uniforms->viewport_scale, record->viewport_scale, sizeof(uniforms->viewport_scale));
		memcpy(uniforms->viewport_offset, record->viewport_offset, sizeof(uniforms->viewport_offset));
		uniforms->screen_offset = record->screen_offset;
#ifdef HALO_VR
		host_vulkan_vr_uniforms(uniforms, dynamic.viewport);
#endif
		if (layers > 1 && !glow_constants(record, uniforms, constants))
			return;
		break;
	}
	if (attempt == 3)
		return;
	if (color->multisampled)
		color->unresolved = 1;
	color->written++;
	xgpu_vulkan_set_target_views(color->multisampled ? color->multisampled : color->image, merged ? depth->image : NULL,
		0, layers);
	draw.reads_depth = (uint8_t)merged;
	xgpu_vulkan_draw(&draw);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* ---------- anti-aliasing (display.anti_aliasing; xgpu_vulkan_post.c) */

static void stream_anti_aliasing_prepare(void *context, uint32_t smaa)
{
	(void)context;
	/* (made as the setting is chosen: the front end chooses it between
	frames; queued as a map is prepared; logged if they cannot be; for
	display.hdr's half floats too, while the frames are HDR) */
	(void)xgpu_vulkan_post_prepare(smaa != 0, XGPU_VULKAN_FORMAT_BGRA8, stream.preparing);
	if (stream.capabilities.deep_sdr)
		(void)xgpu_vulkan_post_prepare(smaa != 0, XGPU_VULKAN_FORMAT_RGBA16, stream.preparing);
	if (stream.hdr_active)
		(void)xgpu_vulkan_post_prepare(smaa != 0, XGPU_VULKAN_FORMAT_RGBA16F, stream.preparing);
}

/* FXAA or SMAA over a window's 3D view, before the HUD and menus are drawn
over it: the target's texture, its first layer (the front end no longer
multisamples the target, from just before the record: a target still
multisampled would have its pixels resolved over the passes') */
static void stream_anti_alias(void *context, const struct xgpu_stream_anti_alias *record)
{
	struct stream_target *target = target_get(record->target);

	(void)context;
	if (!target || target->depth)
		return;
	if (stream.preparing)
	{
		/* (made as the map loads, as the game's pipelines are) */
		(void)xgpu_vulkan_post_prepare(record->smaa != 0, target->format, 1);
		return;
	}
	if (target->multisampled)
		return;
	target->written++;
	xgpu_vulkan_pass_owner(record->smaa ? PASS_OWNER_SMAA : PASS_OWNER_FXAA);
	xgpu_vulkan_post_anti_alias(record->smaa != 0, target->image, 0, record->corners);
	xgpu_vulkan_pass_owner(NULL);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* display.panini over a window's 3D view, after its anti-aliasing and
before the HUD: the target's texture, its first layer. A multisampled
target stays multisampled, the HUD's draws going on into its samples: its
pixels resolved for the pass to read, and the pass drawn into its samples,
which the frame's end resolves (the front end changes a target's samples
only between frames: an attachment made again mid-frame would lose the
view) */
static void stream_panini(void *context, const struct xgpu_stream_panini *record)
{
	struct stream_target *target = target_get(record->target);
	struct xgpu_vulkan_image *into;

	(void)context;
	if (!target || target->depth || target->layers > 1)
		return;
	into = target->multisampled ? target->multisampled : target->image;
	if (stream.preparing)
	{
		/* (made as the map loads, as the game's pipelines are) */
		(void)xgpu_vulkan_post_panini_prepare(target->format, xgpu_vulkan_image_description(into)->samples, 1);
		return;
	}
	xgpu_vulkan_pass_owner(PASS_OWNER_PANINI);
	target_resolve(target);
	target->written++;
	if (xgpu_vulkan_post_panini(target->image, into, 0, record->corners, record->projection) &&
		into == target->multisampled)
		target->unresolved = 1;
	xgpu_vulkan_pass_owner(NULL);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* ---------- display.upscaler (xgpu_stream.h's UPSCALE; xgpu_vulkan_upscale.c)

A player's window's view drawn smaller, jittered from BEGIN, its colour
kept at OPAQUE, upscaled at END into the window's targets of the screen's
scale: the targets' textures, of one layer and one sample (a view that is
not is left as it is drawn), and the G-buffer's second target where its
pass was drawn for the view this frame (its motion). */

static struct xgpu_vulkan_image *upscale_image(uint32_t number, int depth)
{
	struct stream_target *target = number ? target_get(number) : NULL;

	if (!target || target->depth != depth || target->layers > 1 || target->multisampled)
		return NULL;
	return target->image;
}

static void stream_upscale(void *context, const struct xgpu_stream_upscale *record)
{
	struct stream_target *view, *output, *output_depth;
	int drawn;

	(void)context;
	if (stream.preparing)
		return;
	switch (record->phase)
	{
	case XGPU_UPSCALE_BEGIN:
		xgpu_vulkan_upscale_begin(record, upscale_image(record->view, 0));
		break;
	case XGPU_UPSCALE_OPAQUE:
		xgpu_vulkan_upscale_opaque(record, upscale_image(record->view, 0));
		targets_bind();
		break;
	case XGPU_UPSCALE_END:
		view = target_get(record->view);
		drawn = view && gbuffer.drawn && gbuffer.color == record->view && gbuffer.width == view->width &&
			gbuffer.height == view->height;
		xgpu_vulkan_upscale_end(record, upscale_image(record->view, 0), upscale_image(record->view_depth, 1),
			upscale_image(record->output, 0), upscale_image(record->output_depth, 1), drawn ? gbuffer.extras : NULL,
			drawn ? gbuffer.words : NULL, drawn && deferred.color == record->view ? deferred.base : NULL);
		output = target_get(record->output);
		output_depth = target_get(record->output_depth);
		if (output)
			output->written++;
		if (output_depth)
			output_depth->written++;
		targets_bind();
		break;
	}
}

/* ---------- display.ambient_occlusion "world" (docs/world-ao.md)

The structure's distance field's slices (the decoder has checked their
bounds and size) and each window's block, kept by xgpu_vulkan_world_ao.c
for the occlusion set the draws that light by it bind. */

static void stream_world_ao_cascades(void *context, const struct xgpu_stream_world_ao_cascades *record)
{
	(void)context;
	xgpu_vulkan_world_ao_cascades(record->x, record->y, record->z, record->width, record->height, record->depth,
		record->width && record->size ? host_pointer(record->data) : NULL);
}

static void stream_world_ao_field(void *context, const struct xgpu_stream_world_ao_field *record)
{
	(void)context;
	xgpu_vulkan_world_ao_field(record->part, record->width, record->height, record->depth, record->z_first,
		record->z_count, record->width && record->size ? host_pointer(record->data) : NULL);
}

/* display.prism_rt: the structure's triangles and each frame's settings
(xgpu_vulkan_rt.c) */
static double stream_clock(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec * 1.0e-9;
}

static void stream_rt_static(void *context, const struct xgpu_stream_rt_static *record, const void *data)
{
	double started = stream_clock();

	(void)context;
	xgpu_vulkan_rt_static(record, data);
	/* (a diagnostic: a slow record logged, HALO_RASTER_EXPOSURE_LOG's runs) */
	if (stream_clock() - started > 0.25 && getenv("HALO_RASTER_EXPOSURE_LOG"))
		host_logf(HOST_LOG_INFO, "prism rt: RT_STATIC part %u took %.2f s", (unsigned)record->phase,
			stream_clock() - started);
}

/* PRISM v4's SCENE_STATIC: the level's geometry, kept for every consumer
(xgpu_vulkan_scene.c) */
static void stream_scene_static(void *context, const struct xgpu_stream_scene_static *record, const void *data)
{
	double started = stream_clock();

	(void)context;
	xgpu_vulkan_scene_static(record, data);
	if (stream_clock() - started > 0.25 && getenv("HALO_RASTER_EXPOSURE_LOG"))
		host_logf(HOST_LOG_INFO, "prism scene: SCENE_STATIC took %.2f s", stream_clock() - started);
}

/* PRISM v4's SCENE_LIGHTS: the frame's light table, kept (xgpu_vulkan_scene.c) */
static void stream_scene_lights(void *context, const struct xgpu_stream_scene_lights *record)
{
	(void)context;
	xgpu_vulkan_scene_lights(record);
}

static void stream_rt_frame(void *context, const struct xgpu_stream_rt_frame *record)
{
	(void)context;
	xgpu_vulkan_rt_frame(record);
}

static void stream_world_ao_window(void *context, const struct xgpu_stream_world_ao_window *record)
{
	(void)context;
	xgpu_vulkan_world_ao_window(record->active ? &record->block : NULL);
}

static void stream_world_ao_mesh(void *context, const struct xgpu_stream_world_ao_mesh *record)
{
	(void)context;
	xgpu_vulkan_world_rt_mesh(record->id, record->count, record->size ? host_pointer(record->data) : NULL);
}

static void stream_world_ao_instances(void *context, const struct xgpu_stream_world_ao_instances *record)
{
	(void)context;
	xgpu_vulkan_world_rt_instances(record->size ? host_pointer(record->data) : NULL, record->count);
}

/* ---------- display.ambient_occlusion "world" found once a pixel

xgpu_stream.h's WORLD_AO_PREPASS: the window's opaque surfaces drawn first
as their twins (prepass_draw) into the pre-pass's inputs and depth, the
others skipped, the clears and the game's targets with them; then the
occlusion found from them at each 2x2 block's nearest pixel (or each
pixel's: the pass's camera[3].w), one draw of xgpu_spirv_world_ao_pass's
shaders, which the surfaces then read and upsample (the occlusion set's
pixels: xgpu_vulkan_world_ao_set_pixels) until the window is done. The
pass's pipeline is made as a map's are (prepass_prepare);
a twin's on the compilers, never waited for, its shaders a few a frame as
first drawn: until they are, its pixels have no inputs (an occlusion of
1). */

_Static_assert(XGPU_STREAM_FORMAT_WORLD_AO_INPUTS == XGPU_FORMAT_WORLD_AO_INPUTS &&
	XGPU_STREAM_WORLD_AO_SAMPLED == (XGPU_AMBIENT_OCCLUSION_WORLD | XGPU_AMBIENT_OCCLUSION_WORLD_SAMPLED) &&
	XGPU_STREAM_WORLD_AO_INPUTS == (XGPU_AMBIENT_OCCLUSION_WORLD | XGPU_AMBIENT_OCCLUSION_WORLD_INPUTS),
	"the pre-pass's twins (xgpu_stream.h)");

/* the passes' shaders and pipelines' descriptions; 0 if they cannot be made */
static int prepass_shaders(void)
{
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	int index;

	if (prepass.failed)
		return 0;
	if (prepass.shaders[0] && prepass.shaders[1])
		return 1;
	memset(&options, 0, sizeof(options));
	options.subgroups = stream.capabilities.subgroups;
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	for (index = 0; index < 2; index++)
	{
		if (prepass.shaders[index])
			continue;
		if (!xgpu_spirv_world_ao_pass(index, &options, &module))
			break;
		shader_dump(index == XGPU_SPIRV_WORLD_AO_VERTEX ? "world_ao_vertex" : "world_ao_occlusion", &module);
		prepass.shaders[index] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
		if (!prepass.shaders[index])
			break;
	}
	if (!prepass.sampler)
	{
		struct xgpu_vulkan_sampler_description sampler;

		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		prepass.sampler = xgpu_vulkan_sampler(&sampler);
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
		prepass.linear = xgpu_vulkan_sampler(&sampler);
	}
	if (index < 2 || !prepass.sampler || !prepass.linear)
	{
		host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"world\"'s pass cannot be made: its surfaces read 1");
		prepass.failed = 1;
		return 0;
	}
	memset(&prepass.pass, 0, sizeof(prepass.pass));
	prepass.pass.vertex_shader = prepass.shaders[XGPU_SPIRV_WORLD_AO_VERTEX];
	prepass.pass.pixel_shader = prepass.shaders[XGPU_SPIRV_WORLD_AO_OCCLUSION];
	prepass.pass.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	prepass.pass.color_mask = 15;
	prepass.pass.color_format = XGPU_VULKAN_FORMAT_RGBA32F;
	prepass.pass.samples = 1;
	/* (and with ray queries, where the device has them) */
	if (stream.capabilities.ray_queries && !prepass.rays_shader)
	{
		options.ray_queries = TRUE;
		if (xgpu_spirv_world_ao_pass(XGPU_SPIRV_WORLD_AO_OCCLUSION, &options, &module))
		{
			shader_dump("world_ao_rays", &module);
			prepass.rays_shader = xgpu_vulkan_shader(module.words, module.count);
			free(module.words);
		}
		if (!prepass.rays_shader)
			host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"ray_traced\"'s pass cannot be made: drawn as "
				"\"world\"");
		stream.capabilities.ray_queries = prepass.rays_shader != VK_NULL_HANDLE;
	}
	prepass.rays = prepass.pass;
	prepass.rays.pixel_shader = prepass.rays_shader;
	return 1;
}

static void prepass_prepare(void)
{
	if (!prepass_shaders())
		return;
	(void)xgpu_vulkan_pipeline_prepare(&prepass.pass);
	if (prepass.rays_shader)
		(void)xgpu_vulkan_pipeline_prepare(&prepass.rays);
}

static struct xgpu_vulkan_image *prepass_image_of(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, uint8_t usage)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | usage;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static struct xgpu_vulkan_image *prepass_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	return prepass_image_of(image, format, width, height, 0);
}

/* the twins' definitions and entries, made once (0: none can be) */
static int prepass_tables(void)
{
	if (prepass.definitions)
		return 1;
	prepass.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*prepass.definitions));
	prepass.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*prepass.entries));
	if (prepass.definitions && prepass.entries)
		return 1;
	free(prepass.definitions);
	free(prepass.entries);
	prepass.definitions = NULL;
	prepass.entries = NULL;
	return 0;
}

/* display.prism_rt (xgpu_vulkan_rt.c): a twin of an object's draw (the
world's light, a model's) captured as it is drawn: its vertices as the CPU
has them (the stock layout's position, float x y z at the first
attribute's place; its nodes and weight at 28 and 30 past it where the
layout has them) and the constants it is drawn with; an alpha-tested one
passed over. port: display.lighting "pathtraced" (PRISM v4 M3): the
G-buffer pass's object draws too (object: its world-light test not made, in
window, the G-buffer passes' count, not the pre-passes') */
/* port: the draw prepass_rt_capture captures is the player's own body,
traced as a shadow caster alone (gbuffer_draw) */
static int capture_self;

static void prepass_rt_capture(const struct draw_input *input, const struct xgpu_stream_pipeline_define *twin,
	int object, uint32_t window)
{
	uint8_t occlusion = twin->pixel_program.ambient_occlusion;
	int light = XGPU_AMBIENT_OCCLUSION_LIGHT_OF(occlusion);
	const struct xgpu_vulkan_attribute *position = &input->attributes[0];
	struct vertex_source *source;
	struct xgpu_vulkan_rt_draw draw;
	uint32_t index, alpha = twin->pixel_program.alpha_test;
	int alpha_tested;
	float coverage;

	/* (the occluders too: an object lighting itself, the Elites' armour,
	casts its shadow as any other; the first-person weapon among them is
	left out by its place, xgpu_vulkan_rt_window_end) */
	if (!xgpu_vulkan_rt_active() || (!object && occlusion != XGPU_STREAM_WORLD_AO_OCCLUDER &&
		(!(occlusion & XGPU_AMBIENT_OCCLUSION_WORLD) ||
		(light != XGPU_AMBIENT_OCCLUSION_LIGHT_MODEL && light != XGPU_AMBIENT_OCCLUSION_LIGHT_VERTEX))))
		return;
	/* (an alpha test that keeps every texel but the fully clear ones: CE's
models' greater than 0, whose base maps' alpha is a mask of another kind
then, drawn opaque) */
	alpha_tested = alpha && alpha != 0x207u && !((alpha == 0x204u || alpha == 0x206u) &&
		stream.uniforms.alpha_reference < 1.5f);
	/* (CE's models are all alpha tested at 127, their base maps' alpha the
	holes: those whose base map has holes (foliage) traced by the share of
	their texels drawn, display.prism_rt_alpha; the rest opaque) */
	if (alpha_tested && xgpu_vulkan_textures_cutout(&stream.stages[0].stage) == 0)
		alpha_tested = 0;
	coverage = alpha_tested ? xgpu_vulkan_textures_coverage(&stream.stages[0].stage) : 1.0f;
	if (alpha_tested && xgpu_vulkan_rt_alpha_traced() && coverage < 1.0f)
		alpha_tested = 0;

	if (alpha_tested || position->format != VK_FORMAT_R32G32B32_SFLOAT ||
		position->binding >= 16 || !(input->present & (1u << position->binding)) ||
		input->strides[position->binding] < 12 ||
		(input->primitive != _primitive_triangles && input->primitive != _primitive_triangle_strip &&
		input->primitive != _primitive_triangle_fan))
	{
		static int told;

		if (told < 12 && getenv("HALO_PRISM_RT_DEBUG"))
		{
			int a;

			told++;
			host_logf(HOST_LOG_INFO, "prism rt: passed over: alpha %u reference %.1f primitive %u",
				twin->pixel_program.alpha_test, (double)stream.uniforms.alpha_reference, input->primitive);
			for (a = 0; a < 16; a++)
				if (input->attributes[a].format)
					host_logf(HOST_LOG_INFO, "  attribute %d: format %d binding %u offset %u stride %u", a,
						(int)input->attributes[a].format, input->attributes[a].binding, input->attributes[a].offset,
						input->strides[input->attributes[a].binding]);
		}
		xgpu_vulkan_rt_skipped();
		return;
	}
	memset(&draw, 0, sizeof(draw));
	draw.occluder = !object && occlusion == XGPU_STREAM_WORLD_AO_OCCLUDER;
	draw.self = capture_self;
	draw.serial = xgpu_vulkan_serial();
	/* (its base map's mean colour: the traced hits' albedo; a cutout's
	share of texels drawn) */
	draw.has_albedo = xgpu_vulkan_textures_mean(&stream.stages[0].stage, draw.albedo, xgpu_vulkan_rt_albedo_stored());
	draw.coverage = coverage;
	draw.owner = (int)floorf(stream.uniforms.world_ao[0] + 0.5f);
	draw.texcoord_offset = -1;
	/* (a part a replacement mesh draws, display.prism_models: its pieces as
	the mesh store skinned them, in the world; a part its carrier stands
	for, nothing; port: with the resolver, display.prism_rt_objects
	"low_lod" too, at each mesh's most coarse level it may trace, never the
	game's model under the remodel drawn) */
	if (!xgpu_vulkan_rt_stock_models() || xgpu_vulkan_meshes_resolved())
	{
		struct xgpu_vulkan_meshes_rt_piece pieces[XGPU_VULKAN_MESHES_RT_PIECES];
		int count = xgpu_vulkan_meshes_rt_pieces(window, pieces, XGPU_VULKAN_MESHES_RT_PIECES), piece;
		uint32_t triangles = 0;
		float origin[3];

		/* (port: past display.prism_rt_objects "auto"'s reach or share, the
		game's own model traced in the replacement's place, as "low_lod") */
		for (piece = 0; piece < count; piece++)
			triangles += pieces[piece].index_count / 3u;
		origin[0] = stream.constants[60][3];
		origin[1] = stream.constants[61][3];
		origin[2] = stream.constants[62][3];
		/* (port: the resolver's traced level, xgpu_geometry.h: shared out
		within the share before the frame's draws, never stock, never left
		out; the rules below are the choices before it, legacy) */
		if (!xgpu_vulkan_meshes_resolved() && count > 0 &&
			!xgpu_vulkan_rt_replacement_traced(pieces[0].origin, triangles))
		{
			/* (port: the mesh's least detailed level in the drawn one's place:
			the mesh store draws no stock part in a carrier's place, so the
			game's model was a carrier's stub there, nothing: the remodelled
			boulders past the share cast no shadow and took no sky from the
			sand at their feet, once the traced scene no longer held their
			stock rock) */
			count = xgpu_vulkan_meshes_rt_pieces_coarse(pieces, XGPU_VULKAN_MESHES_RT_PIECES);
			for (piece = 0, triangles = 0; piece < count; piece++)
				triangles += pieces[piece].index_count / 3u;
			if (count > 0 && !xgpu_vulkan_rt_replacement_traced(pieces[0].origin, triangles))
				count = -1;
		}
		else if (!xgpu_vulkan_meshes_resolved() && count == 0 && !xgpu_vulkan_rt_replacement_traced(origin, 0))
			count = -1;
		/* (what the traced scene took of the object, for the resolver's
		statistics: the resolved notes theirs in xgpu_vulkan_meshes_rt_pieces) */
		if (!xgpu_vulkan_meshes_resolved() && count > 0)
			xgpu_vulkan_meshes_note_traced(XGPU_GEOMETRY_REMODEL, (uint32_t)(pieces[0].identity[1] >> 32));
		else if (count < 0 && xgpu_vulkan_meshes_part_remodelled())
			xgpu_vulkan_meshes_note_traced(XGPU_GEOMETRY_STOCK, 0);
		if (count == 0)
			return;
		for (piece = 0; piece < count; piece++)
		{
			draw.vertex_buffer = pieces[piece].vertices;
			draw.vertex_offset = pieces[piece].vertex_offset;
			draw.vertex_count = pieces[piece].vertex_count;
			draw.stride = 32;
			draw.position_offset = 0;
			draw.nodes_offset = draw.weight_offset = -1;
			draw.index_buffer = pieces[piece].indices;
			draw.index_size = 4;
			draw.index_first = pieces[piece].index_first;
			draw.count = pieces[piece].index_count;
			draw.index_add = pieces[piece].index_add;
			draw.primitive = XGPU_VULKAN_RT_LIST;
			draw.constants_buffer = VK_NULL_HANDLE;
			draw.constants = NULL;
			draw.identity[0] = pieces[piece].identity[0];
			draw.identity[1] = pieces[piece].identity[1];
			draw.identity[2] = 0x6d657368ull;
			draw.identity[3] = 0;
			draw.pose = pieces[piece].pose;
			memcpy(draw.origin, pieces[piece].origin, sizeof(draw.origin));
			xgpu_vulkan_rt_capture(&draw);
		}
		if (count > 0)
			return;
	}
	/* (the constants the draw was drawn with, in the ring) */
	if (stream.constants_uploaded != draw.serial || !stream.constants_range.buffer)
		return;
	source = &input->sources[position->binding];
	{
		struct xgpu_vulkan_range range;

		if (!source_range(source, &range))
			return;
		draw.vertex_buffer = range.buffer;
		draw.vertex_offset = range.offset;
		if (source->segment)
		{
			if (source->offset >= MIRROR_SEGMENT_SIZE)
				return;
			draw.vertex_count = (MIRROR_SEGMENT_SIZE - source->offset) / input->strides[position->binding];
			draw.identity[0] = (uint64_t)(uintptr_t)source->segment ^ ((uint64_t)source->offset << 32);
			(void)segment_number(source->segment, &draw.generation[0]);
		}
		else
		{
			draw.vertex_count = source->bytes / input->strides[position->binding];
			/* (by what they are: the stream copies them each frame, to
			another place) */
			draw.identity[0] = sample_hash(source->data, source->bytes) ^ ((uint64_t)source->bytes << 32);
		}
	}
	draw.stride = input->strides[position->binding];
	draw.position_offset = position->offset;
	draw.nodes_offset = draw.weight_offset = -1;
	for (index = 1; index < 16; index++)
	{
		const struct xgpu_vulkan_attribute *attribute = &input->attributes[index];

		if (attribute->format == VK_FORMAT_UNDEFINED || attribute->binding != position->binding)
			continue;
		if (attribute->offset == position->offset + 28u && attribute->offset + 2u <= draw.stride)
			draw.nodes_offset = attribute->offset;
		else if (attribute->offset == position->offset + 30u && attribute->offset + 2u <= draw.stride)
			draw.weight_offset = attribute->offset;
		/* (a cutout's base map coordinates, the stock layout's: two signed
		16-bit fractions 24 past the position, or two floats) */
		else if (coverage < 1.0f && attribute->offset == position->offset + 24u && !(attribute->offset & 3u) &&
			(attribute->format == VK_FORMAT_R16G16_SNORM || (attribute->format == VK_FORMAT_R32G32_SFLOAT &&
			attribute->offset + 8u <= draw.stride)))
		{
			draw.texcoord_offset = attribute->offset;
			draw.texcoord_format = attribute->format == VK_FORMAT_R16G16_SNORM ? XGPU_VULKAN_RT_TEXCOORD_SNORM16 :
				XGPU_VULKAN_RT_TEXCOORD_FLOAT;
		}
	}
	/* (a cutout's alpha test traced: its base map's mask, and the base map's
	coordinates as CE's model vertex programs make them, c[13] and c[14]
	(the model's base map scale, a shader's map scale and its texture
	animation: rasterizer_xbox_models.c) */
	if (draw.texcoord_offset >= 0)
	{
		draw.mask = xgpu_vulkan_textures_cutout_mask(&stream.stages[0].stage, &draw.mask_words, &draw.mask_serial);
		draw.uv_transform[0] = stream.constants[13][0];
		draw.uv_transform[1] = stream.constants[13][1];
		draw.uv_transform[2] = stream.constants[13][3];
		draw.uv_transform[3] = stream.constants[14][0];
		draw.uv_transform[4] = stream.constants[14][1];
		draw.uv_transform[5] = stream.constants[14][3];
		if (!draw.mask)
			draw.texcoord_offset = -1;
		else if (getenv("HALO_PRISM_RT_DEBUG"))
		{
			static int told;

			if (told < 8)
			{
				told++;
				host_logf(HOST_LOG_INFO, "prism rt: a cutout's alpha test: mask %ux%u (%u words), coordinates at %d "
					"(format %d), u' = %.3f u + %.3f v + %.3f, v' = %.3f u + %.3f v + %.3f", draw.mask[0] & 0xffffu,
					draw.mask[0] >> 16, draw.mask_words, draw.texcoord_offset, draw.texcoord_format,
					(double)draw.uv_transform[0], (double)draw.uv_transform[1], (double)draw.uv_transform[2],
					(double)draw.uv_transform[3], (double)draw.uv_transform[4], (double)draw.uv_transform[5]);
			}
		}
	}
	if (input->index_segment)
	{
		draw.index_buffer = input->index_range.buffer;
		draw.index_size = 2;
		draw.index_first = input->index_segment_offset / 2;
		draw.identity[1] = (uint64_t)(uintptr_t)input->index_segment ^ ((uint64_t)input->index_segment_offset << 32);
		(void)segment_number(input->index_segment, &draw.generation[1]);
	}
	else if (input->cpu_indices)
	{
		/* (the indices the CPU has: copied into the ring where the draw is
		skinned, xgpu_vulkan_rt.c) */
		draw.cpu_indices = input->cpu_indices;
		draw.index_size = 2;
		draw.identity[1] = sample_hash(input->cpu_indices, input->count * 2) ^ ((uint64_t)input->count << 32);
	}
	else if (input->indices)
		return;
	draw.count = input->count;
	draw.index_add = input->vertex_offset;
	draw.primitive = input->primitive == _primitive_triangle_strip ? XGPU_VULKAN_RT_STRIP :
		input->primitive == _primitive_triangle_fan ? XGPU_VULKAN_RT_FAN : XGPU_VULKAN_RT_LIST;
	draw.constants_buffer = stream.constants_range.buffer;
	draw.constants_offset = stream.constants_range.offset;
	draw.constants = (const float (*)[4])stream.constants;
	draw.origin[0] = stream.constants[60][3];
	draw.origin[1] = stream.constants[61][3];
	draw.origin[2] = stream.constants[62][3];
	xgpu_vulkan_rt_capture(&draw);
}

/* a draw of the pre-pass: its pipeline's twin's (xgpu_stream_world_ao_twin:
where it has the world's light read from its pixels, or is an occluder; its
shaders made now, a few a frame); else none */
static void prepass_draw(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id;
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_stream_pipeline_define twin;
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct stream_pipeline *entry;
	struct variant variant;

	if (!id || id >= XGPU_STREAM_PIPELINES || !definition || !prepass_tables())
		return;
	twin = *definition;
	if (!xgpu_stream_world_ao_twin(&twin))
		return;
	entry = &prepass.entries[id];
	if (memcmp(&twin, &prepass.definitions[id], sizeof(twin)))
	{
		prepass.definitions[id] = twin;
		memset(entry, 0, sizeof(*entry));
	}
	variant_current(&twin.key, &variant);
	variant.integer_attributes = twin.key.immediate ? 0 : input->integers;
	if (entry->state != XGPU_STREAM_PIPELINE_MADE || memcmp(&entry->variant, &variant, sizeof(variant)))
	{
		if (entry->state == XGPU_STREAM_PIPELINE_FAILED ||
			(!stream.preparing && prepass.twins_made >= WORLD_AO_TWINS_A_FRAME))
			return;
		/* (not made as the map was prepared: a miss, as a pipeline's; none
		limited while it is) */
		if (!stream.preparing)
		{
			if (stream.prepared)
				shaders_missed("a twin's", &twin);
			prepass.twins_made++;
		}
		if (entry->state == XGPU_STREAM_PIPELINE_MADE)
			entry->state = XGPU_STREAM_PIPELINE_UNKNOWN;
		if (!pipeline_shaders(entry, &prepass.definitions[id], &variant))
			return;
	}
	stream.definition = &prepass.definitions[id];
	/* (an occluder's: strictly nearer) */
	stream.pipeline.depth_function = twin.key.depth_function;
	prepass.drawing = entry;
	(void)draw_pipeline(input, 1);
	prepass.drawing = NULL;
	/* (display.prism_rt: an object's, captured as drawn) */
	if (!stream.preparing)
		prepass_rt_capture(input, &twin, 0, prepass.window);
	stream.definition = definition;
	stream.pipeline = pipeline;
	stream.pipeline_id = id;
}

/* a draw of display.lighting "ce_deferred"'s G-buffer pass: its pipeline's
G-buffer twin's (xgpu_stream_gbuffer_twin: an opaque draw; its shaders made
now, every one the frame needs: the G-buffer is whole from its first frame),
an object's or the level's by the instance GBUFFER_DRAW gave; else none */
static void gbuffer_draw(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id, key[3];
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_stream_pipeline_define twin;
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct stream_pipeline *entry;

	if (!gbuffer.ready || !id || id >= XGPU_STREAM_PIPELINES || !definition || stream.preparing)
		return;
	/* (port: the player's own body in first person, XGPU_GBUFFER_FLAG_TRACE_
	ONLY: captured for the objects' structure as a shadow caster alone,
	never drawn; its vertex constants (its pose) put in the ring whole, as
	no pipeline of its put them there. With XGPU_GBUFFER_FLAG_OFF_SCREEN a
	moving object off the screen alike, traced as the window's objects are,
	but the static scenery the bake holds) */
	if (gbuffer.flags & XGPU_GBUFFER_FLAG_TRACE_ONLY)
	{
		int off_screen = (gbuffer.flags & XGPU_GBUFFER_FLAG_OFF_SCREEN) != 0;

		if (gbuffer.instance && gbuffer.instance != XGPU_GBUFFER_INSTANCE_FIRST_PERSON && gbuffer.objects &&
			!(off_screen && ((gbuffer.flags & XGPU_GBUFFER_FLAG_STATIC_SCENERY) ||
			(gbuffer.instances && gbuffer.instance <= GBUFFER_INSTANCES &&
			gbuffer.instances[gbuffer.instance].pass == gbuffer.pass_number &&
			(gbuffer.instances[gbuffer.instance].flags & XGPU_SCENE_INSTANCE_IN_TLAS)))) &&
			constants_whole(xgpu_vulkan_serial()))
		{
			capture_self = !off_screen;
			prepass_rt_capture(input, definition, 1, gbuffer.pass_number | 0x80000000u);
			capture_self = 0;
		}
		return;
	}
	if (!gbuffer.definitions)
	{
		gbuffer.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*gbuffer.definitions));
		gbuffer.entries = calloc(XGPU_STREAM_PIPELINES * 4, sizeof(*gbuffer.entries));
		if (!gbuffer.definitions || !gbuffer.entries)
		{
			free(gbuffer.definitions);
			free(gbuffer.entries);
			gbuffer.definitions = NULL;
			gbuffer.entries = NULL;
			return;
		}
	}
	twin = *definition;
	if (!xgpu_stream_gbuffer_twin(&twin))
		return;
	gbuffer.kind = gbuffer.instance ? XGPU_SPIRV_GBUFFER_OBJECT : XGPU_SPIRV_GBUFFER_LEVEL;
	/* (drawn by its material's maps where it has them: its family's
	uber-shader, its images looked up) */
	{
		const struct gbuffer_material *pack = gbuffer_pack_material();

		gbuffer.pack = pack != NULL;
		if (pack)
			gbuffer_pack_resolve(pack);
	}
	/* (each pipeline's four twins, an object's and the level's, CE's and a
	pack's, entries of their own: none makes another's shaders again) */
	entry = &gbuffer.entries[id * 4 + (gbuffer.kind == XGPU_SPIRV_GBUFFER_LEVEL) + 2 * gbuffer.pack];
	if (memcmp(&twin, &gbuffer.definitions[id], sizeof(twin)))
	{
		gbuffer.definitions[id] = twin;
		memset(&gbuffer.entries[id * 4], 0, 4 * sizeof(*gbuffer.entries));
	}
	/* (a pack's twin whose shaders failed: drawn by CE's twin, at the
	automatic tier, not missing from the G-buffer) */
	if (entry->state == XGPU_STREAM_PIPELINE_FAILED && gbuffer.pack)
	{
		gbuffer.pack = 0;
		entry = &gbuffer.entries[id * 4 + (gbuffer.kind == XGPU_SPIRV_GBUFFER_LEVEL)];
	}
	if (entry->state == XGPU_STREAM_PIPELINE_FAILED)
		return;
	stream.definition = &gbuffer.definitions[id];
	/* (the uniforms made again where the material, its tier or the
	instance changed, or the motion's move or cameras) */
	gbuffer_key(key, NULL);
	if (memcmp(key, gbuffer.uniform_key, sizeof(key)))
	{
		memcpy(gbuffer.uniform_key, key, sizeof(key));
		stream.uniforms_dirty = 1;
	}
	{
		float motion[XGPU_SPIRV_GBUFFER_UNIFORMS - 2][4];
		int history = gbuffer_motion(motion);

		if (memcmp(motion, gbuffer.motion, sizeof(motion)) || history != gbuffer.motion_history)
		{
			memcpy(gbuffer.motion, motion, sizeof(motion));
			gbuffer.motion_history = history;
			stream.uniforms_dirty = 1;
		}
	}
	gbuffer.drawing = entry;
	gbuffer.twins++;
	(void)draw_pipeline(input, 0);
	gbuffer.drawing = NULL;
	gbuffer.drawn = 1;
	/* (port: display.lighting "pathtraced", or "raster"'s traced object
	shadows: an object's draw captured for the objects' structure, as drawn:
	every one but the first-person view's, which would stand in front of the
	eye in the world's rays (and never cast CE's shadow), and the static
	scenery the bake holds, its light and shadows baked (Path Traced's
	SCENE_INSTANCE flag, Raster's GBUFFER_DRAW flag)) */
	if (gbuffer.instance && !(gbuffer.flags & (XGPU_GBUFFER_FLAG_FIRST_PERSON | XGPU_GBUFFER_FLAG_STATIC_SCENERY)) &&
		gbuffer.instance != XGPU_GBUFFER_INSTANCE_FIRST_PERSON && gbuffer.objects &&
		!(gbuffer.instances && gbuffer.instance <= GBUFFER_INSTANCES &&
		gbuffer.instances[gbuffer.instance].pass == gbuffer.pass_number &&
		(gbuffer.instances[gbuffer.instance].flags & XGPU_SCENE_INSTANCE_IN_TLAS)))
	{
		stream.definition = definition;
		prepass_rt_capture(input, definition, 1, gbuffer.pass_number | 0x80000000u);
	}
	gbuffer.albedo_drawn |= gbuffer.pack;
	gbuffer.pack = 0;
	stream.definition = definition;
	stream.pipeline = pipeline;
	stream.pipeline_id = id;
}

/* the pass's triangle over a rectangle of the occlusion's image, reading
the inputs and the occlusion's set */
static void prepass_pass_draw(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *uniforms, const struct xgpu_vulkan_pipeline_description *pass)
{
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	void *bytes;
	int stage;

	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline_ready(pass);
	if (!draw.pipeline)
		return;
	for (stage = 0; stage < 4; stage++)
	{
		draw.textures[stage].image = stage == XGPU_SPIRV_WORLD_AO_PASS_INPUTS ? prepass.inputs : NULL;
		draw.textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[stage].sampler = prepass.sampler;
	}
	/* (the history, read where it is this window's; the distance-field
	scene's cascades, linear) */
	if (uniforms->history[0] != 0.0f)
		draw.textures[XGPU_SPIRV_WORLD_AO_PASS_HISTORY].image = prepass.history;
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].image = xgpu_vulkan_world_ao_cascades_image();
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].kind = XGPU_VULKAN_IMAGE_3D;
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].sampler = prepass.linear;
	/* (the draw set's uniforms' range, which the constants' share) */
	bytes = xgpu_vulkan_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	/* (HALO_VULKAN_DRAW_TIMES: the pass's own kind, "aofe") */
	draw.kind[0] = 0xfe;
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
}

static void stream_world_ao_prepass(void *context, const struct xgpu_stream_world_ao_prepass *record)
{
	struct stream_target *target = target_get(record->target);

	(void)context;
	/* (a map prepared: whether its draws are the pre-pass's in play, their
	twins made with them, prepass_twin_prepare) */
	if (stream.preparing)
	{
		prepass.twins = record->phase == XGPU_WORLD_AO_PREPASS_TWINS;
		return;
	}
	if (record->phase == XGPU_WORLD_AO_PREPASS_TWINS)
		return;
	if (record->phase == XGPU_WORLD_AO_PREPASS_BEGIN)
	{
		static const float zero[4];
		int32_t whole[1][4];

		/* (what the surfaces read: 1, until the pass finds it) */
		xgpu_vulkan_world_ao_set_pixels(NULL);
		if (!target || !prepass_shaders() || !prepass_tables())
			return;
		/* (debug.pass_times: the pre-pass's draws and its pass, to the END) */
		xgpu_vulkan_pass_owner(PASS_OWNER_AO);
		prepass.inputs = prepass_image(prepass.inputs, XGPU_VULKAN_FORMAT_RGBA32_UINT, target->width, target->height);
		prepass.depth = prepass_image(prepass.depth, XGPU_VULKAN_FORMAT_D24S8, target->width, target->height);
		if (!prepass.inputs || !prepass.depth)
			return;
		prepass.width = target->width;
		prepass.height = target->height;
		prepass.active = 1;
		prepass.window++;
		xgpu_vulkan_rt_window_begin();
		xgpu_vulkan_set_target_views(prepass.inputs, prepass.depth, 0, 1);
		whole[0][0] = whole[0][1] = 0;
		whole[0][2] = (int32_t)target->width;
		whole[0][3] = (int32_t)target->height;
		xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
			XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL, zero, 1.0f, 0);
		return;
	}
	if (record->phase == XGPU_WORLD_AO_PREPASS_END && prepass.active)
	{
		const int32_t *corners = record->pass.corners;
		/* (found at a quarter of the pixels: each 2x2 block's) */
		int32_t scale = record->pass.camera[3][3] >= 2.0f ? 2 : 1;
		int32_t rectangle[4];
		int axis;

		prepass.active = 0;
		for (axis = 0; axis < 2; axis++)
		{
			int32_t size = (int32_t)(axis ? prepass.height : prepass.width);
			int32_t low = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
			int32_t high = corners[axis + 2] < low ? low : corners[axis + 2] > size ? size : corners[axis + 2];

			rectangle[axis] = low / scale;
			rectangle[axis + 2] = (high + scale - 1) / scale;
		}
		struct xgpu_world_ao_pass uniforms = record->pass;
		uint32_t width = (prepass.width + (uint32_t)scale - 1) / (uint32_t)scale;
		uint32_t height = (prepass.height + (uint32_t)scale - 1) / (uint32_t)scale;

		/* (the last pass's occlusion kept as the history, this one's drawn
		into the other: two in turn) */
		{
			struct xgpu_vulkan_image *last = prepass.pixels;

			prepass.pixels = prepass.history;
			prepass.history = last;
		}
		/* (display.prism_rt: the traced light read in the occlusion's place,
		world AO's pass not drawn; display.denoiser's plugin told first whether
		the view has its G-buffer, drawn before this pass: a plugin that
		denoises and upscales is given the light raw only with its guides,
		xgpu_vulkan_upscale.c) */
		{
			struct xgpu_vulkan_image *traced;

			xgpu_vulkan_upscale_gbuffer(gbuffer.drawn ? gbuffer.color : 0);
			traced = xgpu_vulkan_rt_window_end(prepass.inputs, prepass.width, prepass.height, &uniforms);
			if (traced)
			{
				xgpu_vulkan_world_ao_set_pixels(traced);
				targets_bind();
				return;
			}
		}
		prepass.pixels = prepass_image(prepass.pixels, XGPU_VULKAN_FORMAT_RGBA32F, width, height);
		if (!prepass.history || xgpu_vulkan_image_description(prepass.history)->width != width ||
			xgpu_vulkan_image_description(prepass.history)->height != height)
			uniforms.history[0] = 0.0f;
		/* ("ray_traced": its scene built first, then the pass with ray
		queries; without them, or before the scene or the pipeline is made,
		the distance-field scene's rays) */
		{
			const struct xgpu_vulkan_pipeline_description *pass = &prepass.pass;

			if (uniforms.history[3] == 2.0f)
			{
				if (prepass.rays_shader && xgpu_vulkan_pipeline_ready(&prepass.rays) && xgpu_vulkan_world_rt_build())
					pass = &prepass.rays;
				else
					uniforms.history[3] = 1.0f;
				/* (said as it begins and stops) */
				if ((pass == &prepass.rays) != prepass.rays_drawn)
				{
					prepass.rays_drawn = pass == &prepass.rays;
					host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"ray_traced\": the pass's rays %s",
						prepass.rays_drawn ? "traced by ray queries" : "stepped through the distance-field scene");
				}
			}
			if (prepass.pixels && rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1] &&
				xgpu_vulkan_pipeline_ready(pass))
			{
				prepass_pass_draw(prepass.pixels, rectangle, &uniforms, pass);
				xgpu_vulkan_world_ao_set_pixels(prepass.pixels);
			}
		}
		xgpu_vulkan_pass_owner(NULL);
		targets_bind();
		return;
	}
	/* (_NONE: the surfaces read 1) */
	if (prepass.active)
	{
		prepass.active = 0;
		xgpu_vulkan_pass_owner(NULL);
		targets_bind();
	}
	xgpu_vulkan_world_ao_set_pixels(NULL);
}

/* ---------- display.prism_shadows "cascaded" (xgpu_stream.h's PRISM_SHADOWS)

The window's casters drawn from the sun before its surfaces: each opaque
draw of the pass as its shadow twin once a cascade, into its tile of the
moving casters' atlas (the objects) or the structure's, its clip position
taken to the cascade's (the camera's projection, the vertex constants'
first four rows, undone: a cascade's matrix times its inverse, the
uniforms' eye_correction[0]); then the block the surfaces read handed to
the core (xgpu_vulkan_prism_shadows) with the atlases. A twin's shaders are
made a few a frame as first drawn (never while a map is prepared): until
they are, it casts no shadow. */

/* the inverse of a 4x4 (rows), in doubles; 0 if it has none */
static int shadow_invert(const double a[4][4], double inverse[4][4])
{
	double m[4][8];
	int row, column, pivot, other;

	for (row = 0; row < 4; row++)
		for (column = 0; column < 8; column++)
			m[row][column] = column < 4 ? a[row][column] : (column - 4 == row ? 1.0 : 0.0);
	for (column = 0; column < 4; column++)
	{
		double best = 0.0, divide;

		pivot = -1;
		for (row = column; row < 4; row++)
		{
			double value = m[row][column] < 0.0 ? -m[row][column] : m[row][column];

			if (value > best)
			{
				best = value;
				pivot = row;
			}
		}
		if (pivot < 0 || best < 1.0e-30)
			return 0;
		if (pivot != column)
			for (other = 0; other < 8; other++)
			{
				double swap = m[column][other];

				m[column][other] = m[pivot][other];
				m[pivot][other] = swap;
			}
		divide = m[column][column];
		for (other = 0; other < 8; other++)
			m[column][other] /= divide;
		for (row = 0; row < 4; row++)
		{
			double factor = m[row][column];

			if (row == column || factor == 0.0)
				continue;
			for (other = 0; other < 8; other++)
				m[row][other] -= factor * m[column][other];
		}
	}
	for (row = 0; row < 4; row++)
		for (column = 0; column < 4; column++)
			inverse[row][column] = m[row][column + 4];
	return 1;
}

/* the camera's projection's inverse, as the constants have it now */
static int shadow_undo(void)
{
	double camera[4][4];
	int row, column;

	if (shadow.undo_valid && !memcmp(shadow.camera, stream.constants[0], sizeof(shadow.camera)))
		return 1;
	memcpy(shadow.camera, stream.constants[0], sizeof(shadow.camera));
	for (row = 0; row < 4; row++)
		for (column = 0; column < 4; column++)
			camera[row][column] = shadow.camera[row][column];
	shadow.undo_valid = shadow_invert((const double (*)[4])camera, shadow.undo);
	return shadow.undo_valid;
}

/* cascade's matrix times the undoing, column-major (eye_correction's) */
static void shadow_matrix(uint32_t cascade)
{
	int row, column, k;

	for (row = 0; row < 4; row++)
		for (column = 0; column < 4; column++)
		{
			double sum = 0.0;

			for (k = 0; k < 4; k++)
				sum += (double)shadow.block.cascades[cascade][row][k] * shadow.undo[k][column];
			shadow.matrix[column * 4 + row] = (float)sum;
		}
}

static int shadow_tables(void)
{
	if (shadow.definitions)
		return 1;
	shadow.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*shadow.definitions));
	shadow.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*shadow.entries));
	if (shadow.definitions && shadow.entries)
		return 1;
	free(shadow.definitions);
	free(shadow.entries);
	shadow.definitions = NULL;
	shadow.entries = NULL;
	return 0;
}

static struct xgpu_vulkan_image *shadow_atlas(struct xgpu_vulkan_image *image, uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_D24S8;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static void shadow_draw(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id, cascade;
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_stream_pipeline_define twin;
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct xgpu_vulkan_dynamic_state dynamic = stream.dynamic;
	struct stream_pipeline *entry;
	struct variant variant;

	if (!id || id >= XGPU_STREAM_PIPELINES || !definition || !shadow_tables() || stream.preparing)
		return;
	twin = *definition;
	if (!xgpu_stream_prism_shadow_twin(&twin) || !shadow_undo())
	{
		shadow.refused++;
		return;
	}
	entry = &shadow.entries[id];
	if (memcmp(&twin, &shadow.definitions[id], sizeof(twin)))
	{
		shadow.definitions[id] = twin;
		memset(entry, 0, sizeof(*entry));
	}
	variant_current(&twin.key, &variant);
	variant.integer_attributes = twin.key.immediate ? 0 : input->integers;
	variant.shadow = 1;
	if (entry->state != XGPU_STREAM_PIPELINE_MADE || memcmp(&entry->variant, &variant, sizeof(variant)))
	{
		if (entry->state == XGPU_STREAM_PIPELINE_FAILED || shadow.twins_made >= SHADOW_TWINS_A_FRAME)
		{
			shadow.twins_waiting++;
			return;
		}
		shadow.twins_made++;
		if (entry->state == XGPU_STREAM_PIPELINE_MADE)
			entry->state = XGPU_STREAM_PIPELINE_UNKNOWN;
		if (!pipeline_shaders(entry, &shadow.definitions[id], &variant))
			return;
	}
	stream.definition = &shadow.definitions[id];
	shadow.drawing = entry;
	for (cascade = 0; cascade < shadow.cascades; cascade++)
	{
		/* (its tile: the whole depth range, the tile's rectangle) */
		stream.dynamic.viewport[0] = stream.dynamic.scissor[0] = (int32_t)(cascade * shadow.resolution);
		stream.dynamic.viewport[1] = stream.dynamic.scissor[1] = 0;
		stream.dynamic.viewport[2] = stream.dynamic.scissor[2] = (int32_t)shadow.resolution;
		stream.dynamic.viewport[3] = stream.dynamic.scissor[3] = (int32_t)shadow.resolution;
		stream.dynamic.depth_range[0] = 0.0f;
		stream.dynamic.depth_range[1] = 1.0f;
		stream.dynamic.depth_bias[0] = stream.dynamic.depth_bias[1] = 0.0f;
		shadow_matrix(cascade);
		stream.uniforms_dirty = 1;
		if (draw_pipeline(input, 1))
			shadow.twins_drawn++;
		else
			shadow.twins_waiting++;
	}
	shadow.drawing = NULL;
	stream.definition = definition;
	stream.pipeline = pipeline;
	stream.dynamic = dynamic;
	stream.pipeline_id = id;
	stream.uniforms_dirty = 1;
}

static void stream_prism_shadows(void *context, const struct xgpu_stream_prism_shadows *record)
{
	(void)context;
	if (stream.preparing)
		return;
	if (record->phase == XGPU_PRISM_SHADOWS_BEGIN)
	{
		static const float zero[4];
		uint32_t width = record->resolution * record->cascades, index;
		int32_t whole[1][4];

		shadow.active = 0;
		if (shadow.failed || !xgpu_vulkan_prism_shadows_possible() || !shadow_tables())
			return;
		for (index = 0; index < 2; index++)
		{
			shadow.atlases[index] = shadow_atlas(shadow.atlases[index], width, record->resolution);
			if (!shadow.atlases[index])
			{
				host_logf(HOST_LOG_WARN, "vulkan: display.prism_shadows' atlases (%ux%u) cannot be made: none",
					width, record->resolution);
				shadow.failed = 1;
				return;
			}
		}
		shadow.resolution = record->resolution;
		shadow.cascades = record->cascades;
		shadow.block = record->block;
		shadow.structure = 0;
		shadow.active = 1;
		whole[0][0] = whole[0][1] = 0;
		whole[0][2] = (int32_t)width;
		whole[0][3] = (int32_t)record->resolution;
		for (index = 0; index < 2; index++)
		{
			xgpu_vulkan_set_target_views(NULL, shadow.atlases[index], 0, 1);
			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL, zero,
				1.0f, 0);
		}
		xgpu_vulkan_set_target_views(NULL, shadow.atlases[0], 0, 1);
		return;
	}
	if (record->phase == XGPU_PRISM_SHADOWS_STRUCTURE)
	{
		if (!shadow.active)
			return;
		shadow.structure = 1;
		xgpu_vulkan_set_target_views(NULL, shadow.atlases[1], 0, 1);
		return;
	}
	if (record->phase == XGPU_PRISM_SHADOWS_END)
	{
		if (!shadow.active)
			return;
		shadow.active = 0;
		shadow.structure = 0;
		xgpu_vulkan_prism_shadows(shadow.atlases[0], shadow.atlases[1], &record->block, sizeof(record->block));
		targets_bind();
		if (stream.statistics && ++shadow.passes % 600 == 0)
		{
			host_logf(HOST_LOG_INFO, "vulkan: display.prism_shadows: 600 passes: %u twins drawn, %u not made yet, %u "
				"refused; %u receivers' draws", shadow.twins_drawn, shadow.twins_waiting, shadow.refused,
				shadow.receivers);
			shadow.twins_drawn = shadow.twins_waiting = shadow.refused = shadow.receivers = 0;
		}
		return;
	}
	if (shadow.active)
	{
		shadow.active = 0;
		targets_bind();
	}
}

/* ---------- display.hdr (port/linux/src/xgpu_hdr.h)

The front end's state, for the tone map and the core's encoding and
swapchain; and the tone map of each window's 3D view, a draw in the pass
that drew it (its multisampled attachments where it is drawn into them)
before the anti-aliasing and the HUD. */

static void stream_picture_top(void *context, uint32_t top)
{
	(void)context;
	xgpu_vulkan_picture_top(top ? (int)(top - 1) : -1);
}

/* display.gamma: the core's present curves an SDR frame by it */
static void stream_gamma(void *context, uint32_t gamma)
{
	float value;

	(void)context;
	memcpy(&value, &gamma, sizeof(value));
	xgpu_vulkan_gamma(value);
}

/* display.render_scale: the core's present scales a smaller frame up
sharply */
static void stream_sharp_upscale(void *context, uint32_t sharp)
{
	(void)context;
	xgpu_vulkan_sharp_upscale(sharp != 0);
}

/* debug.timings: the passes timed (xgpu_vulkan_pass_times_follow) */
static void stream_pass_times(void *context, uint32_t frames)
{
	(void)context;
	xgpu_vulkan_pass_times_follow((int)frames);
}

/* display.hdr_gamut: the encoding's gamut */
static void stream_hdr_gamut(void *context, uint32_t value)
{
	(void)context;
	xgpu_vulkan_hdr_gamut((int)value);
}

/* display.hdr_peak_nits: the encoding's peak */
static void stream_hdr_peak_nits(void *context, uint32_t value)
{
	(void)context;
	xgpu_vulkan_hdr_peak_nits((int)value);
}

/* display.hdr_sdr_curve: the encoding's SDR curve */
static void stream_hdr_sdr_curve(void *context, uint32_t curve)
{
	(void)context;
	xgpu_vulkan_hdr_sdr_curve((int)curve);
}

static void stream_hdr(void *context, const struct xgpu_stream_hdr *record)
{
	(void)context;
	stream.hdr_active = record->active != 0 && stream.capabilities.color_read;
	xgpu_vulkan_hdr_state(stream.hdr_active, (int)record->mode, (int)record->paper_white_nits,
		(int)record->paper_white, (int)record->ui_nits);
	/* (the tone map's pipeline for the back buffer's pass, made as HDR is
	chosen, not in the middle of a frame) */
	if (stream.hdr_active)
		(void)xgpu_vulkan_post_prepare_hdr(XGPU_VULKAN_FORMAT_D24S8, 0, stream.preparing);
}

static void stream_tone_map(void *context, const struct xgpu_stream_tone_map *record)
{
	struct stream_target *target = target_get(record->target);
	struct stream_target *depth = stream.color == record->target ? target_get(stream.depth) : NULL;
	struct xgpu_vulkan_image *color_image, *depth_image;
	struct xgpu_hdr_frame frame;
	float hdr[4];

	(void)context;
	if (!target || target->depth || target->format != XGPU_VULKAN_FORMAT_RGBA16F || target->layers > 1)
		return;
	/* (the attachments the view was drawn into: multisampled where they
	are, and both of a number of samples) */
	color_image = stream.samples && target->multisampled ? target->multisampled : target->image;
	depth_image = depth ? (stream.samples && depth->multisampled ? depth->multisampled : depth->image) : NULL;
	if (depth_image && xgpu_vulkan_image_description(depth_image)->samples !=
		xgpu_vulkan_image_description(color_image)->samples)
		depth_image = NULL;
	if (stream.preparing)
	{
		(void)xgpu_vulkan_post_prepare_hdr(depth_image ? XGPU_VULKAN_FORMAT_D24S8 : XGPU_VULKAN_FORMAT_NONE,
			xgpu_vulkan_image_description(color_image)->samples, 1);
		return;
	}
	xgpu_vulkan_hdr_frame(&frame);
	hdr[0] = (float)frame.mode;
	hdr[1] = frame.peak;
	/* (the view's light over the UI's white; the display's full-frame
	peak, 0 none) */
	hdr[2] = frame.ui;
	hdr[3] = frame.full_frame;
	target->written++;
	if (color_image == target->multisampled)
		target->unresolved = 1;
	/* (the view as the transparent surfaces left it, for the upscaler's
	reactive mask: before these passes change the whole frame) */
	if (xgpu_vulkan_upscale_before_post(color_image))
		targets_bind();
	/* (display.prism_tone_curve's curve over the traced light, then
	display.prism_tone's grade, then display.prism_bloom: their passes, then
	the view's pass again for the tone map) */
	if (xgpu_vulkan_rt_tone_curve(color_image, record->corners))
		targets_bind();
	if ((record->bloom >> XGPU_PRISM_TONE_SHIFT) && xgpu_vulkan_post_prism_tone(color_image, record->corners,
		(int)((record->bloom >> XGPU_PRISM_TONE_SHIFT) & 0xff)))
		targets_bind();
	if ((record->bloom & 0xff) && xgpu_vulkan_post_bloom(color_image, record->corners, (int)(record->bloom & 0xff)))
		targets_bind();
	xgpu_vulkan_post_tone_map(color_image, depth_image, record->corners, hdr);
	/* (the stream's targets again: the same, so that the pass goes on) */
	targets_bind();
}

/* ---------- visibility tests, frames */

static void stream_visibility_begin(void *context)
{
	(void)context;
	xgpu_vulkan_visibility_begin();
	stream.uniforms_dirty = 1;
}

static void stream_visibility_end(void *context, const struct xgpu_stream_visibility_end *record)
{
	(void)context;
	/* (the count written for the game is of its pixels: divided by the
	samples one of them is) */
#ifdef HALO_VR
	if (host_vulkan_vr_active() && stream.capabilities.fragment_stores)
		xgpu_vulkan_visibility_end(record->slot, record->area * (float)(record->views > 1 ? record->views : 1),
			record->test);
	else
#endif
		xgpu_vulkan_visibility_end(record->slot, record->area * (float)(record->samples > 1 ? record->samples : 1),
			record->test);
	stream.uniforms_dirty = 1;
}

static void stream_present(void *context, uint32_t back_buffer)
{
	(void)context;
	stream.back_buffer = host_render_stream_loading_holds() ? 0 : back_buffer;
}

/* the base and additions images, the colour target's size and format: 1
if they are */
static int deferred_images(const struct stream_target *color)
{
	struct xgpu_vulkan_image_description description;

	if (deferred.base && deferred.additions && deferred.width == color->width && deferred.height == color->height &&
		deferred.format == color->format)
		return 1;
	xgpu_vulkan_image_destroy(deferred.base);
	xgpu_vulkan_image_destroy(deferred.additions);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = color->format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	if (description.format == XGPU_VULKAN_FORMAT_RGBA16F)
		description.usage |= XGPU_VULKAN_USAGE_INPUT;
	description.width = color->width;
	description.height = color->height;
	description.depth_or_layers = 1;
	description.levels = 1;
	deferred.base = xgpu_vulkan_image_create(&description);
	deferred.additions = xgpu_vulkan_image_create(&description);
	deferred.width = color->width;
	deferred.height = color->height;
	deferred.format = color->format;
	return deferred.base && deferred.additions;
}

/* one of the phase images started: the colour of from copied (its alpha is
the one the passes read), its red, green and blue cleared to value */
static void deferred_start(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *image, float value)
{
	const float color[4] = { value, value, value, 1.0f };
	int32_t whole[1][4];

	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)deferred.width;
	whole[0][3] = (int32_t)deferred.height;
	xgpu_vulkan_image_copy_rectangle(from, 0, image, whole[0]);
	xgpu_vulkan_set_targets(image, NULL, 0);
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
		XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_RED | XGPU_VULKAN_CLEAR_GREEN | XGPU_VULKAN_CLEAR_BLUE, color, 1.0f,
		0);
}

/* the G-buffer's words and depth, the colour target's size: 1 if they are */
static int gbuffer_images(const struct stream_target *color)
{
	/* (the terrain's HQ layers read and write the words where they are
	drawn, where the device can: an input attachment too) */
	gbuffer.words = prepass_image_of(gbuffer.words, XGPU_VULKAN_FORMAT_RGBA32_UINT, color->width, color->height,
		XGPU_VULKAN_USAGE_INPUT);
	gbuffer.depth = prepass_image(gbuffer.depth, XGPU_VULKAN_FORMAT_D24S8, color->width, color->height);
	gbuffer.extras = prepass_image(gbuffer.extras, XGPU_VULKAN_FORMAT_RGBA32_UINT, color->width, color->height);
	gbuffer.width = color->width;
	gbuffer.height = color->height;
	return gbuffer.words && gbuffer.depth && gbuffer.extras;
}

/* display.lighting "raster": the resolve's light lit from the bake
(xgpu_vulkan_bake.c), the G-buffer's targets and cameras its */
struct raster_context
{
	struct xgpu_vulkan_image *words, *extras;
	const struct xgpu_stream_scene_view *view;
	uint32_t bake_view;
	/* (display.lighting "pathtraced": the resolve's value, its profile,
	denoiser and view) */
	uint32_t phase;
	/* display.prism_raster_composition "materials": Raster's own materials
	compose the frame whole (else CE's compose Raster's light) */
	int materials;
	/* display.prism_raster_objects "volume": an object's light the volume's
	alone (else never under Classic's for its pixel) */
	int objects_volume;
	/* display.enhanced_light_shadows: 0 off, 1 low, 2 high, 3 ultra */
	uint32_t light_shadows;
};

static struct xgpu_vulkan_image *raster_relight(struct xgpu_vulkan_image *light, struct xgpu_vulkan_image *base,
	struct xgpu_vulkan_image *additions, int *whole, void *context)
{
	struct raster_context *raster = (struct raster_context *)context;

	return xgpu_vulkan_bake_raster(light, base, additions, raster->words, raster->extras, raster->view, raster->bake_view,
		raster->materials, raster->objects_volume, raster->light_shadows, whole);
}

/* display.lighting "pathtraced": the frame lit by the path tracer
(xgpu_vulkan_pt.c), the G-buffer's targets and cameras its */
static struct xgpu_vulkan_image *pt_relight(struct xgpu_vulkan_image *light, struct xgpu_vulkan_image *base,
	struct xgpu_vulkan_image *additions, int *whole, void *context)
{
	struct raster_context *raster = (struct raster_context *)context;

	return xgpu_vulkan_pt_frame(light, base, additions, raster->words, raster->extras, raster->view, raster->phase,
		whole);
}

/* the terrain overhaul's water layer (T7: PRISM_TERRAIN's WATER_DRAW, about
a CE water group's draws in rasterizer_xbox_water.c): what is behind the
water kept at BEGIN (the colour; its alpha then emptied, which the capture
draws make 1 at the water's pixels), CE's ripples taken at CAPTURED (and the
reflection cube their draw had at stage 3), CE's base map and the mask at
END (the colour target), after CE's depth: xgpu_vulkan_water.c composites
the layer, which is copied into the colour target over the window's view
(what the game's capture draws left elsewhere put back with it). Where it
cannot be, the frame behind is put back, and the water is not drawn (logged
once). */
static struct
{
	struct xgpu_vulkan_image *behind, *ripples;
	struct xgpu_stream_terrain_water begun;
	struct xgpu_vulkan_image *cube;
	uint32_t color, depth;
	int state, pending, pathtraced, failed_logged, unfit_logged;
	uint32_t groups;
} water_layer;

/* an image of a target's kind and size, made again where it differs */
static struct xgpu_vulkan_image *water_image(struct xgpu_vulkan_image **kept, struct xgpu_vulkan_image *like)
{
	const struct xgpu_vulkan_image_description *had = *kept ? xgpu_vulkan_image_description(*kept) : NULL;
	const struct xgpu_vulkan_image_description *description = xgpu_vulkan_image_description(like);
	struct xgpu_vulkan_image_description made;

	if (had && had->width == description->width && had->height == description->height &&
		had->format == description->format)
		return *kept;
	xgpu_vulkan_image_destroy(*kept);
	memset(&made, 0, sizeof(made));
	made.type = XGPU_VULKAN_IMAGE_2D;
	made.format = description->format;
	made.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
	made.width = description->width;
	made.height = description->height;
	made.depth_or_layers = 1;
	made.levels = 1;
	*kept = xgpu_vulkan_image_create(&made);
	return *kept;
}

static void water_failed(const char *why)
{
	if (!water_layer.failed_logged)
	{
		water_layer.failed_logged = 1;
		host_logf(HOST_LOG_WARN, "prism water: a group not drawn (%s): what was behind it put back", why);
	}
}

/* the window's colour and depth targets, where the layer can use them */
static int water_targets(struct stream_target **color_out, struct stream_target **depth_out)
{
	struct stream_target *color = target_get(stream.color);
	struct stream_target *depth = target_get(stream.depth);

	*color_out = color;
	*depth_out = depth;
	return color && depth && depth->depth && color->layers == 1 && color->samples <= 1 && depth->samples <= 1 &&
		depth->width == color->width && depth->height == color->height;
}

/* a group's BEGIN, at its first capture draw (its targets bound): what is
behind the water kept */
static void water_begin_pending(void)
{
	struct stream_target *color, *depth;
	int fits;

	if (!water_layer.pending)
		return;
	water_layer.pending = 0;
	water_layer.state = 0;
	fits = water_targets(&color, &depth);
	if (!fits || deferred.hold)
	{
		if (!fits && water_layer.unfit_logged < 3)
		{
			water_layer.unfit_logged++;
			host_logf(HOST_LOG_WARN, "prism water: the window's targets are not the layer's (colour %ux%u, %u "
				"layers, %d samples; depth %ux%u, %d samples, depth %d): CE's water's place left as it is",
				color ? color->width : 0, color ? color->height : 0, color ? color->layers : 0,
				color ? color->samples : 0, depth ? depth->width : 0, depth ? depth->height : 0,
				depth ? depth->samples : 0, depth ? depth->depth : 0);
		}
		return;
	}
	if (!water_image(&water_layer.behind, color->image))
		return;
	xgpu_vulkan_image_copy(color->image, 0, 0, water_layer.behind, 0, 0);
	water_layer.color = stream.color;
	water_layer.depth = stream.depth;
	water_layer.state = 1;
	targets_bind();
	/* (the colour's alpha emptied: the capture draws write 1 at the water's
	pixels, the layer's mask; the alpha behind is put back with the layer) */
	{
		static const float zero[4];
		int32_t whole[1][4];

		whole[0][0] = whole[0][1] = 0;
		whole[0][2] = (int32_t)color->width;
		whole[0][3] = (int32_t)color->height;
		xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_ALPHA, zero, 1.0f,
			0);
	}
}

/* the frame's sun (SCENE_LIGHTS'), its colour's largest channel 1 */
static void water_sun(struct xgpu_vulkan_water_job *job)
{
	const struct xgpu_stream_scene_light *lights;
	uint32_t count = 0, serial = 0, index;

	lights = xgpu_vulkan_scene_light_table(&count, &serial);
	for (index = 0; lights && index < count; index++)
	{
		if (lights[index].type == XGPU_SCENE_LIGHT_SUN && (lights[index].flags & XGPU_SCENE_LIGHT_FLAG_ON))
		{
			float most = lights[index].radiance[0];

			if (lights[index].radiance[1] > most)
				most = lights[index].radiance[1];
			if (lights[index].radiance[2] > most)
				most = lights[index].radiance[2];
			if (!(most > 0.0f))
				return;
			memcpy(job->sun_direction, lights[index].position, sizeof(job->sun_direction));
			job->sun_color[0] = lights[index].radiance[0] / most;
			job->sun_color[1] = lights[index].radiance[1] / most;
			job->sun_color[2] = lights[index].radiance[2] / most;
			job->sun = 1;
			return;
		}
	}
}

/* an opaque water's layer (d40's: a level material of the water class), over
the window's resolved frame: its reflection, Fresnel and the sun's highlight
over CE's own colour of it (the terrain overhaul's T7) */
static void water_opaque(struct stream_target *color, struct stream_target *depth, struct xgpu_vulkan_image *words,
	int pathtraced)
{
	struct xgpu_vulkan_image *classes = xgpu_vulkan_terrain_water_classes();
	struct xgpu_vulkan_water_job job;
	struct xgpu_vulkan_image *made;
	int32_t whole[4];

	if (!classes || !words || !gbuffer.extras || !gbuffer.view_known || !depth || !depth->depth ||
		color->samples > 1 || depth->width != color->width || depth->height != color->height ||
		!water_image(&water_layer.behind, color->image))
		return;
	xgpu_vulkan_image_copy(color->image, 0, 0, water_layer.behind, 0, 0);
	memset(&job, 0, sizeof(job));
	job.behind = water_layer.behind;
	job.depth = depth->image;
	job.words = words;
	job.extras = gbuffer.extras;
	job.view = &gbuffer.view;
	job.classes = classes;
	job.power = 2.2f;
	job.pathtraced = pathtraced;
	water_sun(&job);
	xgpu_vulkan_pass_owner(PASS_OWNER_WATER);
	made = xgpu_vulkan_water_composite(&job);
	whole[0] = whole[1] = 0;
	whole[2] = (int32_t)color->width;
	whole[3] = (int32_t)color->height;
	if (made)
		xgpu_vulkan_image_blit(made, whole, color->image, whole, 0);
	xgpu_vulkan_pass_owner(NULL);
}

static void stream_water(const struct xgpu_stream_prism_terrain *record)
{
	const struct xgpu_stream_terrain_water *step = (const struct xgpu_stream_terrain_water *)record->items;
	struct stream_target *color, *depth;
	int fits;

	if (step->step == XGPU_TERRAIN_WATER_BEGIN)
	{
		/* (the game's targets are bound with its next draw: what is behind
		the water is taken then, water_begin_pending) */
		water_layer.state = 0;
		water_layer.cube = NULL;
		water_layer.begun = *step;
		water_layer.pending = 1;
		return;
	}
	water_layer.pending = 0;
	fits = water_targets(&color, &depth);
	if (!water_layer.state || stream.color != water_layer.color || stream.depth != water_layer.depth || !fits)
	{
		if (water_layer.state && water_layer.unfit_logged < 6)
		{
			water_layer.unfit_logged++;
			host_logf(HOST_LOG_WARN, "prism water: a group's targets changed between its steps: not drawn");
		}
		water_layer.state = 0;
		return;
	}
	if (step->step == XGPU_TERRAIN_WATER_CAPTURED)
	{
		if (water_layer.state != 1 || !water_image(&water_layer.ripples, color->image))
		{
			water_layer.state = 0;
			return;
		}
		xgpu_vulkan_image_copy(color->image, 0, 0, water_layer.ripples, 0, 0);
		/* (the ripples' draw's stage 3: CE's reflection cube) */
		water_layer.cube = stream.textures[3].image && stream.textures[3].kind == XGPU_VULKAN_IMAGE_CUBE ?
			stream.textures[3].image : NULL;
		water_layer.state = 2;
		targets_bind();
		return;
	}
	/* END: the base map's capture read where the game drew it (the colour
	target, which the layer's frame is copied into after it) */
	if (water_layer.state == 2)
	{
		struct xgpu_vulkan_water_job job;
		struct xgpu_vulkan_image *made = NULL;
		int32_t whole[4];
		/* (its pass begun this frame for the window: a view of no opaque
		surface, under the water in fog, has its words empty) */
		int have_gbuffer = (gbuffer.drawn || gbuffer.begun) && gbuffer.color == stream.color && gbuffer.width == color->width &&
			gbuffer.height == color->height && gbuffer.words && gbuffer.extras && gbuffer.view_known;

		memset(&job, 0, sizeof(job));
		job.behind = water_layer.behind;
		job.ripples = water_layer.ripples;
		job.base = color->image;
		job.depth = depth->image;
		job.words = have_gbuffer ? gbuffer.words : NULL;
		job.extras = have_gbuffer ? gbuffer.extras : NULL;
		job.cube = water_layer.cube;
		job.view = have_gbuffer ? &gbuffer.view : NULL;
		job.water = &water_layer.begun;
		job.power = 2.2f;
		job.pathtraced = water_layer.pathtraced;
		water_sun(&job);
		if (!have_gbuffer && water_layer.unfit_logged < 9)
		{
			water_layer.unfit_logged++;
			host_logf(HOST_LOG_WARN, "prism water: no G-buffer for the group (drawn %d, its colour %u, the "
				"window's %u, %ux%u against %ux%u, words %d, extras %d, view %d)", gbuffer.drawn, gbuffer.color,
				stream.color, gbuffer.width, gbuffer.height, color->width, color->height, gbuffer.words != NULL,
				gbuffer.extras != NULL, gbuffer.view_known);
		}
		xgpu_vulkan_pass_owner(PASS_OWNER_WATER);
		/* (T8: in Path Traced, the reflection's and the refraction's rays
		traced through the frame's scene, in the screen's march's place) */
		if (have_gbuffer && water_layer.pathtraced)
			xgpu_vulkan_pt_water(water_layer.ripples, color->image, water_layer.begun.plane,
				xgpu_vulkan_water_ripples(), &job.traced_up, &job.traced_down, &job.traced_aux, &job.reference);
		if (!have_gbuffer)
			water_failed("no G-buffer of the window's");
		else
			made = xgpu_vulkan_water_composite(&job);
		xgpu_vulkan_pass_owner(NULL);
		whole[0] = whole[1] = 0;
		whole[2] = (int32_t)color->width;
		whole[3] = (int32_t)color->height;
		if (made && xgpu_vulkan_image_blit(made, whole, color->image, whole, 0))
		{
			water_layer.groups++;
		}
		else
		{
			if (have_gbuffer)
				water_failed("its pass cannot run, or its frame cannot be copied");
			xgpu_vulkan_image_copy(water_layer.behind, 0, 0, color->image, 0, 0);
		}
		color->written++;
		targets_bind();
	}
	water_layer.state = 0;
}

/* PRISM_TERRAIN (the terrain overhaul, T0): xgpu_vulkan_terrain.c's; its
water draws (T7) the water layer's */
static void stream_prism_terrain(void *context, const struct xgpu_stream_prism_terrain *record)
{
	(void)context;
	if (record->phase == XGPU_TERRAIN_WATER_DRAW)
	{
		stream_water(record);
		return;
	}
	xgpu_vulkan_terrain_record(record);
}

static void stream_prism_bake(void *context, const struct xgpu_stream_prism_bake *record, const void *data)
{
	(void)context;
	xgpu_vulkan_bake_record(record, data);
}

static void stream_gbuffer_phase(void *context, uint32_t value)
{
	struct stream_target *color = target_get(stream.color);
	uint32_t phase = value & 0xffu;

	(void)context;
	/* (the G-buffer pass ended, whatever else is so: its draws go to their
	targets again) */
	if (phase == XGPU_GBUFFER_PHASE_GBUFFER_END)
	{
		if (gbuffer.active)
		{
			if (gbuffer.ready)
				xgpu_vulkan_gpu_time_mark(1);
			/* (port: "pathtraced": the objects' structures built, at the
			window's eye) */
			if (gbuffer.ready && gbuffer.objects)
			{
				float eye[3] = { 0.0f, 0.0f, 0.0f };

				if (gbuffer.view_known)
					memcpy(eye, gbuffer.view.now[0], sizeof(eye));
				(void)xgpu_vulkan_rt_objects_end(eye);
			}
			gbuffer.objects = 0;
			gbuffer.active = gbuffer.ready = 0;
			gbuffer.albedo_bound = 0;
			stream.uniforms_dirty = 1;
			xgpu_vulkan_set_third_target(NULL);
			xgpu_vulkan_set_second_target(NULL);
			targets_bind();
		}
		return;
	}
	/* (begun: its draws skipped whatever else is so, drawn where it can be) */
	if (phase == XGPU_GBUFFER_PHASE_GBUFFER_BEGIN)
	{
		gbuffer.active = 1;
		gbuffer.pass_number++;
	}
	if (prepass.active || shadow.active || stream.preparing || !color || color->depth || color->layers > 1)
		return;
	if (phase == XGPU_GBUFFER_PHASE_GBUFFER_BEGIN)
	{
		static const float zero[4];
		int32_t whole[1][4];

		if ((stream.samples && color->multisampled) || !gbuffer_images(color))
			return;
		gbuffer.color = stream.color;
		gbuffer.ready = 1;
		gbuffer.drawn = 0;
		/* (the terrain's HQ layers are this window's to draw again) */
		xgpu_vulkan_terrain_window();
		gbuffer.begun = 1;
		/* (port: "pathtraced": the objects' capture opened) */
		gbuffer.objects = xgpu_vulkan_rt_objects_only();
		if (gbuffer.objects)
			xgpu_vulkan_rt_window_begin();
		/* (the albedo target, where a material has maps: cleared to 0, no
		pack's albedo; only a pack's twins write it, so its write mask is
		not the words': where the device lets each target have its own; and
		a pack's uber-shader samples the textures' set's material bindings,
		which the set has only where the device draws materials) */
		gbuffer.albedo_drawn = 0;
		gbuffer.albedo_bound = gbuffer.pack_materials && stream.capabilities.independent_blend &&
			stream.capabilities.materials &&
			(gbuffer.albedo = prepass_image(gbuffer.albedo, XGPU_VULKAN_FORMAT_RGBA8, color->width, color->height)) != NULL;
		gbuffer.material = gbuffer.instance = gbuffer.flags = 0;
		memset(gbuffer.uniform_key, 0, sizeof(gbuffer.uniform_key));
		stream.uniforms_dirty = 1;
		xgpu_vulkan_gpu_time_mark(0);
		xgpu_vulkan_set_target_views(gbuffer.words, gbuffer.depth, 0, 1);
		xgpu_vulkan_set_second_target(gbuffer.extras);
		xgpu_vulkan_set_third_target(gbuffer.albedo_bound ? gbuffer.albedo : NULL);
		whole[0][0] = whole[0][1] = 0;
		whole[0][2] = (int32_t)color->width;
		whole[0][3] = (int32_t)color->height;
		xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
			XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL, zero, 1.0f, 0);
		return;
	}
	if (stream.samples && color->multisampled)
	{
		if (!deferred.refused)
			host_logf(HOST_LOG_WARN, "vulkan: display.lighting \"ce_deferred\" is not drawn with multisampling; "
				"the frame is drawn as \"ce\"");
		deferred.refused = 1;
		deferred.phase = 0;
		return;
	}
	if (phase == XGPU_GBUFFER_PHASE_BASE)
	{
		if (!deferred_images(color))
		{
			deferred.phase = 0;
			return;
		}
		deferred.color = stream.color;
		deferred_start(color->image, deferred.base, 1.0f);
		deferred.phase = XGPU_GBUFFER_PHASE_BASE;
		deferred.albedo_over = 0;
		targets_bind();
	}
	/* (the diffuse texture pass drawn, the decals next: the level's base
	colour where its materials' maps drew it, the maps' in the base target's
	place, under the decals; nothing at all where none did) */
	else if (phase == XGPU_GBUFFER_PHASE_BASE_TEXTURED)
	{
		struct xgpu_vulkan_image *words = gbuffer.drawn && gbuffer.color == stream.color &&
			gbuffer.width == color->width && gbuffer.height == color->height ? gbuffer.words : NULL;

		if (deferred.phase == XGPU_GBUFFER_PHASE_BASE && stream.color == deferred.color && words &&
			gbuffer.albedo_drawn && gbuffer.albedo && !deferred.albedo_over)
		{
			deferred.albedo_over = xgpu_vulkan_post_albedo_over(deferred.base, gbuffer.albedo, words);
			targets_bind();
		}
		/* (the terrain overhaul's HQ layers over the level's ground, under the
		decals: xgpu_vulkan_terrain.c, where this frame's PRISM_TERRAIN asks) */
		if (deferred.phase == XGPU_GBUFFER_PHASE_BASE && stream.color == deferred.color && words)
		{
			xgpu_vulkan_pass_owner(PASS_OWNER_TERRAIN);
			xgpu_vulkan_terrain_layers(deferred.base, words, gbuffer.extras, gbuffer.view_known ? &gbuffer.view : NULL);
			xgpu_vulkan_pass_owner(NULL);
			targets_bind();
		}
	}
	else if (phase == XGPU_GBUFFER_PHASE_ADDITIONS && deferred.phase == XGPU_GBUFFER_PHASE_BASE &&
		stream.color == deferred.color)
	{
		deferred_start(deferred.base, deferred.additions, 0.0f);
		deferred.phase = XGPU_GBUFFER_PHASE_ADDITIONS;
		targets_bind();
	}
	else if (phase == XGPU_GBUFFER_PHASE_RESOLVE && deferred.phase && stream.color == deferred.color)
	{
		if (deferred.phase == XGPU_GBUFFER_PHASE_BASE)
			deferred_start(deferred.base, deferred.additions, 0.0f);
		deferred.phase = 0;
		/* (the statistics' split: the opaque surfaces' passes before it) */
		xgpu_vulkan_gpu_time_split();
		{
			int view = (int)((value & XGPU_GBUFFER_PHASE_VIEW_MASK) >> XGPU_GBUFFER_PHASE_VIEW_SHIFT);
			int raster = (value & XGPU_GBUFFER_PHASE_RASTER) != 0;
			int pathtraced = (value & XGPU_GBUFFER_PHASE_PATHTRACED) != 0, held;
			struct stream_target *depth = target_get(stream.depth);
			/* (the G-buffer's, where it was drawn for this window) */
			struct xgpu_vulkan_image *words = gbuffer.drawn && gbuffer.color == stream.color &&
				gbuffer.width == color->width && gbuffer.height == color->height ? gbuffer.words : NULL;
			struct raster_context context;

			/* (display.lighting "raster": the light lit from the bake first,
			xgpu_vulkan_bake.c; its views shown in the light's place) */
			context.words = words;
			context.extras = words ? gbuffer.extras : NULL;
			context.view = gbuffer.view_known ? &gbuffer.view : NULL;
			context.bake_view = raster && view >= (int)XGPU_GBUFFER_VIEW_BAKE_LIGHT &&
				view <= (int)XGPU_GBUFFER_VIEW_RASTER_DIFFUSE ? (uint32_t)view : 0;
			context.phase = value;
			context.materials = (value & XGPU_GBUFFER_PHASE_RASTER_MATERIALS) != 0;
			context.objects_volume = (value & XGPU_GBUFFER_PHASE_RASTER_OBJECTS_VOLUME) != 0;
			context.light_shadows = raster ? (value & XGPU_GBUFFER_PHASE_RASTER_LIGHT_SHADOWS_MASK) >>
				XGPU_GBUFFER_PHASE_RASTER_LIGHT_SHADOWS_SHIFT : 0;
			held = view != 0;
			if (context.bake_view)
				view = 2;
			else if (view >= (int)XGPU_GBUFFER_VIEW_BAKE_LIGHT)
				/* (the path tracer's views: its whole frame is the view) */
				view = 0;
			/* (the level's base colour, where its materials' maps drew it, the
			maps' in the base target's place: what the resolve, its views and
			Raster take; at the texture pass's end, BASE_TEXTURED, or here where
			that did not come) */
			if (words && gbuffer.albedo_drawn && gbuffer.albedo && !deferred.albedo_over)
				xgpu_vulkan_post_albedo_over(deferred.base, gbuffer.albedo, words);
			deferred.albedo_over = 0;
			/* (and the terrain's HQ layers, where that phase did not come) */
			if (words)
			{
				xgpu_vulkan_pass_owner(PASS_OWNER_TERRAIN);
				xgpu_vulkan_terrain_layers(deferred.base, words, gbuffer.extras,
					gbuffer.view_known ? &gbuffer.view : NULL);
				xgpu_vulkan_pass_owner(NULL);
			}
			water_layer.pathtraced = pathtraced;
			if (raster && !words && !pathtraced)
				xgpu_vulkan_bake_raster_note(0);
			xgpu_vulkan_post_deferred_resolve(color->image, deferred.base, deferred.additions, words,
				words ? gbuffer.extras : NULL, depth && depth->depth && !depth->multisampled ? depth->image : NULL, view,
				pathtraced && words ? pt_relight : raster && words ? raster_relight : NULL, &context);
			/* (the terrain overhaul's debug views over the frame, where this
			frame's PRISM_TERRAIN asks for them: its class view is a view) */
			xgpu_vulkan_terrain_debug(color->image, words, gbuffer.view_known ? &gbuffer.view : NULL);
			held |= xgpu_vulkan_terrain_view_held();
			/* (T7: an opaque water's layer over the frame, where the map has one) */
			if (!held)
				water_opaque(color, depth && !depth->multisampled ? depth : NULL, words, pathtraced);
			/* (a view: nothing more over it this frame) */
			deferred.hold = held;
		}
		color->written++;
		targets_bind();
	}
}

static void stream_frame_end(void *context)
{
	struct stream_target *back_buffer = target_get(stream.back_buffer);
	int present_window = !host_render_stream_loading_holds();

	(void)context;
	/* (a window's phases never past its frame) */
	deferred.phase = 0;
	/* (the terrain's FRAME is this frame's alone; the water layer's sets of
	four frames back used again) */
	xgpu_vulkan_terrain_frame_end();
	xgpu_vulkan_water_frame_end();
	xgpu_vulkan_pt_water_frame_end();
	deferred.hold = 0;
	deferred.albedo_over = 0;
	gbuffer.active = gbuffer.ready = 0;
	gbuffer.objects = 0;
	gbuffer.drawn = 0;
	gbuffer.begun = 0;
	gbuffer.albedo_drawn = 0;
	world_make_some();
	prepass.twins_made = 0;
	shadow.twins_made = 0;
	stream.material_frame++;
	xgpu_vulkan_pass_owner(PASS_OWNER_MSAA_RESOLVE);
	target_resolve(back_buffer);
	/* (debug.pass_times: the frame's composition, encoding and present) */
	xgpu_vulkan_pass_owner(PASS_OWNER_FINAL);
#ifdef HALO_VR
	/* (the headset shows the frames: the window, hidden, is not presented
	to, which could wait for a display that never takes a frame) */
	if (host_vulkan_vr_active())
	{
		back_buffer = NULL;
		present_window = 0;
	}
#endif
	xgpu_vulkan_frame_end(back_buffer ? back_buffer->image : NULL, present_window);
	/* (display.prism_textures: the replacements' levels read since copied
	before the next frame's draws) */
	xgpu_vulkan_store_frame();
	/* (display.prism_models: the meshes read since copied too) */
	xgpu_vulkan_meshes_frame();
	/* (and what of the replacements the frames drew lately is still to
	come, for the guest's debug.camera_path_settle) */
	host_render_stream_streams_pending(xgpu_vulkan_store_pending() + xgpu_vulkan_meshes_pending());
	xgpu_vulkan_pass_owner(NULL);
	/* (debug.load_trace: each frame's end on the render thread, whose
	spacing tools/load_benchmark.py reads as the frames' times after a load) */
	if (stream.trace_frames)
		host_load_trace("vulkan.frame.end", "");
	if (stream.after_frames && !--stream.after_frames)
	{
		struct xgpu_vulkan_texture_statistics textures;

		xgpu_vulkan_textures_statistics_peek(&textures);
		host_load_trace("prepare.vulkan.after", "frames=600 made=%u remade=%u bytes=%llu misses=%u",
			textures.made - stream.after_textures.made, textures.remade - stream.after_textures.remade,
			(unsigned long long)(textures.bytes - stream.after_textures.bytes), stream.pipeline_misses);
	}
	stream.back_buffer = 0;
	xgpu_vulkan_textures_frame_end();
	/* (the GPU's time so far, for the guest: a report's) */
	{
		int measured;
		uint64_t gpu_nanoseconds = xgpu_vulkan_gpu_nanoseconds(&measured);

		if (measured)
			host_render_stream_gpu_time(gpu_nanoseconds);
	}
	if (stream.statistics)
	{
		static uint32_t frames;

		if (++frames % 600 == 0)
		{
			struct xgpu_vulkan_statistics statistics;
			struct xgpu_vulkan_texture_statistics textures;

			xgpu_vulkan_statistics(&statistics);
			xgpu_vulkan_textures_statistics(&textures);
			host_logf(HOST_LOG_INFO, "vulkan: %u frames: %u submissions, %u passes, %u draws, %u clears (%u drawn), "
				"%u attachment loads, %u attachment clears, %u texture sets written, %u reused, %u pipelines made "
				"(%.1f ms), %u uploads ordered, %u early, %llu ring bytes; %u stores discarded (%u at frames' ends), "
				"%u resolves in passes, %u skipped; %u passes continued, %u put aside, %u buffers renamed; "
				"textures %u made, %u remade, %u images, %u effects' thicknesses baked (%.1f ms); "
				"GPU %.3f ms a frame, %.3f ms between frames; %u local reads",
				statistics.frames, statistics.submissions, statistics.passes, statistics.draws, statistics.clears,
				statistics.clears_as_draws, statistics.attachment_loads, statistics.attachment_clears,
				statistics.texture_sets_written,
				statistics.texture_sets_reused,
				statistics.pipelines_made, statistics.pipeline_seconds * 1000.0, statistics.uploads_ordered,
				statistics.uploads_early, (unsigned long long)statistics.ring_bytes, statistics.stores_discarded,
				statistics.frame_end_discards, statistics.resolves_in_pass, statistics.resolves_skipped,
				statistics.passes_continued, statistics.passes_aside, statistics.buffers_renamed, textures.made, textures.remade,
				textures.images, textures.thickness, textures.thickness_seconds * 1000.0,
				statistics.gpu_frames ? statistics.gpu_milliseconds / statistics.gpu_frames : 0.0,
				statistics.frames_timed ? statistics.frame_seconds * 1000.0 / statistics.frames_timed : 0.0,
				statistics.local_reads);
			{
				char text[1024];

				if (xgpu_vulkan_store_statistics(text, sizeof(text)))
					host_logf(HOST_LOG_INFO, "%s", text);
				if (xgpu_vulkan_meshes_statistics(text, sizeof(text)))
					host_logf(HOST_LOG_INFO, "%s", text);
			}
		}
	}
	/* (each stage's texture looked for at least once a frame, so that the
	cache sees it used and keeps it: textures_bind; and its sampler) */
	stream.textures_dirty = TEXTURES_ALL;
	memset(stream.sampler_valid, 0, sizeof(stream.sampler_valid));
}

static void stream_open(void *context, void *ring, uint32_t ring_size, volatile uint32_t *visibility)
{
	(void)context;
	stream.ring = ring;
	stream.ring_size = ring_size;
	xgpu_vulkan_set_visibility_output(visibility);
}

static uint64_t stream_fence(void *context)
{
	(void)context;
	return xgpu_vulkan_fence();
}

static void stream_wait(void *context, uint64_t fence)
{
	(void)context;
	xgpu_vulkan_wait(fence);
}

static int stream_fence_ready(void *context, uint64_t fence)
{
	(void)context;
	return xgpu_vulkan_fence_ready(fence);
}

static void stream_initialize(void *context, struct xgpu_stream_capabilities *capabilities)
{
	(void)context;
	xgpu_vulkan_capabilities(&stream.capabilities);
	memset(capabilities, 0, sizeof(*capabilities));
	capabilities->largest_target = (int32_t)stream.capabilities.largest_target;
	capabilities->most_samples = (int32_t)stream.capabilities.samples;
	capabilities->most_anisotropy = (int32_t)stream.capabilities.anisotropy;
	/* (visibility counts from occlusion queries, not the pixel shaders, but
	where the device's queries are the costlier) */
	capabilities->sample_counting = stream.capabilities.shader_visibility != 0;
	if (capabilities->sample_counting)
		xgpu_vulkan_visibility_count_samples(1);
	capabilities->cutout_prepass = (uint8_t)((stream.capabilities.alpha_test_drop ? 1 : 0) |
		(stream.capabilities.cutout_prepass ? 2 : 0));
	capabilities->clear_alone = stream.capabilities.clear_alone != 0;
	capabilities->draw_bounds = stream.capabilities.draw_bounds != 0;
	capabilities->bgra_vertex_colors = 1;
	capabilities->base_vertex = 1;
	capabilities->sample_mask = 1;
	capabilities->mixed_constant_blend = 1;
	/* (the lights' block and cells are made with the device) */
	capabilities->dynamic_lights = 1;
	capabilities->dynamic_lights_preparable = 1;
	/* (display.hdr: the half floats, the draws' tags blended in their
	shaders, reading the pixels they draw over, the tone map in place:
	where the device reads its colour attachments, the desktop's) */
	capabilities->hdr = stream.capabilities.color_read != 0;
	/* (display.prism_material_overlay: its shaders, xgpu_spirv.c's) */
	capabilities->material_overlay = 1;
	/* (display.prism_lightmaps: xgpu_spirv.c's; display.prism_bloom:
	xgpu_vulkan_post.c's passes, where the half floats are drawn) */
	capabilities->lightmap_filter = 1;
	capabilities->bloom = stream.capabilities.color_read != 0;
	/* (display.prism_shadows "cascaded": its pass and set, where the device
	binds five sets) */
	capabilities->prism_shadows = xgpu_vulkan_prism_shadows_possible() != 0;
	/* (display.prism_textures: PRISM's texture store, xgpu_vulkan_store.c) */
	capabilities->texture_store = (uint8_t)xgpu_vulkan_store_available();
	/* (display.prism_models: PRISM's mesh store, xgpu_vulkan_meshes.c) */
	capabilities->mesh_store = (uint8_t)xgpu_vulkan_meshes_available();
	/* (display.prism_materials: the GGX path's shaders, xgpu_spirv.c's, and
	the textures' set's bindings for its images, xgpu_vulkan.c's) */
	capabilities->materials = (uint8_t)(capabilities->texture_store && stream.capabilities.materials);
	/* (display.prism_rt: ray queries and acceleration structures,
	xgpu_vulkan_rt.c) */
	capabilities->ray_tracing = (uint8_t)xgpu_vulkan_rt_available();
	/* (display.ambient_occlusion "ray_traced": xgpu_vulkan_world_rt.c) */
	capabilities->ray_queries = stream.capabilities.ray_queries != 0;
	/* (display.output_depth: RGBA16's 16-bit channels) */
	capabilities->deep_sdr = stream.capabilities.deep_sdr != 0;
	/* (display.soft_particles: the VR effects' soft fade in a draw of no
	views, the depth target sampled where it is, in a pass that writes none
	of it: effect_textures. Not Android's: a phone's tile GPU would store
	and load its tiles at each such pass) */
#ifndef __ANDROID__
	capabilities->soft_effects = 1;
#endif
	snprintf(capabilities->device, sizeof(capabilities->device), "%s", stream.capabilities.device);
}

static void stream_prepare(void *context)
{
	const char *detail = getenv("HALO_LOAD_TRACE_DETAIL");

	(void)context;
	stream.trace_pipeline_descriptions = host_load_trace_enabled() && detail && *detail && strcmp(detail, "0");
	xgpu_vulkan_preparation_service(host_render_stream_loading_service);
	stream.preparing = 1;
	stream.prepare_pipelines = xgpu_vulkan_pipeline_count();
	stream.trace_preparing = host_load_trace_enabled();
	memset(stream.trace_seconds, 0, sizeof(stream.trace_seconds));
	memset(stream.trace_counts, 0, sizeof(stream.trace_counts));
	xgpu_vulkan_statistics_peek(&stream.trace_statistics);
	xgpu_vulkan_textures_statistics_peek(&stream.trace_textures);
}

static uint32_t stream_prepared(void *context)
{
	double started = host_load_trace_clock(CLOCK_MONOTONIC), finished;

	(void)context;
	xgpu_vulkan_preparation_service(NULL);
	finished = host_load_trace_clock(CLOCK_MONOTONIC);
	if (stream.trace_preparing)
	{
		struct xgpu_vulkan_statistics now;
		struct xgpu_vulkan_texture_statistics textures;
		int stage;
		static const char *names[4] = { "textures", "uniforms", "vertices_indices", "draw" };

		xgpu_vulkan_statistics_peek(&now);
		xgpu_vulkan_textures_statistics_peek(&textures);
		host_load_trace("prepare.vulkan.work", "draws=%u passes=%u submissions=%u ring_bytes=%llu waits=%llu wait_seconds=%.6f",
			now.draws - stream.trace_statistics.draws, now.passes - stream.trace_statistics.passes,
			now.submissions - stream.trace_statistics.submissions,
			(unsigned long long)(now.ring_bytes - stream.trace_statistics.ring_bytes),
			(unsigned long long)(now.waits - stream.trace_statistics.waits), now.wait_seconds - stream.trace_statistics.wait_seconds);
		host_load_trace("prepare.vulkan.textures", "made=%u remade=%u images=%u bytes=%llu thickness=%u "
			"thickness_seconds=%.6f",
			textures.made - stream.trace_textures.made, textures.remade - stream.trace_textures.remade,
			textures.images - stream.trace_textures.images, (unsigned long long)(textures.bytes - stream.trace_textures.bytes),
			textures.thickness - stream.trace_textures.thickness,
			textures.thickness_seconds - stream.trace_textures.thickness_seconds);
		for (stage = 0; stage < 4; stage++)
			host_load_trace("prepare.vulkan.stage", "stage=%s count=%llu seconds=%.6f", names[stage],
				(unsigned long long)stream.trace_counts[stage], stream.trace_seconds[stage]);
		stream.trace_preparing = 0;
		stream.after_textures = textures;
		stream.after_frames = 600;
	}
	/* Clearing the preparation service drains queued native descriptions.
	The reply follows compilation of every requested layout and target. */
	host_logf(HOST_LOG_INFO, "vulkan: map preparation made %llu pipelines (%llu total)",
		(unsigned long long)(xgpu_vulkan_pipeline_count() - stream.prepare_pipelines),
		(unsigned long long)xgpu_vulkan_pipeline_count());
	stream.preparing = 0;
	stream.prepared = 1;
	prepass.twins = 0;
	/* (the pipelines just made kept, where they are new: Android seldom
	lets the app exit cleanly, which also saves them) */
	if (xgpu_vulkan_pipeline_count() != stream.prepare_pipelines)
		xgpu_vulkan_pipeline_cache_save();
	return started >= 0.0 && finished >= started ? (uint32_t)((finished - started) * 1000.0) : 0;
}

void xgpu_vulkan_stream_debug(int statistics, const char *shader_folder)
{
	stream.statistics = statistics != 0;
	stream.shader_folder = shader_folder && *shader_folder ? shader_folder : NULL;
}

const struct host_render_backend *xgpu_vulkan_stream_backend(void)
{
	static struct host_render_backend backend;

	if (!backend.open)
	{
		xgpu_vulkan_capabilities(&stream.capabilities);
		stream.trace_frames = host_load_trace_enabled();
		backend.open = stream_open;
		backend.fence = stream_fence;
		backend.wait = stream_wait;
		/* (else the render thread waits for each frame's fence:
		HALO_VULKAN_FENCE_WAIT) */
		if (stream.capabilities.completion_told && xgpu_vulkan_completion_notify(host_render_stream_gpu_completed))
			backend.fence_ready = stream_fence_ready;
		backend.initialize = stream_initialize;
		backend.target_create = stream_target_create;
		backend.target_delete = stream_target_delete;
		backend.target_multisample = stream_target_multisample;
		backend.target_resolve = stream_target_resolve;
		backend.set_targets = stream_set_targets;
		backend.clear = stream_clear;
		backend.clear_target = stream_clear_target;
		backend.read_target = stream_read_target;
		backend.set_textures = stream_set_textures;
		backend.material_overlay = stream_material_overlay;
		backend.texture_store_map = xgpu_vulkan_store_map;
		backend.mesh_store_map = xgpu_vulkan_meshes_map;
		backend.mesh_instance = xgpu_vulkan_meshes_instance;
		backend.mesh_draw = xgpu_vulkan_meshes_draw_part;
		backend.material_define = stream_material_define;
		backend.material_bind = stream_material_bind;
		backend.set_constants = stream_set_constants;
		backend.vertex_program = stream_vertex_program;
		backend.vertex_lighting = stream_vertex_lighting;
		backend.pipeline_define = stream_pipeline_define;
		backend.pipeline = stream_pipeline;
		backend.pipeline_stand_in = stream_pipeline_stand_in;
		backend.draw_state = stream_draw_state;
		backend.mirror_write = stream_mirror_write;
		backend.set_vertices = stream_set_vertices;
		backend.draw = stream_draw;
		backend.draw_indices = stream_draw_indices;
		backend.draw_indexed = stream_draw_indexed;
		backend.draw_immediate = stream_draw_immediate;
		backend.visibility_begin = stream_visibility_begin;
		backend.visibility_end = stream_visibility_end;
		backend.present = stream_present;
		backend.loading = xgpu_vulkan_loading;
		backend.loading_owned = xgpu_vulkan_loading_owned;
		backend.loading_art = xgpu_vulkan_loading_art;
		backend.loading_scene = xgpu_vulkan_loading_scene;
		backend.loading_progress = xgpu_vulkan_loading_progress;
		backend.loading_mode = xgpu_vulkan_loading_mode;
		backend.loading_caption = xgpu_vulkan_loading_caption;
		backend.frame_end = stream_frame_end;
		backend.prepare = stream_prepare;
		backend.prepared = stream_prepared;
		backend.dynamic_lights_prepare = stream_dynamic_lights_prepare;
		backend.dynamic_lights_upload = stream_dynamic_lights_upload;
		backend.dynamic_lights_change = stream_dynamic_lights_change;
		backend.dynamic_lights_halos = stream_dynamic_lights_halos;
		backend.dynamic_lights_world = stream_dynamic_lights_world;
		backend.anti_aliasing_prepare = stream_anti_aliasing_prepare;
		backend.anti_alias = stream_anti_alias;
		backend.hdr = stream_hdr;
		backend.tone_map = stream_tone_map;
		backend.picture_top = stream_picture_top;
		backend.gamma = stream_gamma;
		backend.gbuffer_phase = stream_gbuffer_phase;
		backend.scene_material = stream_scene_material;
		backend.scene_material_maps = stream_scene_material_maps;
		backend.gbuffer_draw = stream_gbuffer_draw;
		backend.scene_instance = stream_scene_instance;
		backend.scene_view = stream_scene_view;
		backend.prism_bake = stream_prism_bake;
		backend.prism_terrain = stream_prism_terrain;
		backend.sharp_upscale = stream_sharp_upscale;
		backend.hdr_sdr_curve = stream_hdr_sdr_curve;
		backend.hdr_peak_nits = stream_hdr_peak_nits;
		backend.hdr_gamut = stream_hdr_gamut;
		backend.pass_times = stream_pass_times;
		backend.panini = stream_panini;
		/* display.upscaler (xgpu_vulkan_upscale.c) */
		backend.upscale = stream_upscale;
		/* display.ambient_occlusion "world" (#578, docs/world-ao.md): the
		field's 3D image (XGPU_SPIRV_BINDING_WORLD_SDF) and the window's block
		(XGPU_SPIRV_BINDING_WORLD_AO), both in XGPU_SPIRV_SET_OCCLUSION */
		backend.world_ao_field = stream_world_ao_field;
		backend.world_ao_cascades = stream_world_ao_cascades;
		backend.world_ao_window = stream_world_ao_window;
		backend.world_ao_prepass = stream_world_ao_prepass;
		/* display.prism_rt (docs/prism_rt.md, xgpu_vulkan_rt.c) */
		backend.rt_static = stream_rt_static;
		backend.scene_static = stream_scene_static;
		backend.scene_lights = stream_scene_lights;
		backend.rt_frame = stream_rt_frame;
		backend.prism_shadows = stream_prism_shadows;
		/* ... "ray_traced"'s scene (xgpu_vulkan_world_rt.c), where the device has
		ray queries */
		backend.world_ao_mesh = stream_world_ao_mesh;
		backend.world_ao_instances = stream_world_ao_instances;
#ifdef HALO_VR
		host_vulkan_vr_backend(&backend);
#endif
	}
	return &backend;
}
