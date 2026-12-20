/* A mod's RGBM lightmap pages as the device tells them to the renderer (port/linux/src/d3d8_device.c's
halo_lightmap_page and material_modes_told, xgpu.h's XGPU_TEXTURE_MODES_LIGHTMAP_RGBM): the bit only for the stage
whose texture is the page told, forgotten as the stage's texture is set again and as the texture cache lets every
texture go (source/cache/xbox_texture_cache.c's texture_cache_flush, texture_cache_close as a map unloads); a
record's draw played again with material maps keeps its RGBM bits (journal_material_twin); the material maps are not
sent for a draw with RGBM bits alone (material_send). The device holds the texture cache's entries, which another
bitmap takes once a page is let go of: a page's bit must not reach that bitmap. */

#include "harness.h"

#include <stdint.h>

typedef unsigned long DWORD;
typedef int BOOL;
#define WINAPI
#define D3DTSS_MAXSTAGES 4
typedef struct
{
	void *Data;
} D3DBaseTexture;

#include "decls.inc"

static struct
{
	D3DBaseTexture *textures[D3DTSS_MAXSTAGES];
} device;
static struct
{
	uint32_t material_modes;
} inputs;
static struct
{
	unsigned int normal, orm;
	const D3DBaseTexture *base;
	BOOL sent;
	unsigned int sent_normal, sent_orm;
	struct xgpu_sampler sent_sampler;
} material;
static BOOL journal_playing;
static int materials_sent;

static void sampler_describe(int stage, BOOL mipmapped, BOOL hires, BOOL rendered, struct xgpu_sampler *sampler)
{
	(void)stage, (void)mipmapped, (void)hires, (void)rendered;
	memset(sampler, 0, sizeof(*sampler));
}

static void xgpu_backend_set_material(const struct xgpu_sampler *sampler, unsigned int normal, unsigned int orm)
{
	(void)sampler, (void)normal, (void)orm;
	materials_sent++;
}

/* (the journal: a recorded draw's state, and the bitmaps' material maps) */
enum { _journal_object_none, _journal_object_bitmap };
struct journal_state
{
	struct
	{
		uint32_t material_modes;
	} inputs;
	struct
	{
		int kind;
		unsigned long value;
	} textures[4];
};
static unsigned long maps_of_bitmap;
static unsigned long material_maps(unsigned long tag_index)
{
	(void)tag_index;
	return maps_of_bitmap;
}
static const struct
{
	unsigned long (*material_maps)(unsigned long tag_index);
} journal_bitmaps = { material_maps };
static struct
{
	const __typeof__(journal_bitmaps) *bitmaps;
} journal = { &journal_bitmaps };

/* (the texture cache) */
static int global_d3d_device, flushes;
static struct
{
	int cache, textures, stolen_memory;
} xbox_texture_cache_globals;
#define IDirect3DDevice8_KickPushBuffer(device) ((void)(device))
#define IDirect3DDevice8_IsBusy(device) ((void)(device))
static void lruv_flush(int cache)
{
	(void)cache;
	flushes++;
}
static void data_make_invalid(int array)
{
	(void)array;
}

/* (the structure's passes, rasterizer_xbox_environment.c's: the debug options as the game plays, and a lightmap
bitmap's page set to a texture as rasterizer_xbox.c's rasterizer_set_texture_bitmap_data does it, the texture
cache's entry for it; the mod's encoding of its pages, mod_bitmaps.c's) */
struct bitmap_data
{
	D3DBaseTexture *entry;
	long encoding;
};
enum
{
	_rasterizer_drawing_mode_normal, _rasterizer_drawing_mode_bump_color, _rasterizer_drawing_mode_bump_edge,
	_rasterizer_drawing_mode_specular_mask, _rasterizer_drawing_mode_specular_mask_times_bump_color,
	_rasterizer_drawing_mode_specular_mask_times_bump_edge, _rasterizer_drawing_mode_diffuse_texture_times_bump_color,
	_rasterizer_drawing_mode_diffuse_texture_times_bump_edge
};
enum { _rasterizer_lightmap_mode_normal, _rasterizer_lightmap_mode_fullbright };
enum
{
	D3DTSS_ADDRESSU, D3DTSS_ADDRESSV, D3DTSS_MAGFILTER, D3DTSS_MINFILTER, D3DTSS_MIPFILTER, D3DTADDRESS_CLAMP,
	_d3d_texture_state_address_u = D3DTSS_ADDRESSU, _d3d_texture_state_address_v = D3DTSS_ADDRESSV,
	_d3d_texture_state_mag_filter = D3DTSS_MAGFILTER, _d3d_texture_state_min_filter = D3DTSS_MINFILTER,
	_d3d_texture_state_mip_filter = D3DTSS_MIPFILTER, _d3d_texture_address_clamp = D3DTADDRESS_CLAMP
};
static struct
{
	int drawing_mode, draw_environment_lightmaps, draw_environment_specular_lightmaps,
		draw_environment_reflection_lightmap_masks, draw_environment_reflections, lightmap_filtering_enabled;
	float lightmap_ambient;
} rasterizer_debug_options = { _rasterizer_drawing_mode_normal, TRUE, TRUE, TRUE, TRUE, TRUE, 0.0f };
static struct
{
	int lightmap_mode;
} rasterizer_globals;
static struct
{
	BOOL lightmap_missing;
	struct
	{
		float red, green, blue;
	} local_lightmap_ambient_color;
} rasterizer_environment_globals;
static void D3DDevice_SetTextureState_Deferred(DWORD stage, int state, DWORD value)
{
	(void)stage, (void)state, (void)value;
}
static float real_seed_random(unsigned long *seed)
{
	(void)seed;
	return 0.5f;
}
static void D3DDevice_SetTexture(DWORD stage, D3DBaseTexture *texture);
#define IDirect3DDevice8_SetTexture(device, stage, texture) D3DDevice_SetTexture(stage, texture)
static boolean rasterizer_set_texture_bitmap_data(short stage, struct bitmap_data const *bitmap)
{
	D3DDevice_SetTexture((DWORD)stage, bitmap->entry);
	return TRUE;
}
static long mod_bitmaps_lightmap_encoding(struct bitmap_data const *bitmap)
{
	return bitmap ? bitmap->encoding : 0;
}
void halo_lightmap_page(int stage, long encoding);

