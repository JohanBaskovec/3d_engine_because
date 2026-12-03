# engine

A small 3D engine written in C11 on top of Vulkan 1.3, built for fun and learning.

Current state: it opens a window and renders a spinning cube lit by one directional light,
with Blinn-Phong shading and a depth buffer.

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
./build/engine
```

The default build type is `Debug`, which turns on Vulkan validation layers. For an optimized
build use `-DCMAKE_BUILD_TYPE=Release`.

### Command-line options

| Option            | Meaning                                              |
|-------------------|------------------------------------------------------|
| `--validation`    | Enable validation layers (default in Debug builds)   |
| `--no-validation` | Disable them                                         |
| `--frames N`      | Exit after N frames (handy for smoke tests)          |

Press `Esc` to quit.

## Layout

```
shaders/            GLSL, compiled to SPIR-V by CMake into build/shaders/
src/main.c          The "game": sets up a camera and a light, and spins a cube
src/core/           Logging, fatal-error helpers (VK_CHECK), file I/O
src/math/vmath.h    Header-only vectors and matrices
src/platform/       Window and input (GLFW)
src/render/
  gpu_context       Instance, validation, device selection, queues
  gpu_resources     Buffers, images, memory allocation, staging uploads
  swapchain         Swapchain images and depth buffer, recreated on resize
  pipeline          Graphics pipeline builder (dynamic rendering, no render passes)
  mesh              Vertex format, GPU meshes, cube geometry
  renderer          Frame loop: frames in flight, synchronization, draw calls
```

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

- Free-fly camera (WASD + mouse) and a proper input module
- Textures: image upload, samplers, mipmaps
- OBJ or glTF model loading
- A memory allocator that sub-allocates from big blocks (or VulkanMemoryAllocator)
- Multiple lights, shadow mapping
- A scene/entity system
- MSAA, HDR with tonemapping, post-processing
- Hot-reloading of shaders
