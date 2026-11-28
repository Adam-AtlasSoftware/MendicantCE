# PRISM ray tracing (`display.prism_rt`)

Hardware ray tracing for the Vulkan renderer, off by default. It follows the design in the PRISM overhaul's
`raytracing_design.md`; this page says what is built and how it fits the frame.

## Principles

- **Off is off.** With `display.prism_rt = "off"` (the default, and the Classic preset's) the game sends no record
  and no shader changes: the frames are byte for byte the base build's (checked at b30 with fixed step, 46 of 46
  frames, and again with the ray tracing extensions enabled against `HALO_VULKAN_NO_RT=1`). The device enables
  `VK_KHR_acceleration_structure`, `VK_KHR_ray_query` and `VK_KHR_deferred_host_operations` (with buffer device
  addresses) where present; its buffers and pipelines are made with the first frame that traces, never for a game
  that does not. Where the card has no ray queries, every mode is off and the menus' rows are greyed out.
- **Client-side and render-only.** The game reads only the camera's sky, the structure's render geometry and its
  shaders' tags and bitmaps (read-only once loaded) and the settings; nothing is simulated, saved or sent between
  machines.
- **One light rig.** The traced light is CE's own lights at the scales the relight fit found CE's lightmaps made of
  (the bake and the trace share them: "The rig", below), so a converged trace reproduces CE's pages by calibration,
  not by clamps. The sun is split as `light = A + S·v`: `S` the rig's sun by the facing, `v` its visibility, `A`
  everything else. A shadow removes exactly `S·(1 − v)`, the same for a cliff's and a Marine's shadow.