#include "under_test.inc"

/* two of the texture cache's entries (the device holds an entry's D3DBaseTexture), their pixels */
static char pixels_p[4], pixels_q[4], pixels_r[4];
static D3DBaseTexture entry_3, entry_5;

static void reset(void)
{
	DWORD stage;

	for (stage = 0; stage < D3DTSS_MAXSTAGES; stage++)
		D3DDevice_SetTexture(stage, NULL);
	memset(&material, 0, sizeof(material));
	entry_3.Data = pixels_p;
	entry_5.Data = pixels_q;
}

static void case_told(void)
{
	reset();
	D3DDevice_SetTexture(2, &entry_3);
	CHECK(material_modes_told() == 0, "a page not told read as RGBM");
	halo_lightmap_page(2, 1);
	CHECK(material_modes_told() == XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2), "the page told: %#lx",
		(unsigned long)material_modes_told());
	halo_lightmap_page(2, 0);
	CHECK(material_modes_told() == 0, "a plain page told read as RGBM");
	/* (each stage's own: the specular lightmap's texture 1, the reflection mask's texture 0) */
	D3DDevice_SetTexture(1, &entry_5);
	halo_lightmap_page(1, 1);
	D3DDevice_SetTexture(0, &entry_3);
	halo_lightmap_page(0, 1);
	CHECK(material_modes_told() == (XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(0) | XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(1)),
		"stages 0 and 1: %#lx", (unsigned long)material_modes_told());
}

/* a stage's texture that is not the page told there (set as a record plays, the device's state given as it was) */
static void case_per_stage(void)
{
	reset();
	D3DDevice_SetTexture(2, &entry_3);
	halo_lightmap_page(2, 1);
	device.textures[2] = &entry_5;
	CHECK(material_modes_told() == 0, "another texture in the told stage read as RGBM");
	device.textures[2] = &entry_3;
	device.textures[1] = &entry_3;
	CHECK(material_modes_told() == XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2), "the page in another stage read as RGBM: %#lx",
		(unsigned long)material_modes_told());
	entry_3.Data = NULL;
	CHECK(material_modes_told() == 0, "a page with no pixels read as RGBM");
}

/* the reviewer's leak: the page's cache entry let go of and loaded again with another bitmap, set to the stage
by a draw that tells nothing (a weapon's, the HUD's) */
static void case_entry_taken(void)
{
	reset();
	D3DDevice_SetTexture(0, &entry_3);
	halo_lightmap_page(0, 1);
	D3DDevice_SetTexture(0, &entry_5);
	CHECK(material_modes_told() == 0, "another texture set read as RGBM");
	entry_3.Data = pixels_r;
	D3DDevice_SetTexture(0, &entry_3);
	CHECK(material_modes_told() == 0, "another bitmap in the page's entry read as RGBM");
	/* (set again, told again: the page's) */
	halo_lightmap_page(0, 1);
	CHECK(material_modes_told() == XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(0), "told again");
}

/* the page still set, no draw setting its stage again: the cache flushed (a mod's change), or the map unloaded */
static void case_flushed(void)
{
	reset();
	D3DDevice_SetTexture(2, &entry_3);
	halo_lightmap_page(2, 1);
	texture_cache_flush();
	CHECK(flushes == 1, "the cache not flushed");
	entry_3.Data = pixels_r;
	CHECK(material_modes_told() == 0, "after the cache's flush, its entry read as RGBM");
	halo_lightmap_page(2, 1);
	texture_cache_close();
	CHECK(material_modes_told() == 0, "after the map's unloading, its entry read as RGBM");
}

