# CLAUDE.md

A small 3D engine in C11 on Vulkan 1.1, built for fun and learning. `README.md` is the main
documentation: features, options, controls, source layout, conventions, and a "How X works"
section per technique. Read it before changing a subsystem.

## Build and test

```bash
cmake -S . -B build && cmake --build build                    # Debug: validation layers on
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release && cmake --build build-rel
CC=clang cmake -S . -B build-clang && cmake --build build-clang
(cd build && ctest)                                          # unit tests (tests/)
```

- Keep every build free of warnings, with GCC and Clang (`-Wall -Wextra -Wpedantic -Wshadow`).
- Shaders are found by a glob: after adding one, re-run the `cmake -S . -B build` configure step.
- Android: `cd android && ANDROID_HOME=... ./gradlew assembleRelease lintRelease` (needs the
  NDK and CMake versions named in `android/app/build.gradle.kts`). CI (`.github/workflows/build.yml`)
  builds desktop with GCC and Clang and the APK, all with `-Werror`, and runs the tests.
- Unit tests cover CPU-side code only (`tests/animation_test.c`: keyframes, poses, bounds, layers,
  blending, gait measurement, the play-mode character, collision, foot IK, light clusters, the
  texture cache, adaptive resolution, the navigation grid, A* and NPC steering, effect files, the built-in flipbooks, scene files,
  entity transforms, the menu's layout, the gyroscope's axes and ASTC's packing, partitions, weight grids and decoder).
  Add tests there for new CPU-side math.

## Running without a display

`tools/headless_run.sh OUT.png SECONDS [engine options]` starts the engine on Xvfb, then saves a
screenshot and prints the window title and log. With no GPU, Mesa's lavapipe (software Vulkan)
works, slowly: the demo runs at about 8 fps.

- **Validation**: pass `--validation`, then check the log for `VUID` or `[error]` lines. A
  feature isn't done until the demo, Sponza, an animated model and a window resize are all
  clean.
- **Window title**: shows fps, GPU ms per frame, primitives drawn out of queued, lights sent to
  the GPU, and the auto exposure correction in EV. `--stats` draws more over the picture: GPU
  ms per pass, the quality preset, the render and shadow map sizes. lavapipe's GPU times are
  CPU times, so only compare them with each other.
- **lavapipe quirk**: `textureSize(sampler2DArray, lod)` returns mip 0's size whatever the
  lod; compute a mip's size from `textureSize(s, 0) >> lod` instead.
- **Resizing**: `xdotool windowsize $W 641 359` (try odd sizes and `1 1`). The log prints
  "Swapchain recreated".
- **Keys**: GLFW ignores `xdotool key --window`. Use `xdotool windowfocus --sync $W`, then
  `keydown n` and `keyup n`.
- **Test models**: `tools/fetch_sample_models.sh [--sponza] [--hdri]` downloads Khronos sample
  models into `assets/models/` (gitignored, like `assets/environments/`). Never commit downloaded
  assets. The one exception is models we make ourselves, small and deterministic, kept next to
  the scene that uses them (`scenes/chess/` and `scenes/chess_blender/`, made by
  `tools/chess/make_chess.py` with Forma and `tools/chess/make_chess_blender.py` with Blender;
  `scenes/playground/` by `tools/playground/make_playground.py` with Blender).
  The APK packs those named in `android/bundled_models.txt`: only add models whose license
  allows redistribution (CC0, CC BY), and credit them in the README's "Models in the APK". It
  also packs the scenes in `android/bundled_scenes.txt` with their folders, keeping the
  repository's layout (`assets/models/`, `scenes/`) so a scene's relative paths work there.
- **Switching models**: several model paths on the command line; M cycles (the demo scene
  first). Test a change to scene setup by switching through models under `--validation`:
  `app_show_model` unloads and reloads everything that depends on the model.
- **Sponza view**: `--camera -9,1.6,-0.3,95,8 --sun -0.5,1,0.15`. `--camera` takes degrees, with
  yaw 0 looking down −Z: to face a target, yaw = atan2(dx, −dz).

## Checking changes

- **Refactors must not change pixels.** Render before and after, then compare:
  `compare -metric AE before.png after.png null:` (ImageMagick) should report 0. Use Sponza or a
  loaded model with `--no-auto-exposure` and a fixed `--camera`. The demo scene moves with time,
  so it can't be compared pixel for pixel. This check has caught real bugs.
- **Visual changes**: save before/after crops side by side and look at them. A "fixed" artifact
  is only fixed once you've seen it gone.
- **Mutation-test unit tests**: break the code they cover and confirm they fail.

## Invariants that are easy to break

- **Vulkan 1.1 only** (for older Android devices): no 1.2/1.3 features or extensions such as
  dynamic rendering, synchronization2 or dynamic cull mode. The instance requests 1.1, so the
  validation layers report anything newer. Draw passes use `render_pass.c` (attachments keep one
  layout; the explicit barriers do every transition), and mesh pipelines pick a face variant per
  draw (`pipeline_face_variant`). A new render target needs a render pass and framebuffers.
  No optional device features either (`independentBlend`, for one, is missing on some phones):
  the validation layers report a pipeline that needs one.
- **Transparency**: blended materials go through weighted blended OIT (`oit.c`,
  `mesh_oit.frag`) on medium and high, and are sorted in the lighting pass on low or with
  `--no-oit`. Both fragment shaders include `mesh.glsl`, where shading changes go. Pixel checks
  of scenes with transparency (the demo, AlphaBlendModeTest) should look at both modes.
- **Shared GPU structs**: `SceneData` (std140, vec4 and mat4 members only) and `GpuLight`
  (std430) exist in both C (`renderer.h`) and GLSL (`scene.glsl`), `MaterialData` in
  `model.c` and `material.glsl`. Change both together.
- **Sixteen samplers**: a mesh's fragment shader sees set 0's images (9) and the material's
  textures (7): exactly the 16 that `maxPerStageDescriptorSamplers` guarantees and some phones
  stop at. A `_Static_assert` in `renderer.c` checks it, but lavapipe and the validation layers
  won't: a new texture in either set means packing or removing another (the loader packs the
  material extensions' maps, `pack_textures`).
- **Shader variants**: the lighting pass's mesh pipelines are specialized per draw
  (`mesh_pipeline`, `MESH_VARIANT_*`): `MATERIAL_EXTENSIONS`, `LIGHT_PROBES` and
  `LIGHT_SHADOWS` compile features out of `mesh.glsl` where a draw or frame doesn't use them,
  because a phone reserves registers for a shader's heaviest path. New feature code that most
  surfaces skip goes behind one of these (or a new one), and with it off the shader must give
  exactly what it gives with the feature unused: test a change on a plain model and on an
  extensions model (ClearCoatTest, SheenChair, TextureTransformMultiTest, IridescenceLamp,
  AnisotropyBarnLamp).
- **Pipelines** (`pipeline.c`): every pipeline is made there, through the pipeline cache, with a
  recipe kept for hot reload, which swaps a `Pipeline`'s handles in place: a `Pipeline` must not
  be copied or moved once made, and nothing may keep a `VkPipeline` across frames. Test shader
  hot reload by editing a shader while the engine runs and rebuilding: the log says "Shaders
  reloaded", and undoing the edit must give the first picture back exactly. The lean mesh
  variants are made on a worker thread (`pipeline_create_async`): `handle` stays null until
  `pipeline_poll` (once a frame) adopts it, and draws use `MESH_VARIANT_ALL` meanwhile. Only the
  main thread writes a `Pipeline` or logs; the worker only reads its recipe. Check threading
  changes with a `-fsanitize=thread` GCC build (clang's runtime isn't installed here); the
  validation layer's own reports at start-up are noise, only those through `pipeline.c` count.
- **Descriptor pools**: a new descriptor binding also needs room in its pool (`create_descriptors`
  in `renderer.c`, `postfx_create`, the model's material pool). Desktop drivers and the
  validation layers don't enforce pool sizes, but phone drivers do
  (`VK_ERROR_OUT_OF_POOL_MEMORY`), so count by hand: each type's total over every set allocated.
  Counts that go with an array use `ARRAY_COUNT` (`core/array.h`), never a typed number.
- **Descriptor writes**: one `VkWriteDescriptorSet` per binding. A write whose
  `descriptorCount` spills into the next bindings is legal, but the Adreno 618 only filled the
  first (it caused the black sky on Android).
- **Shaders on phones**: what full-screen passes cost is mostly texture reads, so prefer
  `textureGather` for neighbourhoods. Don't index constant arrays with a variable (compute the
  value instead). `mediump` is fine for colours and luma, never for positions, texture
  coordinates or tiny values like GGX's alpha². Desktop ignores `mediump`, so pixel checks
  can't catch a precision problem: think it through.
- **Frames in flight (2)**: per-frame resources are duplicated and guarded by `_Static_assert`s.
  Screen-sized targets and the auto exposure buffers are shared between frames, so each pass's
  first barrier must wait for the previous frame's reads of them.
- **Frame flow**: `renderer_draw_model` and `renderer_draw_light` only queue. `renderer_end_frame`
  resolves the queue into `FrameDraw`s, which the shadow, prepass and lighting passes all share,
  then records every pass.
- **Demo scene**: it is only created and drawn when no model or scene file is loaded.
  Everything that depends on the model (camera, lighting, sky, floor) is set in `scene_load`
  (`app.c`), which runs again on each switch; one-off setup goes in `app_init`.
- **Scene files** (`.scene`, `entity.c`, `world.c`): an entry in M's cycle like a model,
  fitted by its entities' bounds (`loaded` in `scene_load`: a model or a scene). A scene can
  name a level and a character (`level`, `character`, `spawn`, `character_height`, `play`):
  the character becomes `app->model` (`has_model` and `has_scene` both true), and the scene's
  level replaces `--level`'s while it's shown (`level_from_scene`, `unload_level`); paths go
  through `scene_resolve_path`, which folds `..` (Android's asset manager doesn't). Parsing and transforms are CPU-only and unit-tested. A `Model` in a
  `World` never moves (TAA matches draws by its address): reload frees slots and reuses them.
  Check scene changes with `scenes/courtyard.scene` (it needs `tools/fetch_sample_models.sh`)
  under `--validation`, editing it while it runs and switching with M. `scenes/chess.scene`
  (about 40 entities, one model shared by many) runs as committed. Its models and the scene file
  are made by `tools/chess/make_chess.py` (Forma through npx, Node.js; `--scene` rewrites the
  scene): change the script, not the generated files, and commit what it remakes.
  `scenes/chess_blender.scene` is the same scene with the set modelled by
  `tools/chess/make_chess_blender.py` (run with `blender -b --factory-startup --python ...`,
  options after `--`), which imports `make_chess.py`'s design: a change to a piece's profile
  goes in `make_chess.py` and both scripts are rerun. Blender's output varies from run to run
  unless `finish` and `canonical_order` fix it: regenerate twice and `cmp` the files after
  touching them. Blender isn't installed here: download it from download.blender.org (allowed)
  into the scratchpad.
- **Levels** (`--level`, `collision.c`): loaded by `scene_load` (`--level`'s once, a scene's
  each time it's shown), drawn only with a loaded model or the scene that named it (not the
  demo: `level_shown`). In a level, `scene_load` scales the model (`Character.scale`, the gaits'
  speeds, `model_height`/`model_size`) and the lighting fits the level's bounds instead of the
  model's. Without `--level` nothing changes: pixel checks don't use one. Collision code is
  CPU-only and unit-tested in `tests/animation_test.c`; check it in the app with Sponza as the
  level and the Fox (`--character-height 0.6 --play`), holding keys with xdotool. Foot IK
  (`place_feet`) runs only in a level and must leave flat ground pixel-identical (compare with
  `--no-foot-ik`); check it on steps with a hand-written level and `--spawn X,Y,Z,HEADING`.
  What a level's animations move becomes moving bodies (`CollisionBody`, `animate_level`):
  test them in `scenes/playground.scene` (a slider, a lift, a turntable; it needs the Fox from
  `tools/fetch_sample_models.sh`), whose level is made by `tools/playground/make_playground.py`
  (Blender, as for the chess set: change the script, regenerate twice and `cmp`). Check level
  changes by switching with M between the playground, a model with `--level` and the demo. Play mode isn't deterministic (the character's clocks run on real time,
  whatever `--anim-speed`), so pixel checks of a level run without `--play`. Jumps, platforms
  and the action clips are unit-tested (`test_jumping`); RobotExpressive has a Jump clip, and
  `--clips` maps other clips to actions.
