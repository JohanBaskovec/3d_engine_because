# engine

A small 3D engine written in C11 on top of Vulkan 1.3, built for fun and learning.

Current state:

- Loads glTF 2.0 models (`.gltf` and `.glb`): the node hierarchy, base-color textures and
  factors, alpha masking and blending, and double-sided materials
- Mipmapped, anisotropically filtered textures, with mipmaps generated on the GPU
- Free-flying camera
- One directional light with Blinn-Phong shading, plus a depth buffer
- A built-in demo scene (a checkered floor and spinning textured cubes) for when no model is given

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
./tools/fetch_sample_models.sh            # small models
./tools/fetch_sample_models.sh --sponza   # also the Sponza atrium (~50 MB)
./build/engine assets/models/DamagedHelmet.glb
./build/engine assets/models/Sponza/Sponza.gltf --camera -9,1.6,-0.3,95,8
```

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
  model             Vertex format, materials, Model and ModelBuilder
  geometry          Procedural shapes (cube, plane)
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
- **Materials**: a descriptor set (set 1) holding the base-color texture and a small uniform
  buffer (color factor, alpha cutoff), plus the alpha mode and double-sidedness. Cull mode and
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
3. Write per-frame `SceneData` (camera, light) into a persistently mapped uniform buffer.
4. Record commands: barriers to move images into attachment layouts, `vkCmdBeginRendering`,
   bind the pipeline and descriptor set, then one push constant and indexed draw per mesh.
5. Submit, waiting on the `image_available` semaphore and signalling `render_finished`
   (there is one of these per swapchain image) and the fence.
6. Present.

## Ideas for next steps

- PBR shading: normal, metallic-roughness, occlusion and emissive maps (the glTF loader
  currently reads only base color)
- Sorting transparent draws back to front
- Frustum culling (each primitive already stores its bounding box)
- Loading textures in parallel, or compressed textures (KTX2/Basis)
- glTF animation and skinning
- A memory allocator that sub-allocates from big blocks (or VulkanMemoryAllocator)
- Multiple lights, shadow mapping
- A scene/entity system
- MSAA, HDR with tonemapping, post-processing
- Hot-reloading of shaders