/* an MCC texture's header freed while set: its address taken again */
static void case_mcc_unbound(void)
{
	reset();
	D3DDevice_SetTexture(2, &entry_3);
	halo_lightmap_page(2, 1);
	xgpu_mcc_texture_unbind((const DWORD *)&entry_3);
	CHECK(!device.textures[2], "the stage keeps the freed header");
	device.textures[2] = &entry_3;
	CHECK(material_modes_told() == 0, "a header at the freed one's address read as RGBM");
}

/* a model's material maps and a page together: both told; the maps not sent for the page alone */
static void case_material(void)
{
	reset();
	D3DDevice_SetTexture(0, &entry_5);
	material.normal = 7;
	material.base = &entry_5;
	D3DDevice_SetTexture(2, &entry_3);
	halo_lightmap_page(2, 1);
	CHECK(material_modes_told() == (XGPU_TEXTURE_MODES_NORMAL_MAP | XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2)),
		"maps and page: %#lx", (unsigned long)material_modes_told());
	inputs.material_modes = XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2);
	materials_sent = 0;
	material_send();
	CHECK(materials_sent == 0, "the material maps sent for a draw with an RGBM page alone");
	inputs.material_modes = XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2) | XGPU_TEXTURE_MODES_NORMAL_MAP;
	material_send();
	CHECK(materials_sent == 1, "the material maps not sent for a draw with them");
}

/* a record's draw played again as a model's with its maps: its recorded RGBM bits kept */
static void case_journal_twin(void)
{
	struct journal_state state;

	reset();
	D3DDevice_SetTexture(0, &entry_5);
	memset(&state, 0, sizeof(state));
	state.textures[0].kind = _journal_object_bitmap;
	maps_of_bitmap = HALO_GPU_JOURNAL_NORMAL_MAP;
	CHECK(journal_material_twin(&state) == XGPU_TEXTURE_MODES_NORMAL_MAP, "the twin of a draw with no bits: %#lx",
		(unsigned long)journal_material_twin(&state));
	state.inputs.material_modes = XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(0);
	CHECK(journal_material_twin(&state) == (XGPU_TEXTURE_MODES_NORMAL_MAP | XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(0)),
		"the twin of a draw with an RGBM page: %#lx", (unsigned long)journal_material_twin(&state));
	maps_of_bitmap = 0;
	CHECK(journal_material_twin(&state) == 0, "a twin with no maps");
	maps_of_bitmap = HALO_GPU_JOURNAL_ORM_MAP;
	state.inputs.material_modes = XGPU_TEXTURE_MODES_ORM_MAP;
	CHECK(journal_material_twin(&state) == 0, "a twin of a draw with its maps");
}

/* the structure's passes setting a page (the lightmap's, the specular lightmap's, the reflection mask's): each
tells it, its stage's draws read it so; a plain page's not; the next pass's texture there not */
static void case_passes(void)
{
	struct bitmap_data rgbm = { &entry_3, 1 }, plain = { &entry_5, 0 };

	reset();
	_rasterizer_environment_lightmap_begin(&rgbm);
	CHECK(material_modes_told() == XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2), "the lightmap pass: %#lx",
		(unsigned long)material_modes_told());
	_rasterizer_environment_specular_lightmap_begin(&rgbm);
	CHECK(material_modes_told() == (XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2) | XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(1)),
		"the specular lightmap pass: %#lx", (unsigned long)material_modes_told());
	_rasterizer_environment_reflection_lightmap_mask_begin(&rgbm);
	CHECK(material_modes_told() == (XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(2) | XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(1) |
		XGPU_TEXTURE_MODES_LIGHTMAP_RGBM(0)), "the reflection mask pass: %#lx", (unsigned long)material_modes_told());
	/* (a plain page in each: none) */
	_rasterizer_environment_lightmap_begin(&plain);
	_rasterizer_environment_specular_lightmap_begin(&plain);
	_rasterizer_environment_reflection_lightmap_mask_begin(&plain);
	CHECK(material_modes_told() == 0, "plain pages: %#lx", (unsigned long)material_modes_told());
	/* (a lightmap pass with no lightmap: texture 2 none) */
	_rasterizer_environment_lightmap_begin(&rgbm);
	_rasterizer_environment_lightmap_begin(NULL);
	CHECK(material_modes_told() == 0, "no lightmap: %#lx", (unsigned long)material_modes_told());
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("told") case_told();
	else CASE("per-stage") case_per_stage();
	else CASE("entry-taken") case_entry_taken();
	else CASE("flushed") case_flushed();
	else CASE("mcc-unbound") case_mcc_unbound();
	else CASE("material") case_material();
	else CASE("journal-twin") case_journal_twin();
	else CASE("passes") case_passes();
	else return 2;
	return 0;
}
