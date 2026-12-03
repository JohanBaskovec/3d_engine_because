# engine

A small 3D engine written in C11 on top of Vulkan 1.3, built for fun and learning.

Current state:

- Physically based shading (PBR) with the glTF metallic-roughness model: base color,
  metallic-roughness, normal, occlusion and emissive maps
- Loads glTF 2.0 models (`.gltf` and `.glb`): the node hierarchy, all material textures and
  factors, alpha masking and blending, and double-sided materials
- Mipmapped, anisotropically filtered textures, with mipmaps generated on the GPU
- Free-flying camera
- Image-based lighting from HDR environment panoramas (or a procedural sky), with a skybox:
  diffuse light and roughness-dependent reflections from every direction
- A directional sun with cascaded shadow maps (soft-edged, stable while the camera moves,
  alpha-masked materials cast cut-out shadows)
- Tone mapping
- A built-in demo scene for when no model is given: a tiled floor, spinning cubes, and a grid of
  spheres showing how metallic and roughness change a material

## Building

Requirements:

- A C11 compiler (GCC, Clang or MSVC)
- CMake ≥ 3.20
- Vulkan 1.3 headers and loader, plus `glslc` or `glslangValidator` (both ship with the
  [LunarG Vulkan SDK](https://vulkan.lunarg.com/))
- GLFW 3.3+
- A GPU driver with Vulkan 1.3 support (validation layers are optional, but very useful)

On Ubuntu/Debian:

```bash
sudo apt install build-essential cmake libvulkan-dev glslc vulkan-validationlayers libglfw3-dev
```

On Fedora:

```bash
sudo dnf install gcc cmake vulkan-loader-devel vulkan-headers glslc vulkan-validation-layers glfw-devel
```

On macOS, install the Vulkan SDK (it includes MoltenVK) and `brew install glfw cmake`.
On Windows, install the Vulkan SDK and get GLFW through vcpkg (`vcpkg install glfw3`).

Then:

```bash
cmake -S . -B build
cmake --build build
./build/engine                       # demo scene
```

To try real models, fetch some from the Khronos sample-asset repository (they are saved to
`assets/models/`, which git ignores):

```bash
./tools/fetch_sample_models.sh            # small models, including PBR test models
./tools/fetch_sample_models.sh --sponza   # also the Sponza atrium (~50 MB)
./tools/fetch_sample_models.sh --hdri     # also HDR environments (~45 MB)
./build/engine assets/models/DamagedHelmet.glb
./build/engine assets/models/Sponza/Sponza.gltf --camera -9,1.6,-0.3,95,8 --sun -0.5,1,0.15
./build/engine --env assets/environments/helipad.hdr assets/models/DamagedHelmet.glb
```

The environments come from Khronos'
[glTF-Sample-Environments](https://github.com/KhronosGroup/glTF-Sample-Environments). Each has
its own license, and several allow non-commercial use only. Any equirectangular
(latitude/longitude) Radiance `.hdr` file works, such as those from Poly Haven.

When a model is loaded, the camera starts out framing the whole thing, and movement speed
and clip planes are scaled to its size.

The default build type is `Debug`, which turns on Vulkan validation layers. For an optimized
build use `-DCMAKE_BUILD_TYPE=Release`.

### Command-line options

| Option            | Meaning                                              |
|-------------------|------------------------------------------------------|
| `--validation`    | Enable validation layers (default in Debug builds)   |
| `--no-validation` | Disable them                                         |
| `--frames N`      | Exit after N frames (handy for smoke tests)          |
| `--camera X,Y,Z,YAW,PITCH` | Start the camera here (degrees; yaw 0 looks down −Z) |
| `--env FILE.hdr`  | Light the scene with an HDR panorama instead of the procedural sky |
| `--exposure X`    | Brightness multiplier before tone mapping (default 1) |
| `--sun-intensity X` | Directional sun strength (default 3.5, or 0 with `--env`) |
| `--env-intensity X` | Environment light strength (default 1)           |
| `--sun X,Y,Z`     | Direction towards the sun (default 0.4,1,0.6)        |
| `--shadow-distance X` | How far from the camera shadows reach (default: fitted to the scene; 0 = off) |
| `--show-cascades` | Tint each shadow cascade (debug view)                |

### Controls

| Input                  | Action                      |
|------------------------|-----------------------------|
| Hold right mouse       | Look around                 |
| W / A / S / D          | Move forward / left / back / right |
| Space or E / Ctrl or Q | Move up / down              |
| Shift                  | Move 4× faster              |
| Mouse wheel            | Change movement speed (shown in the title bar) |
| Esc                    | Quit                        |

## Layout

```
shaders/            GLSL, compiled to SPIR-V by CMake into build/shaders/
src/main.c          The "game": command line, demo scene or model, main loop
src/core/           Logging, fatal-error helpers (VK_CHECK), file I/O
src/math/vmath.h    Header-only vectors and matrices
src/platform/       Window, keyboard and mouse input (GLFW)
src/scene/
  fly_camera        Free-flying camera controller
src/render/
  gpu_context       Instance, validation, device selection, queues
  gpu_resources     Buffers, images, memory allocation, staging uploads
  swapchain         Swapchain images and depth buffer, recreated on resize
  pipeline          Graphics pipeline builder (dynamic rendering, no render passes)
  texture           Texture upload, GPU mipmap generation, procedural textures
  environment       HDR panorama loading, compute-shader baking of the lighting maps
  shadows           Cascade fitting, shadow map resources and the shadow pass
  model             Vertex format, materials, Model and ModelBuilder
  geometry          Procedural shapes (cube, plane, sphere), normal and tangent generation
  gltf_loader       glTF 2.0 -> Model, via cgltf
  renderer          Frame loop, synchronization, samplers, draw calls
third_party/        cgltf and stb_image (single-header libraries)
tools/              Helper scripts
```

## How models work

Everything the renderer draws is a `Model`:

- **One vertex buffer and one index buffer** for all of the model's geometry.
- **Primitives**: ranges of the index buffer, each drawn with one material.
- **Draws**: a primitive plus a transform. A glTF node that uses a mesh becomes one draw per
  primitive of that mesh, with the node's world transform baked in.
- **Materials**: a descriptor set (set 1) holding five textures (base color,
  metallic-roughness, normal, occlusion, emissive) and a small uniform buffer with the matching
  factors and the alpha cutoff, plus the alpha mode and double-sidedness. A missing texture is
  replaced by a neutral default (white, or a flat normal map), so the shader never needs
  special cases. Cull mode and
  front face are dynamic state, so one pipeline handles both single- and double-sided materials,
  and mirrored transforms too.
- **Textures** owned by the model.

Models are put together on the CPU with a `ModelBuilder` (`add_texture`, `add_material`,
`add_primitive`, `add_draw`), then uploaded in one go with `model_builder_finish`. The glTF
loader and the procedural shapes both go through the builder.

`renderer_draw_model(r, model, transform)` draws opaque and alpha-masked primitives first,
then the alpha-blended ones with depth writes turned off. Blended primitives aren't sorted yet,
so overlapping transparent surfaces can come out in the wrong order.

## Conventions

- Right-handed world space, +Y up, the camera looks down −Z.
- Matrices are column-major (`m[col * 4 + row]`), the same layout as GLSL, and vectors are
  column vectors (`M * v`).
- The projection targets Vulkan clip space: depth runs from 0 to 1, and Y is flipped in the
  projection matrix so +Y points up on screen. Front faces wind counter-clockwise.
- Fatal errors (failed Vulkan calls and the like) log and exit. Recoverable cases, such as an
  out-of-date swapchain, are handled explicitly.

## How a frame works

1. Wait on the frame's fence, so the GPU is done with this frame's command buffer and uniform buffer.
2. Acquire a swapchain image. If the swapchain is out of date, recreate it and skip this frame.
3. `renderer_draw_model` calls only queue the model and its transform: the shadow pass needs
   every caster before the main pass can start.
4. In `renderer_end_frame`, fit the shadow cascades to the view and the queued models, and
   write per-frame `SceneData` (camera, lights, cascades) into a persistently mapped uniform
   buffer.
5. Record commands: the shadow pass (one depth-only render per cascade), then the main pass:
   barriers to move images into attachment layouts, `vkCmdBeginRendering`, bind set 0 (scene
   data, environment maps, shadow map), draw the skybox as one full-screen triangle, then every
   opaque primitive and finally every blended one, each with one push constant and indexed draw.
6. Submit, waiting on the `image_available` semaphore and signalling `render_finished`
   (there is one of these per swapchain image) and the fence.
7. Present.

## How shading works

`shaders/mesh.frag` implements the glTF 2.0 metallic-roughness BRDF (glTF spec, Appendix B):

- **Inputs**: base color, metallic and roughness come from textures times factors. Metals
  have no diffuse color; their base color tints the reflection instead. Non-metals reflect
  about 4% of light head-on, more at grazing angles.
- **Normal mapping**: a tangent frame is built from the vertex normal and tangent. Tangents
  come from the glTF file, or `geometry_compute_tangents` generates them. The normal map then
  tilts the normal within that frame.
- **Sun**: Lambert diffuse plus a Cook-Torrance specular term (GGX distribution,
  height-correlated Smith visibility, Schlick Fresnel), times the shadow factor.
- **Environment** (image-based lighting): diffuse light is looked up in the irradiance map by
  the surface normal. Reflections are looked up in the prefiltered map along the reflected
  view direction, at a blurrier mip level for rougher surfaces, then scaled by the BRDF lookup
  table (the "split sum" approximation). Occlusion maps darken only this part.
- **Emission** is added on top. The result is multiplied by the exposure and tone mapped with
  the Khronos PBR Neutral curve, then written to the sRGB swapchain.

Lighting is set with a `Lighting` struct (sun direction, color and intensity; environment
intensity; exposure; shadow distance), which is passed to `renderer_begin_frame`.

## How image-based lighting works

An environment is a picture of the light arriving from every direction. `environment.c`
turns one into the maps the shader needs, using compute shaders when it is loaded (well under
a second, even on a software renderer):

1. **Skybox**: the equirectangular panorama (or `sky_cube.comp`'s procedural sky) is
   resampled into a 1024² cube map in half-float format, and its mip chain is generated.
2. **Irradiance** (32², `irradiance.comp`): for each normal direction, the cosine-weighted
   average of the incoming light over the hemisphere. That's all diffuse lighting needs.
3. **Prefiltered reflections** (128², 6 mips, `prefilter.comp`): mip *m* is the environment
   blurred by the GGX lobe of roughness *m*/5, sampled with importance sampling.
   Reading blurrier source mips for low-probability samples keeps bright spots
   from turning into speckles.
4. **BRDF lookup table** (256², `brdf_lut.comp`): the rest of the specular integral, which
   depends only on the viewing angle and roughness, so it is made once at startup.

Panoramas are 32-bit float `.hdr` files. They are converted to 16-bit floats before upload
because Vulkan doesn't guarantee filtering for 32-bit float images. The brightest pixel is
taken to be the sun. With `--env`, the directional sun points there but is off by default,
because the panorama already contains its light. Add it with `--sun-intensity N` to get
shadows. The Khronos panoramas have clipped suns that carry almost none of the real sun's
energy, so extracting the sun from them wouldn't give a usable light.

The procedural sky has no sun disk in it. The skybox shader draws the disk where the
directional light comes from, so the sun's light isn't counted twice.

Known approximations: blended surfaces are tone mapped one by one before blending (there is no
HDR render target yet), generated tangents aren't exactly MikkTSpace, and only `TEXCOORD_0` is
used. Shadows only block the sun. Nothing blocks the environment light yet (there's no ambient
occlusion beyond the model's own occlusion maps), so enclosed spaces like Sponza look too
bright inside.

## How shadows work

`shadows.c` implements cascaded shadow maps for the sun:

- **Cascades**: the camera's view, up to the shadow distance, is cut into 4 slices (split
  halfway between even and logarithmic spacing). Each slice gets a 2048² layer of one depth
  array image, rendered with an orthographic projection looking along the sun. Close
  shadows get fine detail and distant ones coarser detail.
- **Stable fitting**: each cascade covers the bounding sphere of its slice, whose size
  doesn't change as the camera turns, and its position is snapped to whole texels. Without
  this, shadow edges would shimmer and crawl whenever the camera moves.
- **Depth range**: each cascade's near plane is pulled back to the edge of the queued models'
  bounds, so casters between the sun and the slice still land in the map.
- **Shadow pass**: positions only, no fragment shader, except for alpha-masked materials,
  which discard their cut-out parts. Primitives whose bounds miss a cascade are culled.
  Both faces are rendered, with a slope-scaled depth bias. Blended materials cast no shadow.
- **Lookup** (`mesh.frag`): pick the cascade by view depth, offset the position along the
  surface normal by about a texel (against "shadow acne"), then take 3×3 hardware-filtered
  depth comparisons for soft edges. In the last 10% of a cascade the result fades into the
  next cascade, and past the shadow distance into no shadow, so there are no visible seams.

`--show-cascades` tints the four cascades red, green, blue and yellow.

## Ideas for next steps

- Screen-space ambient occlusion, so the environment light doesn't leak indoors
- Frustum culling for the main pass (the shadow pass already culls per cascade)
- An HDR render target with post-processing (bloom, proper blending before tone mapping)
- Sorting transparent draws back to front
- Loading textures in parallel, or compressed textures (KTX2/Basis)
- glTF animation and skinning
- A memory allocator that sub-allocates from big blocks (or VulkanMemoryAllocator)
- Multiple lights
- A scene/entity system
- MSAA, HDR with tonemapping, post-processing
- Hot-reloading of shaders