- **`shadows` and `gi` keep CE's lightmaps** and change only the sun's share of them (`display.prism_rt_sun`):
  - `all` (the default): the surfaces read the traced texel as a factor and a light added
    (`XGPU_AMBIENT_OCCLUSION_RT_LIGHT`, as `pathtraced`'s): the rig's sun as the rays see it (one ray through the
    level, its alpha-tested surfaces and the objects) less as the lightmap's texel held it (through the structure,
    from about the point over a texel's width: the page's soft edge), `S·(v − v')`, by the occlusion. The level's
    own shadows come out as sharp and as dark as the objects', from the same rays; where the rays and the page agree
    nothing changes. A level pixel never loses more than the sun's share of the light CE's lightmap gave it (the
    rig's sky and domes over theirs and the sun's: the pre-pass gives the lightmap's own light, below). An object
    only loses light (CE lit it by one sample under it). At half resolution the factor alone,
    `(A + S·v) / (A + S·v')` with the rig's `A` and `S`, the bake's sharp mask's form;
  - `objects`: the rig's sun taken only where an object blocks it and the structure does not (the structure's own
    shadows are in the lightmap: never darkened again), as before; with no rig fitted, `0.65` of a sunlit
    lightmap's light (`0.55` of a model's) by `smoothstep` facing terms, as before;
  - the occlusion follows world AO's rules: the level is darkened only by objects (2 wu, 0.7 strength), objects by
    objects (their own creases among them, 1 wu) and by the structure close by (0.5 wu), at 0.6 strength;
  - `gi`: an object's light is shaded by the probes' light (now the rig's, off real albedo, every bounce) along its
    normal against their mean over the sphere, within 1/k to k (k = 1.25 at `display.prism_rt_mood` 100).
- **`pathtraced` replaces the lightmaps' light** with the rig's, traced (below), and then keeps CE's look as far as
  `display.prism_rt_style` asks: `faithful` holds each region to CE's light, at CE's exposure; `remix` does not.
- **CE's own object shadows are left out while the rays trace** (any mode on: `prism_rt_sun_shadows`, render.c),
  and so are `display.prism_shadows = "cascaded"`'s (`prism_shadows_pass_begin`): drawn as well, two shadows of one
  object stacked (the kit ran `pathtraced` with cascaded). With no sun, the traced occlusion stands for CE's shadow.
- **The sun is the sky's narrowest light** (`render_sky_sun`): the narrowest under 0.1 rad across whose power times
  its brightest channel is at least a quarter of the sky's strongest. a50's moon, not its brighter 50 degree dome
  (whose shadows fell straight down from the zenith); c10 (a 20 degree dome alone) has none. The other sky lights
  are the rig's domes.

## The frame

```
render_frame ─► world_ao_frame_begin ─► prism_rt_frame_begin: the BSP's triangles (once, a slice a frame: RT_STATIC),
                                        the sun, sky, lights and settings (RT_FRAME)
render_window ─► world AO's pre-pass (forced on while prism_rt is): each opaque draw's twin writes its pixel's
                 normal, distance and flags; the backend captures each object draw as drawn (xgpu_vulkan_rt_capture:
                 where its vertices, indices and node matrices are on the GPU; the mesh store's skinned pieces
                 where a replacement mesh draws the part), and finds its entry (its acceleration structure, kept)
                 PREPASS_END ─► the moved draws skinned (compute: skin) ─► their BLAS built or refitted (one call)
                             ─► the first-person weapon masked out (compute: mask)
                             ─► TLAS (structure mask 1, its alpha-tested surfaces 2, each object draw an
                                 instance, mask 4, the cutouts' 8)
                             ─► gi: a quarter of the probes updated (DDGI-like, L1 spherical harmonics a channel)
                             ─► trace (compute, ray queries): sun rays to objects and structure, occlusion rays,
                                 gi's probes read at an object's pixel
                             ─► resolve (compute): 3x3 cross-bilateral (a neighbour's distance off the pixel's
                                 plane, never across an object's edge with the level), temporal blend by the
                                 last camera (an object's history never taken for the level's: the history's
                                 distance is negative where it was an object's)
                             ─► the surfaces read it in world AO's place (xgpu_vulkan_world_ao_set_pixels)
```

Files: `port/linux/game/prism_rt.c` (the game's half), `port/linux/vulkan/xgpu_vulkan_rt.c` (acceleration structures,
capture, passes), `xgpu_vulkan_rt_glsl.inc` (the compute shaders, written by `tools/prism_rt_glsl/generate.py`:
edit it, not the `.inc`; `tools/vulkan_rt_shaders.py` compiles them to `xgpu_vulkan_rt_shaders.c`), records
`RT_STATIC` and `RT_FRAME` in `xgpu_stream.h`.

## What is traced

- **The structure:** its render geometry's environment surfaces, in world space, with each triangle's material and
  base map coordinates: the opaque ones in one bottom-level structure (`PREFER_FAST_TRACE`, mask 1), the
  alpha-tested ones (grates, fences, leaf cards; `display.prism_rt_alpha`) in another (mask 2, not opaque: each
  candidate kept where its material's alpha map's texel is past half), built once when a BSP is first drawn; the
  light cards (transparent shaders with radiosity power) only as lamps, never traced. Water and other transparent
  surfaces are not traced.
- **The objects:** every pre-pass draw with the world's light (characters, vehicles, weapons, scenery), and its
  occluders (models lighting themselves, the Elites' armour), as drawn: their
  permutations, levels of detail and pose. Nothing of them is read on the CPU: the capture names where the draw's
  vertices (a mirror segment, the ring), indices (a segment; the CPU's, copied into the ring where they are needed)
  and constants (the ring's copy the draw used) already are on the GPU, which has device addresses for every storage
  buffer where it traces rays (xgpu_vulkan.c's `buffer_make`). Each draw has an **entry** (`display.prism_rt_cache`):
  its own triangle soup and bottom-level structure (`PREFER_FAST_TRACE | ALLOW_UPDATE`) in a pool of device memory,
  named from frame to frame by its vertices' and indices' places, layout, counts and occurrence in the window (another
  object of the same model is the next occurrence). A draw whose bytes (the segments' writes counted; for the host's
  bytes, a hash of a sample of them), node matrices (the rows its vertices name, learnt from the GPU a few frames on)
  and pose are as they were is neither skinned nor built: its structure is traced again. One that moved is skinned on
  the GPU (`skin`: a triangle an invocation, the stock vertex program's two-node blend, the draw's own vertices and
  rows) and its structure refitted (an update), built again every 48 refits or where node 0 jumped 3 wu; entries
  untraced for 300 frames are let go of. The top level has an instance a draw (identity transforms: the soups are in
  the world), whose custom index names its soup in a table the hits' normals are read from. The first-person weapon
  (an occluder whose skinned bounds lie all within 1 wu of the eye: `mask`, on the GPU, from the bounds `skin` gathers)
  is left out. With `display.prism_rt` on, a model whose
  pass adds self-illumination (the Elites) takes the world's light too (its occlusion slot is its vertex light's,
  before the self-illumination is added), so it receives the traced shadows and occlusion; world AO alone still leaves
  it out. Draws whose base map is a cutout (a fifth of
  its texels under half alpha: foliage) are alpha tested by their base map's mask at their base map coordinates
  where the draw has them (the stock layout's; mask 8, not opaque: a candidate kept where its texel is drawn), else
  traced as solid by the share of their texels drawn (each candidate kept by three quarters of that chance, a leaf
  letting a quarter of the light through); a ray from
  an object's pixel passes those within 5 wu of its start, a tree's crown, so its leaves are not darkened by their own
  canopy, which CE lit whole), with `display.prism_rt_alpha`; a part the mesh store's
  replacement mesh draws (`display.prism_models`) is traced as that mesh: its pieces' skinned vertices (the mesh
  store's own skinning of the frame, shared with its draw) and 32-bit indices, copied into its entry's soup where its
  bones moved (`display.prism_rt_objects` `low_lod`: the stock part instead; `auto`: the replacement within 40 wu of
  the eye and while the window's objects are under 75% of `RT_OBJECT_TRIANGLES` (2.25 million), the stock part past
  either; past that share an object beyond 40 wu is left out, so that the near ones always find room. With every
  model of b30 replaced and the mods' models (drawn in 10,000-triangle runs), 1.5 million triangles had filled the
  window two frames in three, and the objects drawn last were left out of the traced scene, a different few each
  frame: their shadows and occlusion came and went).
- **The level's remodel** (`display.prism_world_geometry` `remodel`, `display.prism_rt_world`): by default (`auto`,
  `drawn`) the level traced is PRISM v4's SCENE_STATIC (`docs/prism_scene_records.md`), the level as the window draws
  it: every remodelled surface's near and far levels are in the structure, and the level each surface is drawn at
  (SCENE_STATIC's _LEVELS, the remodel's own rule for the camera, off screen too) folds the other level's triangles
  to points, the structure refitted as levels change (`xgpu_vulkan_rt.c`'s levels pass), so that the rays meet the
  surface drawn, near and far (b30: 2.07 million triangles, 125 MB of structure). With the far level traced (the
  default before), a near surface's rays started under the far level's rock and were shadowed by it: blotches of
  shadow over b30's Forerunner structure. Otherwise the remodel's far
  level is traced where it is drawn (`far`) (b30: 282 thousand triangles for the map's 33 thousand, 19 MB of structure; 592
  thousand with the sealed remodel of combined2's data, whose far levels keep every edge vertex), or its
  near level whole (`remodel`, about 2 million), and world AO's pre-pass draws the same level, so that the rays leave
  the surface they trace (from the map's triangles, a ray started under the remodel's rock and was shadowed by it).
- Off-screen objects are not in the structure (they are captured from the pre-pass), so a tree behind the camera casts
  no traced shadow; off-screen structure does.

## GI's probes

A volume of probes about the camera (`medium` 24x12x24 at 1.5 wu, `low` 16x8x16 at 2, `high` 32x16x32 at 1.5, `ultra`
32x16x32 at 1), toroidal, a quarter updated a frame with 64 to 256 rays each (spherical Fibonacci, turned each frame),
blended at 0.9. A ray that leaves the level takes the sky's outdoor ambient radiosity (the sky tag's colour times
power); one that hits takes `0.3 ×` (the sun at the hit, if it sees it, plus the last probes' irradiance there):
indirect light only, as CE's own model light carries the sun directly. The hit's face normal is read from the
triangles through buffer device addresses. A probe that sees the back of the level's one-sided faces with a quarter of
its rays or more is inside it and not read. The probes hold no CE lightmap yet (the design's radiance pages): their
light is the sky's and the sun's bounce, which the per-pixel ratio keeps from changing CE's brightness.

## The rig

The lights of the bake and the trace (art_pipeline's `relight_bake.py` and `relight_calib.py`), per BSP, in the
units the relight fit made CE's pages of: a lightmap texel's light is the rig's light at that point, to `1 / gamma`
(`gamma` 1, or 2.2 where the fit chose it). Read by the game from
`<data>/prism_lightmaps/rebaked/<map>_<bsp>.scales.json` (the fit's `scales.json`: `sun`, `sky`, `gamma`, `emit`
{shader: scale}, `rgb` gains; made on the player's machine, never shipped). Where a BSP has none, or the fit found a
group gave none of its light (an indoor BSP's sun), the fits' typical scales stand in (sun 1.3, sky 3.6, lamps 0.5).

| Light | From | Traced as |
| --- | --- | --- |
| Sun | The sky's narrowest light (`render_sky_sun`) | Its colour by power, `scale.sun` and `rgb.sun`, over pi (the bake's sun lamp of strength 1 lights a white surface to 1 / pi), by the facing, through a disc (`display.prism_sun_size`) |
| Domes | The sky's other lights (b30's and a30's 50 degree zenith dome, a10's back light, a50's dome, c10's) | Cone lights at their diameter, by the sun's scale as the fit scaled them: a direction of the cone each (next events) at a pixel, their radiance where a path's ray leaves the level within one |
| Sky | The sky tag's outdoor ambient by power, `scale.sky`, `rgb.sky` | The radiance of every ray that leaves the level |
| Lamps | Every BSP shader with radiosity power: the light cards (transparent, not traced, never casting shadows) and the lamps' own surfaces | One-sided emitters along CE's normal (as the bake's): their emitted colour by power, `scale.emit[shader]`, `rgb.emit[shader]`, `display.prism_rt_emissive_scale`; ReSTIR DI at each pixel, one candidate at a path's hits |
| Glows | Environment self-illumination maps (`display.prism_rt_emissive "all"`) | Their mean light by their on colours, at the surfaces the paths meet |
| Dynamic lights | `world_scene`'s (flashlight, plasma, muzzle flashes) | Added by CE unshadowed; their bounce traced, and their traced shadows' share of their light taken (ReSTIR DI over them) |

Light fixtures (`scenario->light_fixtures`) are not in the rig: the bake has none, so their scale is not known.
`faithful`'s fill (below) puts back the light CE's pages show that the rig lacks.

**Materials.** Each BSP shader traced has a material (`RT_STATIC`'s `_MATERIALS`): its albedo (its base map's mean,
made linear, by its detail and micro detail maps' functions at their means, within 0.03 to 0.85, as the bake's), its
alpha map (alpha-tested environment shaders: the base map's alpha at 256 a side at most), its lamp's light and its
glow. The game reads the bitmaps as a draw loads them, once a BSP. An object's albedo is its base map's mean (the
host's texture cache, once a texture's generation). `display.prism_rt_materials "grey"`: 0.45 for all.

## Path tracing (`pathtraced`)

CE's frame is still drawn as CE draws it: what each pixel sees comes from the raster G-buffer (world AO's pre-pass,
at every pixel in this mode), the textures, specular and fog are CE's, and the transparent surfaces, effects,
particles, decals, water, the first-person weapon and the HUD are drawn exactly as before. What changes is the light
the opaque surfaces are given: the rig's, traced, in place of the lightmap's and of a model's ambient and distant
lights (`light × x + yzw` with `x` = 1 − the mood, 0 at `display.prism_rt_mood` 100).

```
PREPASS_END ─► objects' BLAS ─► TLAS (opaque structure 1, alpha-tested structure 2, objects 4, cutouts 8)
            ─► probes (a quarter a frame): their rays in the rig's light, each hit's albedo by the sun, a lamp,
               and the probes' last irradiance there (every bounce, kept from frame to frame)
            ─► path (every pixel; half in a checkerboard at low quality or display.prism_rt_rate half):
                 the sun's visibility (its disc): through the structure, then the objects where it is clear,
                 the structure's alone kept too (the anchor's measure); an object's pixel whichever way its
                 normal leans, its back lit by half (a leaf lit through)
                 the domes (a direction of each cone) and the lamps (ReSTIR DI: candidates mostly (85%) from the
                 lamps' grid cell about the point (a grid over the lamps, made with the structure's acceleration
                 structures, each cell listing the 16 lamps whose power over the squared distance to its middle is
                 most, picked by that weight), the rest by power over the level, the last
                 frame's reservoirs at the point and about it, their weight at most four frames' candidates; the one
                 kept traced for its shadow)
                 the sky and the bounces: one path a pixel, 1 to 4 bounces (display.prism_rt_bounces; by quality), cosine rays, each hit
                 its material's albedo by the sun, a lamp and its glow, the last ending in the probes;
                 Russian roulette past the second
                 the dynamic lights (ReSTIR DI over them, as before)
            ─► accumulate (temporal, an object's pixel reprojected by its owner's motion too: the light by
               1 / its length, at most 32 frames, the dynamic lights' change at most 3; the sun's visibility at most 8,
               held within its neighbours' reach this frame; a sample past 32 times its history held to it;
               an object's history never the level's)
            ─► tiles (8x8: CE's light and the traced light, summed over the pixels whose history has settled (4
               frames or more); their histograms for the exposure)
            ─► exposure (display.prism_exposure)
            ─► atrous x5 (5x5, steps 1 to 16: the light by the distance off the pixel's plane, the normal and its
               luminance against its variance (SVGF's edge-stopping: the variance over the 9x9 about the pixel in the
               first pass, more for a short history, carried and filtered in the others), the sun's visibility over
               steps 1 to 4 alone; never across an
               object's edge with the level (far off, an object and the ground behind it are within a few
               hundredths of each other's distance: a relative test let them blur into a ring); the sun's visibility also by its nearness
               over its spread), the last writing x and yzw: the rest + the rig's sun by the facing and the
               visibility, in CE's encoding, held to its region by the anchor, exposed
the 3D view's end ─► display.prism_tone_curve (compute, over a copy of the view) ─► prism_tone, bloom, tone map
```

The pre-pass's lightmap twins (those of draws reading the traced light) write the light their lightmap gives in the
inputs' fourth word (its square root, 8 bits a channel): CE's light at each level pixel, the anchor's and the
exposure's reference (`debug.prism_rt_view albedo`).

**Styles** (`display.prism_rt_style`; any of their settings set explicitly wins):

| | `faithful` (default) | `remix` |
| --- | --- | --- |
| `display.prism_rt_anchor` | 100: each region (a tent 40 pixels wide) held to CE's light within 1/1.5 to 1.5, and the light CE's region has past that added evenly in CE's colour there, both measured with the sun through the structure alone (CE's lightmap has no object's shadow, which the hold must not undo); no level pixel under half its CE light, nor an object's under half the light CE's model lighting gave it (the model's pre-pass twin writes it, 254 in the fourth word's top byte), less what an object's shadow takes | 0: the rig alone |
| `display.prism_exposure` | `fixed` (CE's) | `ce`: the traced light's median over the level's pixels pinned to CE's, within 1.5 EV, 2 EV a second |
| `display.prism_tone_curve` | `ce` (clipped) | `local`: each region compressed past half white, its detail kept, rolled off |
| `display.prism_rt_emissive` | `lights` | `all` (the glows too) |
| dynamic lights' traced shadows | 0.6 of their light | all of it |

The exposure applies to the traced light alone, as it is given to the surfaces, so effects, transparent surfaces and
the HUD stay in CE's encoding over it (pre-exposed). The keyed lightmap pass adds its light past the combiners'
clamp, so the level's light goes past white in `display.hdr`'s half floats; a model's light is still clamped at
CE's white. The tone curve needs the half floats (`display.hdr` on; none over 8 bits or a multisampled view).

**Methods** written from their papers (no code taken): ReSTIR DI (Bitterli, Wyman, Pharr, Shirley, Lefohn,
Jarosz, 2020) over the lamps and the dynamic lights, resampled importance sampling (Talbot, Cline, Egbert, 2005);
the visibility's moments and variance-guided weights after SVGF (Schied et al., 2017); the edge-avoiding a-trous
wavelet (Dammertz et al., 2010); Narkowicz's ACES fit (2016); the anchor after `raytracing_design.md` §8.5.

## Settings

`display.prism_rt` (`off` / `shadows` / `gi` / `pathtraced`),
`display.prism_rt_quality` (rays a pixel), `display.prism_rt_resolution`, `display.prism_rt_denoiser`,
`display.prism_rt_reflections`, `display.prism_rt_mood`, `display.prism_rt_objects`, `display.prism_rt_rate`,
`display.prism_rt_world`, `display.prism_rt_cache`, `display.prism_rt_sun`, `debug.prism_rt_view`,
`HALO_VULKAN_NO_RT=1`; the path tracer's look: `display.prism_rt_style`, `display.prism_rt_anchor`,
`display.prism_sun_size`, `display.prism_rt_emissive`, `display.prism_rt_emissive_scale`,
`display.prism_rt_materials`, `display.prism_rt_alpha`, `display.prism_rt_bounces`, `display.prism_exposure`
(`_range`, `_speed`, `_bias`), `display.prism_tone_curve` (port/linux/README.md has each);
`display.vulkan_device` chooses the graphics card (auto, the loader's index, `0x` and a PCI device id, or a part of its
name; the log lists them: `vulkan: device 0: ...`). Settings > Video > PRISM > Ray Tracing has Ray Tracing and,
while it is on, its quality, resolution, denoiser, Light Freedom, Traced Sun, Traced Level and Traced Light Look (the
look's page), with Lighting Classic alone (both PRISM modes turn `display.prism_rt` off); Traced Models, Keep Shapes
and Cutout Shadows in every mode that traces. Greyed out where the renderer cannot trace (docs/prism_settings.md). `HALO_VULKAN_STATS=1` logs the passes' GPU time every 600
frames.

## Not yet

RT reflections (`display.prism_rt_reflections` is read, not traced), full motion vectors (the denoisers reproject by
the camera and, for an object's pixel, by its world-occlusion owner's motion since the last frame (its first draw's
node 0, `motion[64]` in the pass): a turning or animating object's own parts still lag), textured materials at hits (each
material's mean), the painted sky as a light (the sky's ambient alone), light fixtures in the rig, a world radiance
cache (the probes about the camera stand for it), the alpha of an objects' cutout with no mask or coordinates (its
share of texels drawn stands for it), the in-engine visibility baker for RT off, Metal (and Metal's
emitter of the traced light), Deck and RDNA tuning. Models' traced light is clamped at CE's white.

## Measured: the light rig (e10f739de against combined2 c86480c53; GPU ms a frame, uncapped, 1080p, the kit's settings, the game stopped, the game's camera; b30 at tick 1350, the others at 300)

Each traced level in a run of its own (a card's memory never holds both); the new build's run and combined2's
alternated a map at a time. The machine was shared with another job's capture runs and Blender bakes
(`pt_runs/perf/*/perf.json` records each run's GPU load before it); read single values as within a few ms.
"combined2" is its own `pathtraced` (no styles) and its own shadows and gi.

RTX 3070 Ti:

| | b30 new | b30 combined2 | a10 new | a10 combined2 | a50 new | a50 combined2 | c10 new | c10 combined2 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| off | 7.2 | 8.1 | 5.4 | 6.7 | 5.9 | 6.5 | 5.9 | 6.9 |
| shadows, GAME'S, ultra | 9.8 | 10.0 | 11.2 | 10.1 | 11.2 | 10.5 | 11.9 | 11.9 |
| shadows, GAME'S, medium | 7.4 |  | 6.9 |  | 6.5 |  | 7.6 |  |
| shadows, REMODEL, ultra | 12.0 | 10.6 | 10.8 | 8.7 | 10.6 | 10.7 | 13.5 | 11.4 |
| shadows, REMODEL, medium | 7.7 |  | 8.2 |  | 7.0 |  | 8.2 |  |
| gi, GAME'S, ultra | 10.3 | 11.4 | 9.9 | 9.4 | 11.1 | 11.1 | 11.9 | 12.2 |
| gi, GAME'S, medium | 7.7 |  | 6.8 |  | 5.6 |  | 7.8 |  |
| gi, REMODEL, ultra | 14.4 | 11.8 | 11.3 | 10.2 | 16.7 | 14.2 | 17.4 | 14.3 |
| gi, REMODEL, medium | 9.2 |  | 8.4 |  | 6.6 |  | 9.6 |  |
| pathtraced faithful, GAME'S, ultra | 16.0 | 17.6 | 19.0 | 18.2 | 16.8 | 18.3 | 23.1 | 22.7 |
| pathtraced faithful, GAME'S, medium | 14.5 |  | 18.7 |  | 15.4 |  | 18.6 |  |
| pathtraced faithful, REMODEL, ultra | 22.9 | 22.7 | 40.4 | 20.3 | 38.8 | 31.0 | 32.0 | 35.7 |
| pathtraced faithful, REMODEL, medium | 19.3 |  | 27.6 |  | 23.2 |  | 21.3 |  |
| pathtraced remix, GAME'S, ultra | 16.9 |  | 20.3 |  | 18.5 |  | 22.6 |  |
| pathtraced remix, GAME'S, medium | 15.1 |  | 18.8 |  | 14.3 |  | 20.9 |  |
| pathtraced remix, REMODEL, ultra | 25.4 |  | 39.0 |  | 39.5 |  | 36.5 |  |
| pathtraced remix, REMODEL, medium | 20.9 |  | 26.5 |  | 23.4 |  | 24.5 |  |

RTX 2060 (a50 and c10 with the remodel traced not measured: a50's remodel at ultra ran past 400 ms a frame, the
card's 6 GB full, and the owner's game started before c10's; GAME'S runs shared the card's memory with nothing):

| | b30 new | b30 combined2 | a10 new | a10 combined2 | a50 new | a50 combined2 | c10 new | c10 combined2 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| off | 33.2 | 19.1 | 13.5 | 13.5 | 14.2 | 14.4 | 23.0 | 16.2 |
| shadows, GAME'S, ultra | 35.3 | 23.2 | 19.7 | 17.8 | 21.3 | 20.3 | 42.5 | 30.6 |
| shadows, GAME'S, medium | 20.8 |  | 15.3 |  | 13.9 |  | 36.8 |  |
| shadows, REMODEL, ultra | 27.5 | 29.1 | 21.5 | 19.5 |  |  |  |  |
| shadows, REMODEL, medium | 22.4 |  | 17.1 |  |  |  |  |  |
| gi, GAME'S, ultra | 25.2 | 23.7 | 20.8 | 18.4 | 22.4 | 20.9 | 45.1 | 40.6 |
| gi, GAME'S, medium | 19.6 |  | 15.8 |  | 14.4 |  | 34.4 |  |
| gi, REMODEL, ultra | 48.9 | 38.7 | 26.8 | 21.5 |  |  |  |  |
| gi, REMODEL, medium | 27.5 |  | 18.5 |  |  |  |  |  |
| pathtraced faithful, GAME'S, ultra | 37.8 | 38.8 | 49.0 | 34.0 | 37.9 | 36.0 | 58.9 | 77.2 |
| pathtraced faithful, GAME'S, medium | 33.1 |  | 41.7 |  | 32.2 |  | 48.1 |  |
| pathtraced faithful, REMODEL, ultra | 94.7 | 111.3 | 174.0 | 82.2 |  |  |  |  |
| pathtraced faithful, REMODEL, medium | 63.6 |  | 90.5 |  |  |  |  |  |
| pathtraced remix, GAME'S, ultra | 38.3 |  | 49.0 |  | 38.1 |  | 138.3 |  |
| pathtraced remix, GAME'S, medium | 33.4 |  | 41.7 |  | 32.3 |  | 77.9 |  |
| pathtraced remix, REMODEL, ultra | 94.8 |  | 173.5 |  |  |  |  |  |
| pathtraced remix, REMODEL, medium | 64.3 |  | 89.8 |  |  |  |  |  |

On the 2060, path traced with the remodel traced is 64 to 90 ms at medium and 95 to 174 ms at ultra: Traced Level
GAME'S (33 to 49 ms at medium, 38 to 59 ms at ultra) is the setting for it.

## Measured: the objects on the GPU, kept from frame to frame (b30 at tick 1350, the kit's settings, uncapped)

The owner's kit's config.toml (every PRISM setting on: remodelled level, rebaked lightmaps, cascaded shadows,
replacement models and materials, world AO; the 3D view drawn larger than the window for its Panini projection),
`HALO_MAX_FPS=-1 HALO_NO_VSYNC=1 HALO_INTERPOLATION=true`, the base build (e33939f45) and this one run one after the
other, each state measured over 1200 frames (`debug.gpu_stats`; the render thread's CPU from /proc over the same
frames, now named "openh1 render"). "Still": the game stopped (AI erased, the game's camera); "live": the game
playing on from tick 1350 (the beach fight, the Pelican), so its states are not the same frames from one build to
the other. Other work shared both GPUs and the CPU throughout (other games and a Blender bake; the load average near
35 on 32 threads): the GPU milliseconds of one run against another move by a millisecond or two, the render thread's
share of the frame is the steadier measure. Render ms is the render thread's CPU a frame (its share times the time
between frames).

| GPU, size, scene | state | GPU ms base → new | ms between frames base → new | render thread base → new (ms a frame) |
| --- | --- | --- | --- | --- |
| 3070 Ti 1080p still | off | 5.51 → 5.76 | 8.42 → 8.03 | 64% → 61% (5.4 → 4.9) |
| | shadows | 5.57 → 7.57 | 10.31 → 8.98 | 81% → 57% (8.4 → 5.1) |
| | gi | 5.80 → 7.74 | 11.71 → 9.49 | 82% → 59% (9.6 → 5.6) |
| | pathtraced medium | 10.61 → 11.14 | 13.52 → 11.21 | 66% → 45% (8.9 → 5.0) |
| | pathtraced ultra | 16.90 → 14.94 | 16.99 → 14.95 | 55% → 27% (9.4 → 4.0) |
| 3070 Ti 1440p still | shadows | 8.42 → 9.21 | 11.30 → 13.31 | 69% → 61% (7.8 → 8.1) |
| | pathtraced medium | 14.60 → 15.85 | 14.73 → 15.89 | 60% → 31% (8.9 → 4.9) |
| | pathtraced ultra | 23.01 → 26.23 | 23.09 → 26.25 | 47% → 19% (10.8 → 5.0) |
| 2060 1080p still | off | 13.75 → 13.90 | 13.92 → 13.91 | 41% → 20% (5.7 → 2.8) |
| | shadows | 15.67 → 16.21 | 19.60 → 16.22 | 65% → 18% (12.6 → 2.9) |
| | gi | 15.85 → 16.71 | 19.94 → 16.73 | 64% → 17% (12.8 → 2.9) |
| | pathtraced medium | 22.98 → 24.53 | 23.17 → 24.55 | 44% → 12% (10.2 → 3.0) |
| | pathtraced ultra | 34.31 → 38.89 | 34.33 → 38.91 | 21% → 8% (7.1 → 3.0) |
| 2060 1440p still | shadows | 19.99 → 20.45 | 20.01 → 20.47 | 39% → 15% (7.8 → 3.0) |
| | pathtraced ultra | 54.46 → 61.23 | 54.48 → 61.25 | 12% → 6% (6.4 → 3.4) |
| 3070 Ti 1080p live | shadows | 19.33 → 18.38 | 23.52 → 18.40 | 83% → 34% (19.5 → 6.2) |
| | pathtraced medium | 37.90 → 24.97 | 37.93 → 24.98 | 50% → 24% (19.0 → 6.0) |
| | pathtraced ultra | 48.20 → 38.60 | 48.21 → 38.61 | 40% → 16% (19.0 → 6.3) |
| 2060 1080p live | shadows | 55.36 → 30.17 | 55.39 → 30.27 | 36% → 21% (19.8 → 6.2) |
| | pathtraced medium | 61.79 → 37.41 | 61.83 → 37.64 | 31% → 16% (19.0 → 6.0) |
| | pathtraced ultra | 73.80 → 48.81 | 73.82 → 49.12 | 26% → 12% (19.0 → 6.0) |

- **The render thread:** ray tracing no longer costs it anything to speak of. With the base build each mode added 3 to
  7 ms of the render thread a frame on a still scene and 13 ms in play (render ms 19 against 6 with RT off); now the
  render ms with any mode is RT off's (2.8 to 3.4 on the 2060's runs, 5 to 6.3 on the 3070 Ti's). The frames that
  waited on the render thread (shadows and gi: 19.6 ms apart for 15.7 ms of GPU work on the 2060) now follow the GPU.
- **In play** (characters moving, the Pelican), the objects were 300 thousand triangles a frame skinned on the CPU and
  built into one structure each frame; now 160 to 210 draws a frame are skinned on the GPU and refitted, 6 to 9 built
  again, 150 to 170 kept: the 2060's GPU frame at 1080p went from 55 to 30 ms with shadows and from 74 to 49 ms
  path traced at ultra.
- **Still**, every object's structure is kept (0 skinned, 140 to 150 kept a frame). The GPU's frame is a little
  longer than the base build's where the remodelled level is traced in the map's place (`display.prism_rt_world`
  `auto`): on the 2060 at 1080p, measured in one run, shadows 19.2 ms against 18.3 with `stock`, path traced at ultra
  41.8 against 35.8 (its rays cross 282 thousand triangles where they crossed 33 thousand, and the pre-pass draws
  them). Traced Level: Game's gives that back, with the shadows of the map's flat shapes where the rocks are drawn
  round. With the sealed remodel (592 thousand far triangles at b30) the difference grows: on the 2060 at 1080p with
  the kit's settings, path traced at ultra 59.6 and 59.8 ms against 38.1 and 38.9 with `stock` (b30 still, two
  alternated runs), 70.3 against 50.2 in play.
- Memory: the entries' pool is at most 320 MB (128 MB on b30 still, about 250 in play); a frame's slot is 64 MB
  where it was 136 (three slots: 216 MB less).
- Vulkan validation (`HALO_VULKAN_VALIDATION=1`, shadows, gi, pathtraced, the cache off): no messages.

## Measured, uncapped, before the objects moved to the GPU (b30 at tick 1350, the game's camera; idle GPUs at full clocks)

The tables further down were taken with the game rendering at its 30 Hz tick (interpolation off, a fixed frame
time). That leaves the GPUs so lightly loaded that the drivers hold them near 900 MHz (P3 on the 2060, logged), so
every figure there is 2 to 2.5 times high and the 2060's are not "shared GPU" noise but mostly its low clock. These
are taken with `HALO_INTERPOLATION=true HALO_FRAME_TIME=0` (both GPUs at 1.8-1.9 GHz, P0, logged beside the
results in `rt_runs/review_uncap_*`), after the capture's cached copy of the mirror (below). Added GPU ms against
stock in the same run, 2 rounds' median; in brackets the whole game's frames a second (CPU included). Lower ms is
better, higher fps is better.

| GPU, size | stock | world AO | RT shadows | RT GI | PT low | PT medium | PT high | PT ultra |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| RTX 3070 Ti, 1080p | 1.53 (484) | +0.30 (389) | +2.59 (107) | +2.67 (105) | +2.89 (106) | +3.39 (103) | +4.59 (97) | +6.86 (94) |
| RTX 3070 Ti, 1440p | 2.24 (371) | +0.49 (302) | +2.47 (101) | +2.43 (102) | +4.92 (92) | +5.76 (88) | +7.91 (90) | +11.85 (66) |
| RTX 2060, 1080p | 3.08 (293) | +0.85 (230) | +2.15 (101) | +2.35 (96) | +7.14 (90) | +8.25 (81) | +11.68 (64) | +16.80 (48) |
| RTX 2060, 1440p | 4.35 (212) | +1.26 (165) | +3.49 (89) | +3.71 (88) | +12.73 (56) | +14.63 (50) | +20.26 (39) | +29.12 (29) |

Against the design's targets: the 3070 Ti is inside every one (GI 3 / 4.5 ms; `pathtraced` 9 / 14 ms, even at
ultra), the 2060 inside its GI targets (3.5 / 5.5 ms). Any RT mode held the game near 100 frames a second on this
machine's CPU however light the GPU's share: the objects were still skinned on the CPU each frame (now on the GPU and
kept: the section above). Before the cached copy the capture read the mirror's write-combined memory, and
RT frames came 45-47 ms apart at the 30 Hz tick (about 21 frames a second) against stock's 33.3 ms; the earlier
tables' "between" column showed it.

**The capture's reads** (then): a captured draw's vertices and indices were read from a copy of the mirror's segment
in the host's cached memory. Now nothing is read: the segments' writes are counted instead.

## Measured at the 30 Hz tick (b30, the game stopped at tick 1350, the game's camera; GPU ms a frame, `debug.gpu_stats`)

(GPUs held near 900 MHz by the light load: see above; kept for the record.)

Each state against stock measured just before it in the same run (lower is better). The GPUs were shared with other
work during these runs (Blender bakes and other game instances, logged beside the results), so the absolute times are
high and noisy; the deltas are the better guide, and a clean run should be taken before any of them is quoted as final.

| GPU, size | stock | world AO | RT shadows (medium) | RT GI (medium) | RT shadows (low, half res) |
| --- | --- | --- | --- | --- | --- |
| RTX 3070 Ti, 1080p | 2.09 | +0.64 | +2.60 (passes 1.88) | +2.64 (1.85) | +1.59 (0.64) |
| RTX 3070 Ti, 1440p | 3.7-4.7 | +0.98 | +3.85 (2.82) | +4.02 (3.03) | +2.25 (1.43) |
| RTX 2060, 1080p | 8.6-9.0 (shared) | +0.34 | +3.75 (4.96) | +4.65 (5.56) | +2.51 (3.30) |
| RTX 2060, 1440p | 8.2-10.6 (shared, 96% busy before) | +2.4 | +7.5 (6.25) | +9.6 (7.25) | +5.4 (3.68) |

"passes" is the ray tracing's own GPU time (its structures' builds, the probes, the trace and the resolve), from its
timestamps.

### `pathtraced` (b30 at tick 1350, the game's camera, no dynamic lights in view; added GPU ms against stock in the same run, 2 rounds' median; "passes" the ray tracing's own timestamps)

| GPU, size | stock | world AO | RT shadows | RT GI | PT low (checkerboard) | PT medium | PT high | PT ultra |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| RTX 3070 Ti, 1080p | 2.46 | +0.56 | +2.75 | +2.53 | +5.64 (5.97) | +7.34 (7.06) | +9.61 (9.62) | +14.44 (13.94) |
| RTX 3070 Ti, 1440p | 3.23 | +0.94 | +4.28 | +4.30 | +11.09 (10.76) | +11.34 (11.46) | +13.09 (12.89) | +13.67 (13.98) |
| RTX 2060, 1080p (shared) | 6.43 | +3.01 | +8.85 | +8.36 | +11.04 (12.80) | +11.49 (13.39) | +12.58 (15.13) | +16.32 (18.13) |
| RTX 2060, 1440p (shared, 84% busy before) | 4.98 | +4.59 | +7.15 | +9.62 | +17.18 (14.90) | +18.63 (14.45) | +26.36 (23.16) | +45.07 (34.15) |

Another process kept the 2060 busy throughout (30 to 84% before each run): its figures are upper bounds. On the
3070 Ti, medium at 1080p is within the design's 9 ms for `pathtraced` and 1440p within its 14 ms (medium 11.3,
ultra 13.7), though high at 1080p (9.6) and ultra at 1080p (14.4) are over. Low's checkerboard saves little at 1440p: the fixed passes (the object BLAS, the probes, three a-trous passes
over full-resolution half-float images) dominate, the next thing to cut. Memory: ten full-resolution RGBA16F images and
one RGBA32F (about 170 MB at 1080p, 300 MB at 1440p).

Mood gate (frame mean against stock, 15% allowed): b30 Chief -5.9%, Elites -1.1%; a50 at night with the flashlight,
first person +7.3%, Elites -9.3%; a10 0.0% (no sun indoors: the factor is 1, the a10 window leak of `shadows` is gone);
c10 -0.7% to +1.0%. The p10 check fails where the flashlight's traced shadows fall (a50: they are the added light's,
outside the factor view's mask) and under the b30 Pelican. Vulkan validation: no messages in any capture. Off: 46 of
46 frames identical to the base build at b30, with world AO on too, and with `HALO_VULKAN_NO_RT=1`.