- **NPCs** (`navigation.c`, `npc.c`, `spawn_npcs`/`update_npcs` in `app.c`): copies of the
  character (`npcs` in a scene, `--npcs`) that wander a level, only in a level with a character
  that has gaits. The navigation grid is built from the level's static collision mesh when the
  scene loads (the log's "Navigation:" line gives its size and time; keep it well under a second
  in a release build, as phones are slower) and freed in `scene_unload`. Grid building, A*,
  string pulling and the steering are CPU-only and unit-tested (`test_navigation`): a change to
  how floors or links are found should keep "links consistent" and the islands there. NPCs run
  on real time like play mode, so the playground (`npcs = 4`) can't be compared pixel for
  pixel: pass `--npcs 0` for pixel checks of it. Check NPC changes in `scenes/playground.scene`
  under `--validation`, switching with M, and look at screenshots over a few seconds (N, then
  E to rise above them).
- **Quality presets** (`app.c`): desktop starts on high, Android on low. High is the reference
  look: pixel checks run there (it's the default). Presets only turn things off or down; changing
  one waits for the GPU and recreates targets, so anything sized by the render scale or the
  shadow map size must be rebuilt by `renderer_set_render_scale` / `renderer_set_shadow_quality`
  / `renderer_set_light_shadow_size` / `renderer_set_bloom_scale`. With a render scale below 1
  (and no TAA) FXAA runs at the render size into `postfx.aa` before the final pass scales up:
  check medium, not only high. Adaptive resolution (`--target-fps`, on by default on Android only)
  changes the render scale while running, so pixel checks must run without it.
- **Light clusters** (`light_clusters.c`): fragments, the fog's steps and particles only see
  the lights of their cluster, and the lists keep light order, so the picture is the same as
  looping over every light: check that by swapping the cluster loop in `mesh.glsl` for one over
  all `scene.light_info.x` lights and comparing (with `--lights 400` on Sponza, frozen by
  passing 0 for `t` in `draw_swarm`). The light buffer is the lights, then the clusters
  (`LIGHT_BUFFER_SIZE`, `LightBuffer` in `scene.glsl`); `CLUSTER_*` exist in both C and GLSL.
  Clustering is CPU math: its unit tests are in `tests/animation_test.c`.
- **Occlusion culling** (`occlusion.c`): every draw of the prepass, the lighting pass, OIT and
  transmission is an indirect draw whose instance count `occlusion_cull.comp` sets, in two
  phases (last frame's depth with last frame's unjittered camera, then this frame's prepass
  depth for what the first dropped), so the picture must stay exactly the same as with
  `--no-occlusion-culling`: compare them (Sponza, and a view of something half behind a wall).
  A new pass that draws the camera's view uses the FINAL commands through `draw_queue_pass`;
  shadows and probes draw everything. Anything that changes the prepass's depth, the boxes
  (`FrameDraw` bounds) or the draws' order must keep the commands in step: `--stats` shows the
  count culled. The prepass's depth stays in its read-only layout between frames, as the
  first phase reads it.
- **Light shadows**: point and spot lights share 16 layers of one depth array (`LOCAL_SHADOW_*`
  in `shadows.h`; a point light takes 6), handed out each frame by `assign_local_shadows`. Their
  matrices are in `SceneData`, and `GpuLight.shadow.x` is a light's first layer or −1. They use
  the sun's render pass and pipelines. Test scenes with no point or spot lights must stay
  pixel-identical; a test with one needs a scene where something stands between it and a
  surface (the Lamp's stand, or a few boxes around a light in a hand-written glTF). Layers
  are kept between frames while their fingerprint (the view, the casters and where they are,
  `layer_signature`) doesn't change, and so are the sun's cascades (`shadow_record`):
  anything new that changes what a layer or cascade draws must go in the fingerprint, or
  force a redraw (as skinned casters do, `FrameDraw.deformed`, and texture swaps,
  `shadow_map_forget`). Compare with `--no-shadow-cache` (must be identical), and check the
  drawn counts in `--stats` (cascades and lights, 0 on the still chess scene).
- **Fog** (`fog.c`): off unless `--fog` or F, so pixel checks run without it and stay
  comparable. It marches the depth buffer at half resolution (medium: a quarter, and without
  the point and spot lights' shadows) and composites at the end of the
  lighting pass, so anything that changes the depth buffer or the lighting pass's last draws
  should also be checked with `--fog 1.5` on Sponza (shafts with `--sun 1,0.7,0.1`).
  Height fog and noise (`--fog-height`, `--fog-noise`, `fog_density` in `fog.comp`) must leave
  plain fog pixel-identical when off; the noise drifts with time, so compare with `--fog-wind 0`.
- **Texture compression** (`texture_compress.c`, `texture_encode.comp`): a loaded model's
  textures are block-compressed by default (BC on desktop and lavapipe; on phones ASTC if the
  GPU has it, else ETC2, and EAC RG11 for normal maps either way), so its pixels depend on the
  encoder. It is deterministic, so pixel checks still work; a change to texture loading or the
  encoder should also be compared with `--no-texture-compression`, which must match the old
  RGBA8 path exactly, and a change to the shared parts of the encoder must leave BC's pixels
  identical. lavapipe can't sample ETC2 or ASTC: to test the ETC2 encoder, dump its blocks and
  decode them on the CPU; for ASTC, `--astc-check` does it (encodes each texture to ASTC too,
  decodes it with `astc.c` and logs the PSNR; a layout bug shows as noise, around 10 dB). Try
  `--astc-block 4`, `5`, `6` and `8`, and a model with alpha (Sponza's leaves). ASTC's packing,
  partitions, weight grids and decoder are unit-tested against the specification's tables. The
  shader reads what stored values mean, the partition patterns and the grids' least-squares
  matrices from tables made by `astc.c` (`astc_tables_create`), but repeats its trit/quint
  packing and infill (`pack_trits`, `infill_sum`), so change both together; the modes each
  block tries are listed in `k_astc_candidates` (which the cache key hashes). The encoder's
  shared memory per workgroup follows `maxComputeSharedMemorySize` (`group_height`): keep a
  new per-block array inside it. Compressed normal maps read blue as 0 and
  `surface.glsl` rebuilds z from x and y. The demo's procedural textures stay RGBA8. The
  encoder indexes no local or constant array with a variable (the Adreno 618 lost the device
  loading a model with the first version, most likely there): keep it that way. If a run dies while compressing, the next one turns
  compression off (`texture_compression_guard_open`; the marker is in the cache folder,
  `~/.cache/engine` on desktop). Compressed textures are cached there too
  (`texture_cache.c`, keyed by the image files and the encoder's hash): a second run reads them
  back instead of encoding, which must give the same pixels, so a change to the cache should
  be checked with an empty cache, a full one and `--no-texture-cache`. Images are decoded on
  worker threads (`image_decoder.c`), which must not log. A model's textures are drawn RGBA8
  at first and compressed in the background (`Texture.job`, `texture_job_step`, called by
  `renderer_end_frame` for the drawn models' textures): take screenshots after the log says
  "Textures: N compressed in the background" (the probes wait for it before baking), and the
  picture must match `--no-background-textures` exactly. A swap rewrites the spare material
  set (`Material.spare`, `model_texture_replaced`): anything else that keeps what a texture
  showed (like the shadow layer cache, forgotten on a swap) must be told.
- **Light probes** (`probes.c`): on for loaded models on medium and high. They bake over a
  few dozen frames after a model loads, and the shading only switches to them once the bake
  is complete, so a screenshot taken before the log says "Light probes: N baked" shows the
  environment's lighting: give Sponza about 110 s on lavapipe, small models 45 s. The bake is
  deterministic (freeze animations with `--anim-speed 0`), so pixel checks work with probes.
  Each frame has two set 0s, the scene set and the probe bake set (its own `SceneData` and
  shadow map): a new set 0 binding goes in both (`write_scene_image`), and the pool counts
  both. The bake draws with `probe.frag` = `mesh.glsl` with `PROBE` defined: shading changes
  that read screen-space or per-frame data (SSAO, the lights) must stay out of that path.
  The bake's alpha is the fragment's distance from the probe (sky and back faces are coded in
  it, see `probe_sh.comp`), which feeds each probe's distance map for the visibility weight:
  test leaks with a closed room (thin wall, roof, no door) beside a sunlit yard, which must
  come out black; the `PROBE_VIS_*` layout exists in both `probes.h` and `probe_grid.glsl`.
- **Transmission** (`transmission.c`): transmissive materials (`Material.transmissive`) stay
  out of the prepass, shadows, probes and OIT (`material_is_solid`), and are drawn after the
  lighting pass over a copy of its picture, only when one is in view. Pixel checks of scenes
  with transmission (the Lamp's shade) change with the lighting pass's last draws too.
  Khronos test models for the material extensions are in `fetch_sample_models.sh`'s default
  list.
- **Particles** (`particles.c`): systems are simulated in compute after SSAO and drawn after
  the blended primitives, into the OIT targets (the OIT pass runs whenever one is queued) or,
  without OIT, unsorted in the lighting pass. Their buffers are shared by the frames in flight
  (the barriers in `particles_simulate`). They light themselves with `volume_light.glsl`,
  shared with `fog.comp`, and `probe_grid.glsl`, shared with `mesh.glsl`: changes there reach
  all three. The demo scene has smoke and sparks; loaded models have none unless `--smoke`, so
  pixel checks are unaffected. The fragment shader samples depth while it is the read-only
  depth attachment: no pass that draws particles may write depth. Each system's set 2 also
  binds its flipbook (a white texel without one): 11 fragment samplers. Effect files
  (`--effect`, `effect.c`, examples in `effects/`) reload when saved; check a change to them
  or the flipbooks (`flipbook.c`) with `effects/campfire.effect` on the demo, `--no-oit` too.
  Particle simulation runs on real time, so particle pictures can't be compared pixel for
  pixel: look at them.
- **TAA** (`taa.c`): off unless `--taa` or T, and no preset turns it on, so pixel checks run
  without it. The jitter is only in `scene.view_proj` (`scene.proj`, culling and the resolve's
  reprojection don't have it); while it's on, postfx reads `taa.resolved` instead of the HDR
  target, and FXAA is skipped. Its two history images are shared by the frames in flight. With
  it (or SSR) on, the prepass uses `mesh_velocity.vert`/`prepass_extra.frag` and also writes
  motion vectors and SSR's targets: its `gl_Position` must stay computed exactly like
  `mesh.vert`'s, and shading changes to the prepass go in `prepass.glsl`. Last frame's draws
  are matched by model and order (`match_previous_draw`; `model_destroy` forgets them, as a new
  model can get the old one's address), and skinned meshes read last frame's posed vertices from
  the other frame in flight's buffer (guarded in `record_skinning` and `skinning_begin`). Check
  changes on the demo (moving cubes) and an animated model as well as a still Sponza; to see the
  vectors, write `abs(motion) * 200` as the colour in `taa.comp` (static things must be black).
  With a render scale below 1 it upscales: its images and everything after it (postfx) are at
  `r->post_extent`, the window's size, not `render_extent`, so a postfx shader that reads a
  render-sized target (depth, SSAO) must scale its coordinates. Material textures are read
  through `material_texture` (`surface.glsl`), which adds the upscaling's mip bias
  (`scene.ao.w`, 0 otherwise). Check upscaling on Sponza with `--render-scale 0.5 --taa`
  against a full-size render (RMSE and crops).
- **SSR** (`ssr.c`, `ssr.comp`): off unless `--ssr` or R, and no preset turns it on, so pixel
  checks run without it. It runs after the lighting pass (and transmission) and before TAA;
  the steps after it read `ssr.result` instead of the HDR target. It replaces the environment
  reflection the lighting pass added, which `prepass_extra.frag` works out again (with the
  normal-mapped normal, the probes' specular occlusion, the material's occlusion): a change to
  how `mesh.glsl` reflects the environment goes there too. Check it on MetalRoughSpheres (the
  spheres reflect each other) and Sponza (the gold on the banners), and switch models with it
  on under `--validation`. It builds its own mip chains first (`hiz`: nearest and farthest
  depth, RGBA32F because RG32F storage needs an optional feature; `blur`: the picture), both
  shared by the frames in flight. To see how many strides the march takes, write a colour per
  band of its step count instead of the result (Sponza's view: mostly under 32).
- **Overlay**: `postfx_record` leaves the final render pass open; the renderer draws the overlay
  and ends it. Anything else drawn over the picture goes there too.
- **Scene editor** (F2, `update_editor` in `app.c`, `scene_edit.c`): desktop only, over a
  scene file. Its arithmetic (picking, dragging into a parent's space, rewriting the file's
  text) is unit-tested; saving must leave every line it didn't move byte-identical. Check it
  with xdotool on a copy of `scenes/chess_blender.scene` with absolute model paths, or beside
  it in `scenes/` and deleted afterwards (the picker can only name a command-line model from
  a scene path that's relative too); never save over the committed scenes in a test: F2, `mousedown 1`, `mousemove_relative`, `mouseup 1`,
  Ctrl+S, then diff the copy; also Insert (the model picker), Ctrl+D on something with
  children, Delete, Ctrl+Z, G, Ctrl+wheel (`xdotool click 4` with Ctrl held). Hold keys and
  buttons a second or more: at lavapipe's frame rate a quicker press can fall between two
  polls. Entities remember their file section (`Entity.source`) and added ones come after the
  file's in the list, which saving relies on (`scene_edit_text` refuses otherwise). Esc closes it before it quits (`main.c` tells the window layer
  it's open, so Ctrl doesn't fly the camera down during Ctrl+S).
- **Menu** (`menu.c`, `update_menu` in `app.c`): drawn by the overlay; while it's open the app
  hands the frame a quiet `Controls` (only `open_path` kept), so nothing behind it reacts. Esc
  and back close it before they quit (`main.c`, `window_android.c`). Check it on desktop with
  Tab, the arrows, Enter and clicks under `--validation`, at a small window size too.
- **Exposure calibration**: the auto exposure key is calibrated on the demo scene, which should
  read about 0 EV in the title (Sponza: about +5 with light probes, +1.5 with `--no-probes`).
  Recheck after changing how bright things are.
- **Matrices**: column-major. Use `MAT4_AT(m, row, col)`. The projection flips Y, and front faces
  are counter-clockwise.

- **Platforms**: `app.c` (scene, animation, a frame) is shared. Platform code sits behind
  `platform/window.h`: `window_glfw.c` on desktop, `window_android.c` and `android_main.c` on
  Android. New input goes into `Controls`, not straight into GLFW calls from the app.
- **Java (Android)**: `EngineActivity.java` only does what native code can't: the file
  picker, files opened with the engine (intents), the back gesture while the menu is open
  (`OnBackInvokedCallback`, Android 13+) and the display's rotation. Native code calls it
  through JNI (`call_activity`); it calls back into `nativeFileOpened` and `nativeBack`, which
  are registered with `RegisterNatives` and run on Java's threads, so they only set state under
  a mutex and wake the looper. A file that starts the app waits in Java until `nativeReady`.
  Keep the Java side that small. Gyroscope look uses the NDK's sensor API on the looper
  (`LOOPER_ID_USER`), only while it's on and the app is on screen.
- **Surface loss (Android)**: the surface and swapchain can disappear at any time
  (`renderer_release_surface`), and `renderer_begin_frame` returns false until one comes back.
  Everything else must survive that.
- **Pre-rotation (Android)**: `scene.view_proj` includes the screen's rotation, `scene.proj`
  doesn't. A shader that goes from pixel coordinates back to camera space (or the other way)
  must use `image_to_camera_ndc` / `camera_to_image_ndc` from `scene.glsl`. Desktop never
  rotates, so test it with a hack that fakes `ROTATE_90` in `swapchain.c` and a portrait window
  (never commit it), and compare the image turned upright with an unrotated render.
- **Android can't be run here**: there's no device or emulator. Check it builds with zero
  warnings and lint is clean, and ask the user to try changes that touch the lifecycle, touch
  input, intents, back, sensors or rotation on their phone. Without a computer, the user gets errors from the error
  screen or `Download/engine-log.txt`; crash offsets resolve with `llvm-addr2line` on the
  `libengine-symbols` artifact of the same CI run. `error_screen.c` and `crash_report.c` are
  plain C/POSIX: test changes to them on desktop with a small harness.

## Style

- C11 with no dependencies beyond Vulkan, GLFW and the single-header libraries in `third_party/`.
- Comments explain why and what a technique does, for someone learning graphics. The README's
  "How X works" sections are written the same way.
- When a feature is added or changed, update the README: the "Current state" list, the options
  table, the frame steps, the matching "How X works" section, and "Ideas for next steps".
- Fatal Vulkan errors log and exit (`VK_CHECK`). Recoverable cases are handled explicitly.
