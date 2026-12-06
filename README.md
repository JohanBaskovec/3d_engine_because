# engine

A small 3D engine written in C11 on top of Vulkan 1.1, built for fun and learning. It sticks to
Vulkan 1.1 so it can run on older phones too (many Android devices stop there); newer versions
make some things more convenient, but don't change what ends up on screen.

Current state:

- Physically based shading (PBR) with the glTF metallic-roughness model: base color,
  metallic-roughness, normal, occlusion and emissive maps
- glTF material extensions: a clear coat (car paint, varnish), sheen (velvet and other cloth),
  iridescence (soap bubbles, oil films), anisotropy (brushed metal), transmission (glass, liquids: the scene behind seen through, bent and tinted, blurred when
  frosted, with lights shining through), absorption inside a volume, the index of refraction,
  emissive strength and texture transforms
- Loads glTF 2.0 models (`.gltf` and `.glb`): the node hierarchy, all material textures and
  factors, alpha masking and blending, and double-sided materials
- glTF animation: keyframed node transforms (step, linear and cubic spline), skinned
  characters and morph targets (blend shapes), deformed on the GPU by a compute shader.
  Animations stack in layers: cross-fades when switching, a walk/run blend that keeps the
  feet in step, and additive animations limited to part of the skeleton (a head turning while
  walking)
- Play mode: walk a model with walk and run cycles around, with a camera that follows it.
  Idle, walk and run blend by its speed, measured from the animations so the feet keep up with
  the ground; cycles that move themselves forward (root motion) are held in place. It jumps
  (with a jump buffer and coyote time), leans into turns, dips on landing, and plays the
  model's start, stop, turn, jump, fall and land clips when its state changes
- Levels to walk through (`--level`): the character collides with the level's walls, climbs
  steps, slides down slopes too steep to walk and falls off ledges, on the CPU, against a grid
  of the level's triangles; the follow camera stays in front of walls. A four-legged model's
  body is a row of capsules from its nose to its tail, so its head meets walls too. Foot IK
  puts the feet on steps and slopes, and four-legged models tilt to the ground
- Moving platforms: whatever a level's own glTF animations move (platforms, lifts, turntables)
  collides as it moves and carries the character standing on it
- Play mode in a scene file: a scene can name a level, the character that walks it, where it
  starts and how tall it is. `scenes/playground.scene` walks the Fox through a playground
  modelled with Blender (`tools/playground/make_playground.py`): stairs, ramps, crates, arches,
  a sliding platform, a lift and a turntable. The APK carries it
- Characters that walk by themselves (NPCs, `npcs` in a scene or `--npcs`): copies of the
  character wander the level, finding their way over a navigation grid built from the level's
  collision mesh (stacked floors, steps, no corners cut) with A* and string pulling, and steer
  round each other. The playground has four foxes
- Mipmapped, anisotropically filtered textures, with mipmaps generated on the GPU
- Free-flying camera
- Image-based lighting from HDR environment panoramas (or a procedural sky), with a skybox:
  diffuse light and roughness-dependent reflections from every direction
- A directional sun with cascaded shadow maps (soft-edged, stable while the camera moves,
  alpha-masked materials cast cut-out shadows), each cascade kept from frame to frame while
  neither it nor its casters move
- Any number of point, spot and extra directional lights, from code or from glTF files
  (`KHR_lights_punctual`). The lights that matter most to the view cast shadows too: a
  perspective shadow map per spot light, six (a cube) per point light, kept from frame to
  frame while nothing in them moves
- Clustered light culling: the view is cut into a grid of cells in depth, and each pixel only
  adds up the lights that reach its cell, so hundreds of lights cost about what a handful
  would (`--lights 300 --night` for a swarm of them)
- Screen-space ambient occlusion (SSAO) at half resolution, which darkens environment light in
  creases and corners
- A depth prepass, a 16-bit float HDR render target and a separate tone-mapping pass
- Auto exposure that adapts to the scene's brightness over time, like eyes do (centre-weighted,
  and metering the scene rather than the sky)
- Bloom (a soft glow around bright light) and FXAA anti-aliasing
- Temporal anti-aliasing (TAA, `--taa` or T): a jittered sample per frame, reprojected and
  averaged with the previous ones, which also calms shimmering highlights and thin lines;
  motion vectors from the prepass (each object's matrices, a skinned mesh's posed vertices of
  this frame and the last) let moving and animated things keep their history. With a render
  scale below 1 it upscales: the jittered samples of a smaller picture fill in the screen's
  pixels over frames (with a negative texture mip bias), much sharper than a plain upscale
- Screen-space reflections (SSR, `--ssr` or R): smooth and glossy surfaces reflect what's on
  screen, found by following each reflected ray across a hierarchical depth buffer (big
  strides through empty space), blurred by roughness from a mip chain of the picture, instead
  of the environment map's sky
- Frustum culling: primitives outside the camera's view aren't drawn
- Occlusion culling on the GPU: primitives in view but hidden behind others (a wall, a
  column) are tested against a depth pyramid by a compute shader, which turns their indirect
  draws off; in two phases, so the picture is exactly what drawing everything gives
- Quality presets (low, medium, high) switchable while running: render resolution, shadow
  cascades and their size, light shadows, SSAO, bloom, FXAA, OIT, the fog's steps and resolution, the
  light probes' baking speed and how many particles are drawn. The picture can be rendered at a fraction of
  the screen's resolution and scaled up
- Adaptive resolution (`--target-fps`, on by default on Android at 30 fps): the render scale goes
  down while the GPU takes too long per frame, and back up when there's room
- GPU time per pass, measured with timestamp queries, and an on-screen stats overlay
- Shader hot reload on desktop: rebuild the shaders (`cmake --build build`) while the engine
  runs, and the pipelines that use them are made again in place
- A pipeline cache kept on disk (`VkPipelineCache`), so that what the driver compiled on one
  run (on a phone, most of the start-up time) is reused by the next
- Shader variants compiled on a worker thread: a variant's first use doesn't stall a frame,
  its draws use the full shader (the same picture) until it's ready
- Block-compressed textures, encoded on the GPU in the frames after a model loads (it is drawn
  at once with RGBA8 textures, which the compressed ones replace as they finish): BC1/BC3/BC5
  on desktop GPUs, ASTC on phones that have it (5x5 blocks by default, each block trying a
  few modes: two partitions, weight grids smaller than the block; EAC for normal maps),
  ETC2/EAC on the others, a quarter to an eighth of the memory (Sponza: 63 MiB instead of 363); a CPU ASTC
  decoder checks the encoder on GPUs that can't sample it (`--astc-check`)
- A texture cache on disk, so a model's textures are only compressed the first time it loads,
  and images decoded on worker threads
- Shader variants: the mesh shader is specialized per draw (Vulkan specialization constants),
  so surfaces that don't use the material extensions, light probes or light shadows run a
  smaller shader, which phone GPUs shade faster
- Order-independent transparency (weighted blended OIT): transparent surfaces that cross or
  interleave blend without being sorted (or, with `--no-oit` and on the low preset, sorted
  back to front)
- Indirect light from light probes, baked on the GPU: a grid of probes records the sky each
  point can see and the sunlight the scene bounces, so covered places get less skylight and
  the undersides of things get bounced light, and each probe knows how far it can see, so
  light doesn't leak through walls (on medium and high; I or `--no-probes` to compare)
- Volumetric fog: the air scatters light from the sun, the lights and the sky towards the
  camera, and the shadow maps leave the air behind objects dark, which draws light shafts
  (`--fog`, or F, or a two-finger tap on a phone); it can settle near the ground (height fog)
  and drift in patches (a 3D noise texture moved by the wind)
- GPU particles: simulated, lit (by the sun and the lights through their shadow maps, and the
  sky or the light probes) and drawn without leaving the GPU, blended without sorting through
  OIT, fading softly into surfaces, and bouncing off what the depth buffer shows. Smoke and
  sparks in the demo scene, and `--smoke` in a loaded model
- Flipbook particles (an animated sprite sheet: built-in smoke and fire drawn by the engine, or
  a picture) and effects as data: `--effect FILE` reads emitters from a text file (`effects/`
  has a campfire and a fountain) and reloads it when it's saved
- A built-in demo scene for when no model is given: a tiled floor, spinning cubes, a grid of
  spheres showing how metallic and roughness change a material, overlapping tinted glass,
  coloured lights (try `--night`), smoke, and sparks thrown off one of the lights
- Switching models while running: M cycles through the demo scene and the models given on the
  command line, a menu (Tab, or holding a finger on a phone) lists them, and a model file
  dropped on the window opens
- Scene files: a `.scene` text file places entities (a model, a light, an effect, or nothing
  but a transform) in a hierarchy, with spins and animations, reloaded when saved, and edited
  in the engine with the mouse (F2: move, turn, scale, add from a list of models, copy,
  delete, on a grid if wanted), which saves them back into the file, comments and all
  (`scenes/courtyard.scene`, and `scenes/chess.scene`: a game on a table, its chess set modelled
  with [Forma](https://github.com/wrong-nebula/forma) by `tools/chess/make_chess.py`;
  `scenes/chess_blender.scene` is the same set modelled with Blender, to compare)
- Runs on Android phones with Vulkan 1.1 (Android 9+), with touch controls; errors are shown
  on screen and saved to a text file. It starts on the low preset with the stats overlay on.
  The APK carries a few sample models and scenes (the playground, the chess game), and opens `.glb` files with the system's file picker or
  from other apps ("Open with", "Share"). The gyroscope can turn the camera
  GitHub Actions builds the APK on every push and publishes it as a release for `v*` tags

## Building

Requirements:

- A C11 compiler (GCC, Clang or MSVC)
- CMake ≥ 3.20
- Vulkan headers and loader (1.1 or newer), plus `glslc` or `glslangValidator` (both ship with the
  [LunarG Vulkan SDK](https://vulkan.lunarg.com/))
- GLFW 3.3+
- A GPU driver with Vulkan 1.1 support (validation layers are optional, but very useful)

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
./tools/fetch_sample_models.sh            # small models: PBR tests, animated characters, lights
./tools/fetch_sample_models.sh --sponza   # also the Sponza atrium (~50 MB)
./tools/fetch_sample_models.sh --hdri     # also HDR environments (~45 MB)
./build/engine assets/models/DamagedHelmet.glb
./build/engine assets/models/Sponza/Sponza.gltf --camera -9,1.6,-0.3,95,8 --sun -0.5,1,0.15
./build/engine --env assets/environments/helipad.hdr assets/models/DamagedHelmet.glb
./build/engine --floor assets/models/Fox.glb   # press N to switch between its animations
./build/engine scenes/courtyard.scene          # a scene file: several models, lights and effects
./build/engine scenes/chess.scene              # a chess game on a table (its models are in the repo)
./build/engine scenes/chess_blender.scene      # the same, its set modelled with Blender instead
./build/engine scenes/playground.scene         # play mode: the Fox in a playground (WASD, space)
```

The environments come from Khronos'
[glTF-Sample-Environments](https://github.com/KhronosGroup/glTF-Sample-Environments). Each has
its own license, and several allow non-commercial use only. Any equirectangular
(latitude/longitude) Radiance `.hdr` file works, such as those from Poly Haven.

When a model is loaded, the camera starts out framing the whole thing, and movement speed
and clip planes are scaled to its size.

The default build type is `Debug`, which turns on Vulkan validation layers. For an optimized
build use `-DCMAKE_BUILD_TYPE=Release`.

While it runs, `cmake --build build` after editing a shader is enough: the engine notices the
new SPIR-V files and makes the pipelines that use them again (see "How shader hot reload, the
pipeline cache and the pipeline thread work").

Without a display (CI, a remote machine), `tools/headless_run.sh OUT.png SECONDS [options]` runs
the engine on a virtual X server (Xvfb) and saves a screenshot; Mesa's software Vulkan driver
(lavapipe) is enough to run it.

Unit tests (CPU only, for now the animation code) run with:

```bash
ctest --test-dir build
```

### Command-line options

| Option            | Meaning                                              |
|-------------------|------------------------------------------------------|
| `--validation`    | Enable validation layers (default in Debug builds)   |
| `--no-validation` | Disable them                                         |
| `--frames N`      | Exit after N frames (handy for smoke tests)          |
| `--camera X,Y,Z,YAW,PITCH` | Start the camera here (degrees; yaw 0 looks down −Z) |
| `--env FILE.hdr`  | Light the scene with an HDR panorama instead of the procedural sky |
| `--exposure X`    | Brightness multiplier before tone mapping, on top of auto exposure (default 1) |
| `--no-auto-exposure` | Use a fixed exposure instead of adapting to the scene |
| `--sun-intensity X` | Directional sun strength (default 3.5, or 0 with `--env`) |
| `--env-intensity X` | Environment light strength (default 1)           |
| `--night`         | No sun and a dim sky, to show off the other lights   |
| `--sun X,Y,Z`     | Direction towards the sun (default 0.4,1,0.6)        |
| `--lights N`      | N small coloured lights wander low over the scene, without shadows (clustered lighting's demo; try with `--night`) |
| `--smoke X,Y,Z`   | Smoke rising from this point of the loaded models (GPU particles), scaled as the demo's would be in a scene of the model's size: a plume in a building like Sponza, a small puff by a single object |
| `--effect FILE`   | Particle emitters from an effect file (see "Effects as data"), reloaded when the file changes; it stands beside the model, scaled like `--smoke` (in a level: in metres, beside the character; in the demo scene: left of the glass) |
| `--effect-at X,Y,Z[,SCALE]` | Where the effect stands instead, and its scale (default 1) |
| `--shadow-distance X` | How far from the camera shadows reach (default: fitted to the scene; 0 = off) |
| `--show-cascades` | Tint each shadow cascade (debug view)                |
| `--no-light-shadows` | Point and spot lights cast no shadows, whatever the preset |
| `--no-shadow-cache` | Draw every shadow cascade and light shadow layer every frame, even where nothing moved (to compare with the cache) |
| `--no-occlusion-culling` | Draw every primitive in view, even those hidden behind others (to compare with the culling) |
| `--ao-radius X`   | Ambient occlusion radius in world units (default: fitted to the scene; 0 = off) |
| `--ao-power X`    | Ambient occlusion strength (default 2)               |
| `--show-ao`       | Display the ambient occlusion buffer (debug view)    |
| `--bloom X`       | Glow around bright areas (default 0.04; 0 = off)     |
| `--no-fxaa`       | Disable anti-aliasing                                |
| `--taa`           | Temporal anti-aliasing instead of FXAA (T toggles it); with `--render-scale` below 1, it upscales to the window's size |
| `--ssr`           | Screen-space reflections on smooth surfaces (R toggles them) |
| `--no-oit`        | Sort transparent primitives back to front instead of order-independent transparency |
| `--fog AMOUNT`    | Start with volumetric fog: about how many times light dims by e over the shadow distance (1: haze, 3: thick; default off, and F turns it on at 1) |
| `--no-probes`     | No light probes: diffuse light from the environment map only, as if every surface stood in the open (I toggles them) |
| `--no-texture-compression` | Keep a model's textures RGBA8 instead of block-compressing them as they load |
| `--no-texture-cache` | Compress a model's textures on every load instead of keeping them on disk for the next |
| `--no-background-textures` | Compress a model's textures before showing it, as before, instead of showing it at once with RGBA8 textures and compressing them over the next frames |
| `--astc-block N`  | ASTC's block for opaque textures: 4 (4×4, 8 bits a texel), 5 (5×5, 5.1, the default), 6 (6×6, 3.6) or 8 (8×8, 2); textures with alpha always take 4×4 |
| `--no-astc`       | ETC2 instead of ASTC on a GPU that has both, to compare them |
| `--astc-check`    | Also encode every texture to ASTC, decode the blocks on the CPU and log how close they come (PSNR): tests the ASTC encoder on any GPU, such as lavapipe |
| `--fog-anisotropy G` | How much the fog scatters light forwards, −1 to 1 (default 0.6: it glows around the sun when you look towards it) |
| `--fog-height H`  | Height fog: the fog thins by e every H times the scene's height above its ground (default 0: the same everywhere) |
| `--fog-noise A`   | Patchy fog, 0 to 1: that much of it moves into drifting patches (default 0: even) |
| `--fog-wind S`    | How fast the patches drift (default 1: their size in 20 s; 0 holds them still, for pixel checks) |
| `--quality Q`     | Quality preset: `low`, `medium` or `high` (default high; P cycles them) |
| `--render-scale X` | Render at X times the window's resolution, 0.25 to 1 (default: the preset's); the picture is scaled up to the window |
| `--target-fps N`  | Adaptive resolution: lower the render scale (down to half the preset's, or `--render-scale`'s) while the GPU takes longer than 1/N s per frame, and raise it again when there's room (off by default on desktop; 30 on Android) |
| `--stats`         | Show the frame rate, GPU time per pass and the preset over the picture |
| `--floor`         | Put a floor under the model (about ten times its size) |
| `--animation N`   | Play the model's animation N (default 0; -1 = rest pose) |
| `--anim-time T`   | Start the animation (or the blend, or the additive one) T seconds in |
| `--anim-speed X`  | Animation playback speed (default 1; 0 = frozen)     |
| `--blend A,B`     | Start on a blend of the cycles A and B (a walk and a run), in step; without it, N reaches a blend of the animations named walk and run, if there are |
| `--blend-weight X` | How much of B in the blend, 0 to 1 (default: sweeps from A to B and back every 10 s) |
| `--additive N`    | Add animation N on top of what plays, as its change from its first frame |
| `--additive-node NAME` | Limit the additive animation to this node and those below it |
| `--play`          | Start in play mode: walk the model around (needs animations named walk and run; N reaches it after the blend) |
| `--level FILE`    | A level (a glTF model) for the models to stand in and, in play mode, walk through, colliding with it |
| `--character-height H` | In a level, scale models to this height, in the level's units (default 1.2) |
| `--no-foot-ik`    | In a level, leave the feet as animated instead of on the ground |
| `--spawn X,Y,Z[,H]` | In a level, stand models on the floor below this point (default: below the level's middle), facing H degrees (0 = +Z, 90 = +X) |
| `--npcs N`        | In a level, N copies of the character (0 to 64) wandering by themselves, finding their way and keeping out of each other's way (default: a scene's `npcs`, else none) |
| `--clips LIST`    | Play mode's action clips by (part of) their animations' names, e.g. `stop=Wave,turn=No`: `start`, `stop`, `turn` (both sides), `turn_left`, `turn_right`, `jump`, `fall`, `land` (default: animations named so) |

Give several models to switch between them with M (the demo scene comes first, then the models
in the order given; it starts on the first model): `./build/engine --floor a.glb b.gltf`.
Options such as `--camera` and `--animation` apply to the first one.

The window title shows the frame rate, the GPU's time per frame, how many primitives were drawn
out of those queued (the rest were outside the view), how many lights besides the sun reached
the GPU, and the auto exposure's correction in stops (EV; +1 is twice as bright). `--stats`
shows the same over the picture, with the GPU time split by pass.

### Controls

| Input                  | Action                      |
|------------------------|-----------------------------|
| Hold right mouse       | Look around                 |
| W / A / S / D          | Move forward / left / back / right |
| Space or E / Ctrl or Q | Move up / down              |
| Shift                  | Move 4× faster              |
| Mouse wheel            | Change movement speed (shown in the title bar) |
| N                      | Cross-fade to the next animation (animated models), then to a walk/run blend and play mode if it has those |

In play mode, W / A / S / D walk the model, relative to where the camera looks, Shift runs,
Space jumps, the right mouse button turns the camera around it, and the wheel zooms.
| P                      | Next quality preset (low, medium, high) |
| F                      | Volumetric fog on or off |
| I                      | Light probes on or off (indirect light) |
| T                      | Temporal anti-aliasing on or off (instead of FXAA) |
| R                      | Screen-space reflections on or off |
| M                      | Next model: the demo scene, then those given on the command line |
| Tab                    | The model menu: click a model, or Up / Down and Enter; Tab or Esc closes it |
| Drop a file            | Open that model (`.glb`, or a `.gltf` with its files next to it) |
| F2                     | The scene editor, over a scene file: click an entity, drag it (Shift: up and down), wheel while dragging to turn it, Ctrl+wheel to scale it; Insert or Ctrl+N adds one from a list of models, Ctrl+D copies, Delete deletes, G steps the grid; Ctrl+Z undoes, Ctrl+S saves |
| Esc                    | Quit (closes the menu or the editor first, if one is open) |

## Android

The same engine runs on Android as a `NativeActivity`: Android's own activity loads
`libengine.so` and runs the C code. The one piece of Java, `EngineActivity`, adds the system's
file picker, files opened from other apps, and the back gesture. It needs Vulkan 1.1 (Android 9
or newer, and a 64-bit ARM phone). It starts on the demo scene; holding a finger still on the
right half opens a menu of the scenes and models packed in the APK and those already opened, and holding
on the left half opens a `.glb` file from the phone (Downloads, Drive, ...). A file manager's
"Open with" (or "Share") on a `.glb` file offers the engine too, and opens the file in it,
whether it was running or not.

### Models in the APK

The APK carries a few models from the Khronos
[glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets), listed in
`android/bundled_models.txt`. They are never committed: `tools/fetch_sample_models.sh` downloads
them into `assets/models/`, which CI does before building the APK, and Gradle packs those that
are there into the APK's `assets/models/` (a local build without them just has none). Only
models free to redistribute are packed:

| Model | Shows | Credits and license |
|-------|-------|---------------------|
| Fox | Skinned animation (Survey, Walk, Run) | Model by PixelMannen (CC0); rigging and animation by tomkranis (CC BY 4.0); glTF conversion by AsoboStudio and scurest (CC BY 4.0) |
| WaterBottle | PBR textures | Microsoft (CC0) |
| AlphaBlendModeTest | Alpha masking and blending | Ed Mackey, Analytical Graphics, Inc. (CC BY 4.0) |
| LightsPunctualLamp | Spot and point lights from the file | DGG (CC BY 4.0) |

CC BY 4.0: <https://creativecommons.org/licenses/by/4.0/>. CC0:
<https://creativecommons.org/publicdomain/zero/1.0/>.

It also carries the scenes listed in `android/bundled_scenes.txt`, with the models made for
them (`scenes/NAME.scene` and `scenes/NAME/`, which are in the repository): the playground, where
the Fox walks, and the chess game modelled with Blender. The APK's files keep the repository's
layout (`assets/models/Fox.glb`, `scenes/playground.scene`), so a scene's paths, relative to
the scene file, find the same files on a phone as on a desktop.

### Getting the APK onto a phone

Every push builds the APK on GitHub Actions (`.github/workflows/build.yml`): it's under
*Artifacts* on the run's page (zipped). Every push to `main` also replaces the APK of the
**latest** pre-release, so one link always downloads the newest build (bookmark it on the
phone):
<https://github.com/JohanBaskovec/3d_engine_because/releases/download/latest/engine.apk>

A tag that starts with `v` gets a release of its own, for milestones:

```bash
git tag v0.1
```

```bash
git push origin v0.1
```

On the phone, open the release page, download the `.apk` and open it (Android asks to allow
installing apps from the browser the first time). Or, with the phone plugged in and USB
debugging on, `adb install -r engine-v0.1.apk`.

To build it yourself you need the Android SDK (Android Studio installs it) with the NDK
30.0.16248370 and CMake 4.1.2, and JDK 17 or newer:

```bash
cd android
./gradlew assembleRelease     # app/build/outputs/apk/release/app-release.apk
./gradlew installDebug        # build and install on the plugged-in phone
```

Gradle compiles the shaders with the NDK's `glslc` into the APK's `assets/shaders/`, packs the
sample models (see above), and builds `libengine.so` from the top-level `CMakeLists.txt`. Opening `android/` in Android Studio works
too.

### Signing

Android only installs an update over an app signed with the same key. Without one of your own,
APKs are signed with a debug key that differs from machine to machine (and from one CI run to
the next), so you'd have to uninstall before each new version. To sign every CI build with
your key, create one once (keep the file and passwords safe, and out of git):

```bash
keytool -genkeypair -keystore engine.keystore -alias engine -keyalg RSA -keysize 4096 -validity 10000
```

Then add it as repository secrets (Settings → Secrets and variables → Actions), here with the
GitHub CLI:

```bash
base64 -w0 engine.keystore | gh secret set ENGINE_KEYSTORE_BASE64
```

```bash
gh secret set ENGINE_KEYSTORE_PASSWORD
```

```bash
gh secret set ENGINE_KEY_ALIAS --body engine
```

```bash
gh secret set ENGINE_KEY_PASSWORD
```

Locally, set `ENGINE_KEYSTORE` (the file's path) and the last three as environment variables
before running Gradle.

### Touch controls

Hold the phone sideways.

| Touch                      | Action                                         |
|----------------------------|------------------------------------------------|
| Left half: slide a finger  | Move, like a joystick centred where the finger came down (slide less to go slower) |
| Right half: drag           | Look around                                    |
| Right half: quick flick up | Jump (play mode)                               |
| Right half: quick tap      | Cross-fade to the next animation (then a walk/run blend, then play mode) |
| Left half: quick tap       | Next quality preset (low, medium, high)        |
| Right half: two-finger tap | Volumetric fog on or off (not on the low preset) |
| Right half: hold still, lift | The model menu: tap a model, "Open a file...", or "Gyroscope look"; back or a tap outside closes it |
| Left half: hold still, lift  | Open a model file with the system's file picker (`.glb`) |
| Turn the phone (gyroscope look on) | Look around, as if the screen were a window into the scene |

The camera flies where it looks: look up and push forward to climb. Gyroscope look is off until
turned on in the menu (phones without a gyroscope don't show the row), and dragging still
works with it on. In play mode the left
stick walks the model instead (pushed farther, it runs) and dragging on the right half turns
the camera around it.

### When something goes wrong

If the engine hits an error it can't recover from, it shows the error and the last log lines
on screen (tap to close), and saves them with a description of the phone to
`Download/engine-log.txt`, which the Files app can open and share. If it crashes outright (in
the GPU driver, say), there's no screen, but the same file gets the log and a backtrace.
On Android versions that refuse access to Download (10 and older), the file goes to
`Android/data/dev.because.engine/files/` instead.

A run without errors saves its log too, each time the app goes to the background (switch
to the Files app, say): `Download/engine-run-log.txt`, kept apart so it never replaces an
error report. It has the last 256 log lines, which say, among other things, how long each
model took to load and where the time went.

The backtrace lists library offsets. Each CI run also keeps `libengine.so` with its debug
information (the `libengine-symbols` artifact), which turns an offset in `libengine.so` into
a function and line:

```bash
llvm-addr2line -f -e libengine.so 0x1234
```

If a run dies while textures are being compressed (a GPU driver that can't run the encoder
loses the device), the next run turns texture compression off on that phone and says so in the
log (see "How compressed textures work").

With a computer, logcat has everything, with the tag `engine` (including the status line,
fps, primitives, lights and exposure, every five seconds):

```bash
adb logcat -s engine
```

## Layout

```
shaders/            GLSL, compiled to SPIR-V by CMake into build/shaders/ (by Gradle on Android)
src/app.c           The "game", shared by every platform: demo scene, model or scene file, animation, a frame
src/world.c         A scene file brought to life: its models, poses, lights and effects, hot reload
src/main.c          Desktop entry point: command line and main loop
android/app/src/main/java/.../EngineActivity.java
                    The Android activity: NativeActivity plus files (picker, Open with) and back
src/core/           Logging, fatal-error helpers (VK_CHECK), file I/O (from the APK on Android),
                    reading the key = value text files (effects, scenes)
src/math/vmath.h    Header-only vectors, matrices and quaternions
src/platform/
  window.h          What the engine needs from a platform: a surface, its size, time, Controls
  window_common     What both platforms share (files the user opened)
  window_glfw       Desktop: GLFW window, keyboard and mouse
  window_android    Android: the activity's window and touch controls
  android_main      Android entry point: the activity lifecycle, main loop, gyroscope and back
  gyro.h            Turning the gyroscope's rates into camera turns, whichever way the screen is up
  crash_report      Error reports saved to a text file, also from a crash (signal handlers)
  error_screen      The error screen, drawn by the CPU (text from stb_easy_font)
src/scene/
  fly_camera        Free-flying camera controller, driven by Controls
  character         Play mode's character: speed, turning, jumps, its idle/walk/run blend and action clips
  collision         Collision with a level: a grid of its triangles, raycasts, the character's body, moving bodies
  navigation        Where characters can walk: a navigation grid from a level's collision mesh, A*, string pulling
  npc               Characters that walk by themselves: wandering, following a path, steering round each other
  demo_scene        The built-in demo scene
  effect            Effect files: particle emitters as text, and placing them in a scene
  effect_instance   An effect standing in a scene: its particle systems and flipbooks
  entity            Scene files: entities, their parents and parts, and their transforms
  scene_edit        The scene editor's arithmetic: picking rays, dragging, copying and deleting, rewriting the file
src/render/
  gpu_context       Instance, validation, device selection, queues
  gpu_resources     Buffers, images, memory allocation, staging uploads
  swapchain         Swapchain images, recreated on resize
  pipeline          Pipeline builder (cull mode / front face variants), hot reload, the pipeline cache
  render_pass       Render passes and framebuffers
  texture           Texture upload, GPU mipmap generation, procedural textures
  texture_compress  Block compression of material textures as they load (BC, ASTC or ETC2, in compute)
  astc              ASTC's block modes, partition patterns and weight grids, and a CPU decoder
  texture_cache     Compressed textures kept on disk, so a model is compressed only once
  image_decoder     A model's images (PNG, JPEG) decoded on worker threads while textures are made
  environment       HDR panorama loading, compute-shader baking of the lighting maps
  shadows           Cascade fitting, shadow map resources and the shadow pass
  ssao              Screen-space ambient occlusion and its blur (compute)
  fog               Volumetric fog: the march, its upsample and its composite
  probes            Light probes: the grid, the bake (cube faces, then sums) and its shadow map
  oit               Weighted blended order-independent transparency: targets, composite
  transmission      The transmission pass: a copy of the picture with mips, and its render pass
  particles         GPU particles: systems, their simulation (compute) and drawing, flipbooks
  flipbook          The built-in flipbooks (smoke, fire), drawn on the CPU from 3D noise
  taa               Temporal anti-aliasing: jitter, history images and the resolve (compute)
  ssr               Screen-space reflections: depth and blur mip chains, the march (compute)
  occlusion         Occlusion culling: the depth pyramid, the box tests, the indirect commands
  light_clusters    Clustered light culling: which lights reach each cell of the view (CPU)
  adaptive_resolution  The render scale that keeps the GPU's time under a target (CPU)
  postfx            Auto exposure, bloom, tone mapping and FXAA: HDR target -> swapchain
  overlay           Text over the picture (the stats, the menu), drawn in the final pass
  menu              The model menu's rows, pages and hit tests (drawn by the overlay)
  model             Vertex format, materials, nodes, skins and animations: Model and ModelBuilder
  animation         Playing animations: keyframe interpolation, layers (mix, additive, masks),
                    synchronised cycles, node and joint matrices (ModelPose)
  skinning          GPU skinning and morph targets (compute), per-frame posed vertex buffers
  light             Point, spot and directional lights (Light)
  geometry          Procedural shapes (cube, plane, sphere), normal and tangent generation
  gltf_loader       glTF 2.0 -> Model, via cgltf
  renderer          Frame loop, synchronization, samplers, draw calls, GPU timing
tests/              Unit tests (CTest)
third_party/        cgltf, stb_image and stb_easy_font (single-header libraries)
tools/              Helper scripts; tools/chess/ models the chess scene's set with Forma and Blender,
                    tools/playground/ the playground level with Blender
android/            Gradle project for the APK (manifest, icon, shader compilation, bundled models and scenes)
.github/workflows/  CI: desktop builds and tests, the APK and its releases
```

## How models work

Everything the renderer draws is a `Model`:

- **One vertex buffer and one index buffer** for all of the model's geometry.
- **Primitives**: ranges of the index buffer, each drawn with one material.
- **Draws**: a primitive plus a transform. A glTF node that uses a mesh becomes one draw per
  primitive of that mesh, with the node's world transform baked in (and, in animated models,
  the node it follows, or the skin that deforms it).
- **Materials**: a descriptor set (set 1) holding seven textures (base color,
  metallic-roughness, normal, occlusion, emissive, and two that pack the material extensions'
  maps; see "How material extensions work") and a small uniform buffer with the matching
  factors, each texture's transform and the alpha cutoff, plus the alpha mode and
  double-sidedness. A missing texture is
  replaced by a neutral default (white, or a flat normal map), so the shader never needs
  special cases. Vulkan 1.1 bakes the cull mode and front face into the pipeline, so each mesh
  pipeline is built four times (single- or double-sided, normal or mirrored winding) and every
  draw picks its variant: double-sided materials turn culling off, and transforms with a negative
  scale, which mirror the geometry and so reverse its winding on screen, swap the front face.
- **Textures** owned by the model, block-compressed as they load (see "How compressed textures
  work").

Models are put together on the CPU with a `ModelBuilder` (`add_texture`, `add_material`,
`add_primitive`, `add_draw`), then uploaded in one go with `model_builder_finish`. The glTF
loader and the procedural shapes both go through the builder.

`renderer_draw_model(r, model, transform)` draws the model in its rest pose;
`renderer_draw_model_posed(r, model, pose, transform)` in a pose (see below). Either way, opaque
and alpha-masked primitives are drawn first,
then the alpha-blended ones with depth writes turned off. Each blended surface has to be
blended over whatever is behind it, so blended primitives are drawn farthest first, by the
distance from the camera to the centre of their bounding box. That's the classic approach and
it has the classic limit: it sorts whole primitives, so two that cross each other (or one
concave transparent mesh seen through itself) can't be put in the right order. So by default
blended primitives go through weighted blended order-independent transparency instead (see
"How transparency works"); `--no-oit` and the low preset go back to sorting.

## How scenes work

A model file is one thing; a scene is many, each placed somewhere: a helmet on a pedestal that
turns, a fox walking round it, three ducks, a campfire with the light it throws. A **scene
file** (`entity.c`, `world.c`) lists them as **entities**: an entity is a transform (where it
is, which way it's turned, how big it is) and whatever parts it has: a model, a light, an
effect, or none at all. An entity with nothing is still useful: as a parent.

```
[scene]
camera = 0 2.2 6.5 0 -14       # x y z yaw pitch, as --camera
sun = 0.8 0.45 0.3
sun_intensity = 1.2
floor = true

[entity]
name = turntable               # nothing but a spin
spin = 20                      # degrees a second about its up axis

[entity]
name = helmet
parent = turntable             # placed in the turntable's space: it turns with it
model = ../assets/models/DamagedHelmet.glb
position = 0 1.3 0
rotation = 0 0 0               # yaw, pitch, roll (degrees)
scale = 0.4                    # or x y z
animation = Walk               # a model's: the first by default, "none", a number or a name
light = spot                   # or point: shines along the entity's -Z
effect = ../effects/campfire.effect
```

A scene can also be somewhere to play (`scenes/playground.scene`):

```
[scene]
level = playground/level.glb    # a level to walk through, as --level
character = ../assets/models/Fox.glb   # the model play mode walks in it, as a model on the command line
spawn = 0 0 6 180               # where it starts: x y z and a heading in degrees, as --spawn
character_height = 0.6          # as --character-height
play = true                     # start in play mode
npcs = 4                        # copies of the character walking by themselves, as --npcs
```

Run one like a model (`engine scenes/courtyard.scene`): it takes its turn in M's cycle, the
lighting, shadows, probes and camera fit around all of its models, and its `[scene]` settings
come before the command line's, which can still change them. Paths are relative to the scene
file.

**The hierarchy**: each entity's matrix in its parent's space is translate × yaw × pitch × roll ×
scale (read right to left: scaled first, then turned, then moved), and its world matrix is its
parent's world matrix times that. A parent must come before its children in the file, so one
pass in file order works every world matrix out, parents always first; the parser refuses a
parent it hasn't seen yet, which also rules out loops. Everything about a parent passes down:
a spinning arm carries a fox round a circle, and a squashed pedestal would squash what stands
on it, which is why the helmet's parent is the turntable, not the pedestal. Spin adds to yaw,
kept within a turn so the angle never grows large enough to lose precision.

**Parts**: a light is placed where its entity is, a spot pointing along its entity's −Z (the
way glTF's lights and cameras look), so turning the entity aims it; an effect is born at its
entity's position, scaled by its entity's size, and follows it (the emitter moves; particles
already in the air carry on). A model is loaded once however many entities show it: the three
ducks are one `Model` drawn three times, each with its own matrix. An animated model gets a
pose per entity, so two foxes can walk out of step: the renderer skins each queued draw on its
own.

**Hot reload**: once a second the scene file's and its effect files' modification times are
checked. When one changed and the file still reads, the engine waits for the GPU, keeps the
models the new version still uses, loads the new ones, drops the rest, and makes the poses and
effects again; entities that kept their name keep their spin and animation time, so the scene
doesn't jump back to its start. The camera stays where it is. A file with a mistake keeps the
old scene and logs the line (`line 14: no entity named 'tabel' before this one`). A dropped
model's slot stays empty until the next new model takes it: a `Model` never moves, as the
renderer recognises last frame's draws (for TAA's motion vectors) by its address.

**Play mode in a scene**: with a `character`, the scene is played like a model given with
`--level`: the character is loaded as the model, scaled to `character_height` and put at
`spawn`, the level is loaded with its moving platforms (it replaces `--level`'s while the scene
is shown, and `--level`'s comes back after it), and `play = true` starts play mode. The scene's
entities are drawn around it, but only the level collides, and the lighting fits the level.
Saving the file reloads the entities; the level and character change the next time the scene
is shown. A scene with a level and a
character needs no entities at all; `spawn`, `character_height`, `play` and `npcs` without a
`character` are mistakes the parser reports. `npcs` adds copies of the character that walk by
themselves (see "Others walking by themselves: NPCs").

### The scene editor

F2 over a scene file opens an editor (`update_editor` in `app.c`; the arithmetic in
`scene_edit.c`, unit-tested): click an entity, drag, turn or scale it, add, copy or delete
entities, save the file. The camera still flies (right drag and WASD).

- **Picking**: a click becomes a ray from the camera through that pixel: the pixel's place
  on the picture (−1..1 each way) scaled by the field of view's tangent gives a point on a
  screen one unit in front of the camera, and the ray goes through it. Each entity with a model
  offers its model's box, in its own space: the ray is taken into that space by the inverse of
  the entity's matrix, where the box is square to the axes and the slab test applies (the ray
  is inside the box where it's between all three pairs of planes at once). The direction isn't
  normalised there, so distances stay the world's and the nearest box wins. A box round the
  camera (the room it stands in) is skipped, or it would take every click. An entity with no
  model (a light, an effect, an empty parent) is a small ball round its position. The selected
  entity's box is drawn over the picture: its 8 corners projected to pixels, 12 edges as thin
  rectangles in the overlay.
- **Dragging**: the point grabbed moves over a plane through it, level (with Shift, upright and
  facing the camera, for up and down only); each frame the ray under the cursor meets the plane,
  and the entity goes where the grabbed point is now, plus where it was from that point. A ray
  close to the horizon meets the plane very far away, so hits past 50 times the grab's distance
  are ignored. The file stores where an entity is in its parent's space, so the new world
  position goes back through the inverse of the parent's world matrix (a cup on a turned,
  scaled table moves where the mouse goes, not where the table's axes say). The wheel, while
  dragging, turns it 15° a notch about its up axis; Ctrl+wheel scales the selected entity by a
  tenth a notch.
- **The grid** (G: off, 5 cm, 25 cm, 1 m): a dragged entity's *world* position is rounded to
  the grid on the axes it moves along, so things line up whatever their parents are turned
  by; turns land on multiples of 15°. What's added or copied is placed on the grid too.
- **Adding** (Insert or Ctrl+N): a list of models, drawn like the model menu (arrows and
  Enter, or a click): those the scene already shows, the model files in its folder and the
  folders inside it, those in the folders its models come from (often a shared models
  folder), and those given on the command line. A path is written as the scene file names
  it, relative to its folder: both paths are cut into folders, the common start dropped, and
  a `../` written for each of the scene's folders left (`scene_edit_relative_path`). The new
  entity, named after the file (`Fox`, then `Fox_2`...), goes where the middle of the view
  meets the floor (the scene's lowest point), standing on it: its model's lowest point, not
  its origin, is put there.
- **Copying** (Ctrl+D) copies the selected entity and everything placed in it, at any depth:
  children come after their parents in the list, so one pass in order finds the whole tree,
  and the copies go at the end in the same order, the copies of children placed in the copy
  of their parent. Names must stay unique, as children name their parent: a copy of `rook`
  is `rook_2`, and a copy of `rook_2` is `rook_3`, not `rook_2_2`. The copy goes beside the
  original, its width away to the camera's right. **Deleting** (Delete or Backspace) takes
  the entity and everything in it away, and the others' parent indices move down.
  Either way the world is rebuilt from the changed list (`world_set_entities`, the same code
  as a hot reload): models still used stay loaded, a new one loads, and the GPU is waited
  for once.
- **Undo**: each change first keeps a copy of the whole list (a drag, a run of scaling
  notches, an add, a copy, a delete); Ctrl+Z puts the last back (64 steps), moving things
  back where only transforms differ, or rebuilding the world. A click that moved nothing keeps
  nothing.
- **Saving** (Ctrl+S) rewrites only what changed, leaving the rest of the file as it was
  written: comments, order, blank lines, and Windows line ends. Each entity remembers which
  `[entity]` section of the file it came from (`Entity.source`), so the file is parsed again
  to compare (`scene_edit_text`): an entity whose position, turn or scale would be written
  differently from what the file reads gets its `position`, `rotation` and `scale` lines
  replaced (a comment after one stays where it was, if there's room), or added after its
  `name`, `parent` and `model` lines. A deleted entity's section goes, with the comment lines
  just above it, which are about it. Added entities are written at the end, every part that
  isn't the default (a copied light keeps its colour, cone and shadow). So saving twice
  changes nothing, and a float's last bit never rewrites a line. If the file no longer reads,
  or no longer has the sections it had (it was edited meanwhile), nothing is saved. It's
  written to a temporary file and renamed over the scene, so a failed write can't leave half
  of one, and the world takes the new modification time as its own (`world_saved`): hot
  reload doesn't load what it already shows. A save that adds or deletes renumbers the
  file's sections, and the undo steps (copies of the list, with the old numbers) are dropped.
  A file changed by something else is reloaded as usual, and changes not yet saved are lost.
- Limits: desktop only (the model picker's folder listing is POSIX: on Windows it offers the
  scene's own models and the command line's); it moves, turns, scales, adds, copies and
  deletes entities but doesn't edit their parts (a light's colour) or their parent; and boxes
  are coarse (clicking through the gap in an arch picks the arch).

### The playground: a level from a script

`scenes/playground.scene` is a level made to try what the character does (see "Walking through
a level" below), modelled with Blender by `tools/playground/make_playground.py`
(`blender -b --factory-startup --python tools/playground/make_playground.py`), which writes
`scenes/playground/level.glb`. It's 24 m square, laid out for the Fox at 0.6 m: 0.15 m stairs up
to a deck beside a 0.4 m step it can't climb; a 15° ramp it walks up and a 50° one it slides
down; crates of 0.3 m to hop onto; an arch it fits under and one too low; and three moving
platforms: a slider crossing the gap between two decks, a lift up to a tower and a turntable.
Each moving platform is its own object with its own keyframed animation (linear, the last key
the same as the first, so it loops without a jump), which the exporter writes as glTF
animations on their own nodes: the engine turns those into moving bodies. The turntable is
keyed every quarter turn, because two keys a full turn apart are the same rotation and the
exporter would see no movement between them. It reuses the chess script's helpers, including
the ones that make Blender write the same bytes on every run.

### The chess scene: models from a script

`scenes/chess.scene` is a game in progress on a table in a room: the Ruy Lopez's exchange
variation after five moves, with the two pieces taken lying by the board. The pieces are
children of the board, which is a child of the table, so moving the table moves everything on
it. The scene and its models (`scenes/chess/`, 2 MB) are committed, so it runs as it is; they were
written by `tools/chess/make_chess.py`, which places the pieces from the position
in algebraic notation, each a few millimetres off centre and turned at random, as a hand
leaves them.

The models come from the same script, through [Forma](https://github.com/wrong-nebula/forma)
(GPL-3.0, fetched by npx when the script runs, not part of the engine: only remaking the models
needs it, and Node.js), a headless modelling
engine driven by a text language, where a model is a pipeline of operations:
`revolve(profile) | cut(box(...)) | add(sphere(...))`. Most chess pieces are *solids of
revolution*: a profile, the piece's outline from the axis out, turned round the axis like wood
on a lathe. The script works out each profile in Python (a plinth with a rounded edge, a bead,
a cove, a tapering stem as a Bézier curve, collars, a ball or a crown) and hands Forma the
points. What isn't round is *constructive solid geometry*, booleans between solids: boxes cut
the rook's battlements and the bishop's slit, balls cut round the queen's crown leave its
points, and two boxes make the king's cross. The knight's head is an outline of a horse's head
(a Catmull-Rom spline through a few dozen points), lofted through its thickness: copies of the
outline, inset near the faces to round the edges and shortened towards the muzzle, joined into
one solid. The board's squares are 64 boxes in two woods, its letters and numbers 3D text.

Forma checks every result is a closed, watertight solid with no faces passing through each
other (`--strict`), and refuses it otherwise, which catches mistakes in a profile at once (a
curve doubling back on itself). It writes a GLB in metres, Y up, with smooth normals where
the surface curves and sharp edges where it creases. Its materials stop at base colour,
metalness and roughness, so the script adds a clear coat to the GLB's JSON afterwards
(`KHR_materials_clearcoat`): the lacquer that makes the ebony pieces shine. What Forma did less
well: its bevel doesn't take the knight's concave outline (hence the loft), and booleans after
its lattice deform fail, so the knight's taper is in the loft's sections instead.

**The same set in Blender.** `scenes/chess_blender.scene` is the same scene with the set
modelled again in [Blender](https://www.blender.org) (GPL, 5.3 here, run headless:
`blender -b --factory-startup --python tools/chess/make_chess_blender.py`), into
`scenes/chess_blender/`. The design is shared: `make_chess_blender.py` imports `make_chess.py`
and takes its profiles, the knight's outline, the sizes and colours, so only the modelling
differs. A lathe there is a *spin* of the profile's edges round the axis; the cut-outs are
Boolean modifiers with the *exact* solver (it intersects the meshes' triangles precisely, where
the fast one guesses); the knight's head is its outline extruded, rounded by a Bevel modifier
and narrowed towards the muzzle by a Lattice, the two steps Forma refused on that shape; the
lacquer is the material's coat, which Blender's glTF exporter writes as
`KHR_materials_clearcoat` itself. Side by side in the engine the two sets are the same but for
the knight's head.

What Blender did less well: booleans whose cutter's pieces overlap (the rook's crossed slots)
come back empty unless told so (`use_self`, which makes them slow); a boolean leaves an empty
material slot behind; and its output isn't the same from run to run: the exporter writes the
triangles in another order each time, a boolean's faces start at a different corner, and so
quads split along the other diagonal and a few normals change in the fourth decimal. For the
committed files not to change each time the script runs, it rebuilds each mesh from sorted
corners, splits quads along a fixed diagonal, and after export recomputes the normals and sorts
the vertices and triangles (`canonical_order`). Forma's output was the same bytes every time
without any of that.

Both scripts make the 15 files in a few seconds (Forma about 4 s, the Blender run about 4 s, of
which half a second is Blender starting). Writing them cost about the same too: the Blender
version took fewer steps, but only because the design was already worked out; most of the work,
in either, is deciding the shapes and looking at renders, not the modelling tool's syntax.
Forma is small (an npm package) and its scripts read well; Blender is a 350 MB download but a
far larger toolbox.

## How compressed textures work

A model's textures are most of its memory: Sponza's take 363 MiB as RGBA8 with their mips.
Reading them is also much of what drawing costs on a phone, whose GPU shares slow memory with
the CPU. *Block-compressed* formats store each 4×4 block of texels in 8 or 16 bytes instead of
64, and the texture units decode them as they sample, at no cost: a quarter to an eighth of the
memory, and of the memory traffic.

They are lossy, and all work alike: a block keeps a few colours, and each texel a small index
that picks one of them or a mix. Vulkan doesn't require any of them; desktop GPUs decode BC
("S3TC", "DXT"), phones ETC2, and most phones ASTC too, which the engine prefers there. The
device's features say which, and `texture_compress.c` picks per texture (bytes per block, then
bits per texel):

| Texture                    | BC (desktop)   | ASTC (most phones)          | ETC2 (other phones)  |
|----------------------------|----------------|-----------------------------|----------------------|
| colour or data, opaque     | BC1, 8 B (4)   | 5×5, 16 B (5.1)             | ETC2 RGB8, 8 B (4)   |
| colour or data, with alpha | BC3, 16 B (8)  | 4×4, 16 B (8)               | ETC2 RGBA8, 16 B (8) |
| normal map                 | BC5, 16 B (8)  | EAC RG11, 16 B (8)          | EAC RG11, 16 B (8)   |

- **BC1** keeps two 5:6:5 colours and gives each texel one of four points on the line between
  them. The encoder (`texture_encode.comp`) takes the line along the colours' main axis (the
  covariance matrix's largest eigenvector, by power iteration), between the extremes pulled in
  a little, then refits the two ends once by least squares, given which point each texel took.
- **BC4** does the same for one channel with eight steps; BC3 adds it for alpha, and BC5 is
  two of them, red and green.
- **ETC2** (in the modes it shares with ETC1) cuts the block in two halves, 2×4 or 4×2, each
  with a base colour; every texel adds one of four brightness offsets from one of eight
  tables, the same to red, green and blue. The encoder tries both cuts, both ways of storing the
  bases (4 bits each, or 5 bits and a 3-bit difference) and every table, and keeps the best.
  ETC2 adds three more modes for blocks this fits badly (two colours of very different hue),
  which the encoder doesn't use: on such blocks, such as the alpha test's yellow and blue
  stripes, it loses more.
- **EAC** stores one channel as an 8-bit base, a multiplier and one of sixteen tables of eight
  offsets; every combination near the block's range is tried. ETC2 RGBA8 uses it for alpha,
  and EAC RG11 twice, for a normal map's x and y, at 11 bits.
- **ASTC** is described below.

### ASTC

ASTC (Adaptive Scalable Texture Compression) is a newer family, decoded by most phone GPUs
from the last decade (and some desktop ones). Every block is 128 bits, but its *footprint* is
chosen per texture, from 4×4 texels (8 bits a texel) to 12×12 (0.89): the size/quality
trade-off is a choice instead of fixed per format. Inside, a block is far more flexible than
BC's or ETC's, and describes itself (`astc.h` has the layout):

- a **block mode** (11 bits): the size of the grid of weights (not necessarily one per texel:
  a smaller grid is stretched over the block), how finely each weight is stored, and whether
  there are **two planes** of weights, the second for one channel on its own;
- up to four **partitions** (texels split by a hashed pattern into groups with their own
  colours) and an **endpoint mode** per partition: luminance, RGB, RGBA, scaled, with deltas,
  HDR...;
- the **endpoints**: two colours per partition;
- the **weights**: per texel, how far along from the first endpoint to the second it lies.

Weights and endpoints are stored in ranges that needn't be powers of two: a range of 3 × 2ⁿ
or 5 × 2ⁿ values is n plain bits per value plus a *trit* (0–2) or *quint* (0–4), and five
trits pack into 8 bits (3⁵ = 243 ≤ 256), three quints into 7 (125 ≤ 128): "integer sequence
encoding". Whatever bits the weights leave go to the endpoints, whose range the decoder
works out from what's left. The packing of trits and quints isn't a base-3 number but a
pattern a decoder unpacks with a few bit tests; the encoder needs its inverse, worked out case
by case (`astc_trits_pack` and `pack_trits`), which the unit tests check over all 243 and 125
combinations. What a stored value means isn't evenly spaced either: the specification gives a
small formula per range (the value's low bit mirrors it into the top half). `astc.c` has the
formulas, and makes tables from them for the shader: what each code means and the nearest code
to each value, so the shader neither repeats the formulas nor searches.

The encoder uses part of all this: endpoint mode 8 (RGB) or 12 (RGBA), the same in every
partition, and one or two partitions. Like BC1's it fits one line through each partition's
colours (the main axis), then refits its ends once by least squares. But each block tries a
few **modes** and keeps whichever decodes closest to the source (`k_astc_candidates` in
`texture_compress.c`):

| Format              | Modes each block tries (weight grid, steps, endpoint range)        |
|---------------------|---------------------------------------------------------------------|
| RGB, 4×4 (8 bits)   | 4×4 in 12, 256 · two partitions: 4×4 in 5, 32 · 4×4 in 6, 24         |
| RGB, 5×5 (5.1 bits) | 5×5 in 8, 64 · 5×5 in 6, 192 · two partitions: 5×5 in 3, 24 · 4×4 in 5, 32 |
| RGB, 6×6 (3.6 bits) | 6×6 in 4, 80 · 6×6 in 5, 20 · 5×5 in 8, 64 · two partitions: 5×5 in 3, 24 |
| RGB, 8×8 (2 bits)   | 7×7 in 3, 40 · 6×6 in 5, 20 · 6×6 in 4, 80 · 8×8 in 2, 192              |
| RGBA, 4×4 (8 bits)  | 4×4 in 10, 128 · two planes (alpha's own weights): 4×4 in 4, 48       |

The 128 bits are the constraint: every weight takes bits from the endpoints and the other
weights. Three things trade within them:

- **Weight grids smaller than the block.** The decoder interpolates each texel's weight from
  the four nearest grid points (bilinearly, in sixteenths: `astc_infill`). A 5×5 grid over a
  6×6 block has 25 weights instead of 36, so each gets 8 steps instead of 4. A smooth block
  loses nothing to the interpolation and gains the finer steps; a noisy one wants a weight per
  texel. Fitting a grid means finding the weights that, once interpolated, come closest to the
  ones the texels want: that is least squares, and since the interpolation depends only on the
  block and grid sizes, `astc_decimation_matrix` solves it once on the CPU. It's a matrix (grid
  points × texels) the shader multiplies the texels' weights by. A plain weighted average of
  each point's texels, tried first in a prototype, lost about 3 dB.
- **Two partitions.** A block across an edge between two colours fits badly on any one line.
  With two partitions each group of texels gets a line of its own, at the cost of twice the
  endpoints and 12 bits of header. The groups can't be any split: the block stores a 10-bit
  seed, and the specification hashes it into one of 1024 patterns (`astc_partition`: a few
  sawtooth ramps across the block, each texel taking the highest). The encoder splits the
  block's colours into two clusters (three rounds of k-means, from the ends of the block's
  line), then takes the pattern that disagrees with that split at the fewest texels: a popcount
  over each pattern's 64-bit mask. The masks are made on the CPU, without repeats or patterns
  that leave a partition empty (437 for 4×4 blocks).
- **Two planes** (textures with alpha): alpha gets weights of its own instead of riding the
  colour line, which wins where an edge in alpha doesn't follow the colour (Sponza's leaves
  and chains: 0.6 to 1.7 dB over one line alone).

The modes were picked with a Python prototype on Sponza's textures, choosing per block among
every grid, range and partition count that fills 128 bits; the shader tries the four that
were chosen most often. Measured with `--astc-check` on the GPU encoder (Sponza's 45 colour and
data textures, median PSNR, against the first version, which used only the first mode):

| Format              | One mode    | Best per block | Biggest gain |
|---------------------|-------------|----------------|--------------|
| RGB, 4×4            | 44.7 dB     | 44.8 dB        | 4.0 dB       |
| RGB, 5×5            | 42.2 dB     | 42.4 dB        | 4.8 dB       |
| RGB, 6×6            | 38.6 dB     | 40.8 dB        | 4.4 dB       |
| RGB, 8×8            | (none)      | 37.2 dB        |              |

No texture came out worse. On DamagedHelmet's four maps: 4×4 41.5–53.8 dB (was 40–52), 5×5
38.9–50.7 (38–50), 6×6 37.2–48.0 (35–47), 8×8 32.6–44.0, where this engine's ETC2 encoder
gives 35–39 on its colour and BC1 37–49. 6×6 closed more than half its gap to 5×5 (on
Sponza, from 3.6 dB to 1.4), at 70% of the bits. Smaller grids pay most at 6×6 and 8×8,
where a weight per texel leaves too few steps; two partitions pay most at 4×4 and 5×5 on textures with sharp edges between colours
(the gains are a few tenths of a dB on most textures and several dB on a few). 5×5 stays the
default: a little larger than ETC2 RGB (5.1 bits a texel instead of 4), and closer to the
source. Normal maps keep EAC RG11: one line through x and y can't keep two independent
channels as well, and partitions split texels, not channels. A GPU with ASTC but not ETC2
keeps its normal maps RGBA8.

**Checking it without a phone.** lavapipe, like most desktop GPUs, can't sample ASTC, so the
engine carries a decoder for what its encoder writes (`astc_decode`, about 100 lines, written
from the specification and unit-tested against its tables). `--astc-check` encodes every
texture's top mip to ASTC on the GPU as well, reads the blocks back, decodes them on the CPU
and logs the PSNR against the source; the cache is off meanwhile, so every texture is checked.
A block whose bits were laid out wrong decodes to noise, which is how the encoder was checked
here: every block of Sponza's and DamagedHelmet's textures decodes, at the PSNRs above. The
log line also says how long the encoding took: on lavapipe about 0.3 s for a 2048² texture's
top mip at 5×5 (0.25 at 4×4, 0.55 at 6×6, 0.7 at 8×8), four times what the first version
took with its one mode. How fast it is on
a phone's GPU is still to be measured (the loader's log says how long encoding took).

**Normal maps** keep x and y only: two channels with their own endpoints keep much more of the
fine detail than three sharing one line or one offset. Blue then reads 0, and `surface.glsl`
rebuilds z = √(1 − x² − y²), as the normal has unit length; a stored blue is never 0 (z ≥ 0
stores 0.5 or more), so RGBA8 normal maps keep their own z.

**Encoding on the GPU, at load**: glTF files carry PNG and JPEG, which a GPU can't sample, so
the engine compresses them itself. Each image is decoded by stb_image, uploaded as RGBA8 with
its mip chain (blits, as before), and a compute dispatch per mip encodes one block per
invocation into a buffer, which is copied into the compressed image; then the RGBA8 copy goes.
A source in sRGB is read back linear, so the shader encodes it to sRGB again: compressed sRGB
formats hold sRGB values, decoded after filtering. Edge blocks of a mip that isn't a multiple of
4 repeat its last texels. The demo's procedural textures stay RGBA8.

**In the background.** Encoding everything before the model is shown keeps the screen still
until the last texture is done: seconds for a big model on a phone (a few frames' worth of
GPU time per 2048² texture there, more with ASTC). But the RGBA8 texture the encoder reads is
itself a perfectly good texture, as good as or better than the compressed one. So the loader
keeps it as the model's texture, with a *job* (`Texture.job`, `texture_create_for_use_later`),
and the model is drawn at once. Then, each frame, `renderer_end_frame` moves the jobs of the
models drawn on (`texture_job_step`):
1. The encoder's dispatches go into the frame's own command buffer, before the passes, as
   many texels a frame as the budget allows. A texture that doesn't fit is split by rows of
   blocks (the push constants say where a dispatch starts) over several frames. The frame
   keeps drawing with the RGBA8 image the dispatches read: both only read it. Each job
   has its own descriptor set, as one may not change while a frame in flight uses it.
2. After the last dispatch, the same frame records the copy into the compressed image (and
   into a buffer for the texture cache).
3. Once that frame has finished on the GPU (two frames later: each frame waits for the fence
   of the one two before it, so the renderer counts frames and knows which have finished),
   the compressed image takes the RGBA8 one's place in the model, and the materials that show
   it are pointed at it.
4. The RGBA8 image is destroyed once the frames recorded before the swap, which drew with it,
   have finished: the next frame.

**The budget** is timed rather than guessed: encoding costs a hundred times more on a phone
than on a desktop GPU, and more for ASTC than for BC. A GPU timer (`textures` in `--stats`)
measures each frame's encoding; the cost of a texel, averaged over the frames, gives the next
frames as many texels as fit in a quarter of what the rest of the frame takes (at least 2 ms),
so the frame rate drops by a fifth at most while textures compress. Until the first
measurement, or on a GPU without timestamps, a frame takes 64K texels.

Pointing a material at a new image means writing its descriptor set, which Vulkan 1.1 forbids
while a submitted command buffer that uses it hasn't finished (*update after bind* came later,
and optionally). So while a model has jobs, each material has two sets: a swap writes the one
not in use and the two trade places (`model_texture_replaced`). The other set was last used
by a frame before the previous trade, which has finished by then: trades happen at most once
a frame, and a frame waits for the one before the last.

Nothing else changes: the blocks are those the encoder makes in one go, so the picture ends up
the same, pixel for pixel. Two things that keep what was drawn would otherwise keep the RGBA8
textures: the light probes don't bake while a texture drawn is still RGBA8 (and start their
bake over once all are swapped), and the cached light shadow layers are redrawn after a swap.
The log says how many textures waited and, when the last is in, how long they took. On lavapipe
Sponza now shows after 0.9 s instead of 3.2, and its 69 textures follow over the next 13 s;
DamagedHelmet after 0.4 s instead of 1.5, its textures 2 s later. `--no-background-textures` compresses everything before the
model is shown, as before.

The encoder's quality, measured by decoding its blocks (with an independent BC decoder; for
ETC2 with one written from the format's specification), against the source: BC1 37–49 dB on
DamagedHelmet's maps, BC5 normals 51–53 dB, ETC2 colour 35–39 dB, EAC normals 47 dB. In the
rendered pictures the difference is hard to see (RMSE under 0.6% on the test scenes). The log
says what a model's textures take, and what they would as RGBA8, and how long decoding the
images, making the textures and (of that) encoding them took. On lavapipe Sponza's textures
take about 1.2 s to make, 0.7 s of it encoding. `--no-texture-compression` keeps RGBA8, for
comparison.

**Phones are less forgiving.** The first encoder kept each block's texels in a local array and
its tables in constant arrays, all indexed by loop counters. lavapipe ran it without a
complaint (and with GPU-assisted validation, which checks every buffer access); the Adreno 618
lost the device (`VK_ERROR_DEVICE_LOST`) while loading the first model, most likely in the
encoder. Phone
shader compilers handle dynamically indexed local arrays badly (they move them to slow
"scratch" memory, and some drivers have had bugs there), so now the texels live in shared
memory and the tables are written out as code. The blocks it writes are byte for byte the
same.

It was also slow there: the Adreno 618 took 6.4 s to encode AlphaBlendModeTest's four
2048² textures, 5.5 times what lavapipe takes on a desktop CPU. Three changes, none of
which change a single block, made it 2.8 times faster on lavapipe, and should help a phone's
GPU more:
- Each texel is kept in shared memory as four bytes in one `uint` instead of a `vec4`
  (4 KiB a workgroup instead of 16), so more workgroups fit on the GPU at once and hide
  each other's memory waits.
- The ETC2 search looks at the 8 texels of a half instead of skipping half of 16, works
  out each table's four colours once instead of once per texel, and drops a table as soon
  as its error passes the best one's (errors only add up, so it can't win).
- The EAC search works out the eight values a texel can take once per try, and stops a try
  the same way.

A model switch also says "Loading …" on the overlay first: the switch waits one frame, which
draws the message, since nothing is drawn while a model loads.

**The guard**, in case a driver still can't run it: a lost device ends the program, and would
again on every run that loads a model. So a marker file
(`texture_compression_started`, next to the pipeline cache) is written before the first texture
is encoded and removed once four frames have finished after the last (or at a normal exit). A
run that starts and finds it knows the last one died compressing textures, and turns compression
off with a warning in the log. The marker holds the driver's version and a hash of the encoder,
so a driver update or a new encoder tries again.

**The texture cache** makes the cost a one-off. Encoded blocks are already the size they take on
the GPU, so reading them back from disk is much faster than making them: once a texture is
compressed, its blocks (every mip's) go into a file in the cache folder, next to the pipeline
cache (`texture_<key>.bin`), and the next load copies them straight into the image. On lavapipe
Sponza's textures then take 0.08 s instead of 1.9. The key is a hash of the texture's source
as the glTF has it: the image file's bytes (and how it is used: colour, data or normal map),
or for a packed texture its sources' bytes and channels, mixed with the format family and the
encoder's hash, so a new encoder starts afresh. Hashing the file rather than the decoded
pixels means a cached texture skips decoding the PNG or JPEG too. An index
(`texture_index.bin`) lists the files with their size and when each was last used, and keeps
the folder under a limit (1 GiB on desktop, 256 MiB on phones) by removing the least recently
used; it is rewritten on every change, because Android can stop the app at any time without
warning. `--no-texture-cache` turns it off. Its eviction is unit-tested.

**Decoding on several cores.** PNG and JPEG decoding is plain CPU work, independent for each
image. Before the materials load, the loader lists the images their main textures need (in the
order it will ask for them, skipping those the cache has), and up to four worker threads decode
them (`image_decoder.c`) while the main thread makes textures from the ones already done. The
workers stay at most six images ahead of the last one taken, so only a few decoded images
(16 MiB each at 2048²) wait in memory, and an image asked for before a worker reached it is
decoded on the spot. The log's "decoding images" time is what the main thread waited: on
Sponza 0.04 s instead of 0.6. Extension textures, packed from several images, are decoded as
they come.

## Conventions

- Right-handed world space, +Y up, the camera looks down −Z.
- Matrices are column-major (`m[col * 4 + row]`), the same layout as GLSL, and vectors are
  column vectors (`M * v`).
- The projection targets Vulkan clip space: depth runs from 0 to 1, and Y is flipped in the
  projection matrix so +Y points up on screen. Front faces wind counter-clockwise.
- Fatal errors (failed Vulkan calls and the like) log and exit. Recoverable cases, such as an
  out-of-date swapchain, are handled explicitly.

## How a frame works

1. Wait on the frame's fence, so the GPU is done with this frame's command buffer and uniform
   buffer, then read the GPU timestamps that frame recorded.
2. Acquire a swapchain image. If the swapchain is out of date, recreate it and skip this frame.
3. `renderer_draw_model` calls only queue the model and its transform: the passes below need
   every model before the first can start.
4. In `renderer_end_frame`, turn the queue into a flat list of primitives to draw, each with
   its world matrix, bounding box and vertex buffer, which every pass then shares. Copy the
   posed models' joint matrices to the GPU. Fit the shadow cascades to the view and the drawn
   primitives, pick the point and spot lights that get shadow maps, and write per-frame
   `SceneData` (camera, lights, cascades, light shadow matrices, AO settings, the probe grid)
   into a persistently mapped uniform buffer, and the lights in view into a storage buffer,
   followed by the light clusters: which of them reach each cell of the view (`light_clusters.c`).
   Begin the command buffer, and move on the background compression of the drawn models'
   textures: record this frame's share of the encoder's dispatches, and swap in the textures
   whose compression has finished (see "How compressed textures work").
   If the light probes are baking (and no texture is still waiting for its compressed image),
   pick this frame's batch and write the bake's own `SceneData`.
5. Record the passes, each with the barriers that hand its outputs to the next:
   0. **Deformation**: one compute dispatch per skinned or morphed primitive writes its posed
      vertices (`skin.comp`).
   1. **Shadows**: one depth-only render per cascade, then one per light shadow layer (a spot
      light's map, or a point light's cube face), each only if its view or casters changed
      since it was last drawn (`shadows.c`).
   1b. **Light probes** (only while they bake, a few frames after a model loads or the sun
      moves): a batch of probes, each drawn six times into small tiles of an atlas, then a
      compute dispatch sums each into the probe grid, with a map of how far it can see
      (`probes.c`). The first batch of a bake also draws its own shadow map over the whole
      scene.
   2. **Depth prepass**: every visible opaque and alpha-masked primitive, writing depth and
      view-space normals (`prepass.frag`), and with TAA or SSR motion vectors and what SSR
      needs too: each surface's reflectance, roughness and environment reflection
      (`mesh_velocity.vert`, `prepass_extra.frag`). With occlusion culling, in two halves:
      first a compute dispatch builds a depth pyramid from last frame's depth buffer and
      another tests every primitive's box against it, and the prepass draws what passed;
      then the pyramid is built again from that depth, what failed is tested again with this
      frame's camera, and a second prepass (keeping what the first drew) draws what's in view
      after all (`occlusion_hiz.comp`, `occlusion_cull.comp`, `occlusion.c`). Every draw is
      an indirect draw whose instance count the tests set, and the passes below draw what
      either half drew.
   3. **SSAO**: two compute dispatches read depth and normals and write the ambient occlusion
      buffer, at half resolution (16 samples a pixel, 8 on medium) then blurred back up to full
      (`ssao.c`).
   3a. **Particles** (when a system is queued): a compute dispatch per system moves, bounces
      and lights its particles (`particles.comp`, `particles.c`).
   3b. **Fog** (with `--fog` or F, not on low): two compute dispatches march the air in front of
      every surface at half resolution (a quarter on medium), then average it back up to full
      (`fog.c`).
   4. **Transparency** (OIT, only when a blended primitive is in view or particles are
      queued): every blended primitive, in any order, then every particle, add to two
      accumulation targets, tested against the prepass depth (`mesh_oit.frag`,
      `particle_oit.frag`, `oit.c`).
   5. **Lighting**: into the HDR target, the skybox as one full-screen triangle, then every
      opaque primitive, re-using the prepass depth (test `LESS_OR_EQUAL`, no writes, so each
      pixel is shaded once), and finally the transparent layers: a full-screen triangle that
      blends the OIT result over the picture, or without OIT every blended primitive, farthest
      first, then the particles, unsorted. Last, with fog, a full-screen triangle blends it over
      everything.
   5b. **Transmission** (only when a transmissive primitive is in view): the HDR target is
      copied into an image whose mips are made by halving it with blits, then the transmissive
      primitives are drawn over the picture, farthest first, reading that copy for what shows
      through them (`mesh_transmission.frag`, `transmission.c`).
   5c. **SSR** (with `--ssr` or R): compute dispatches build two mip chains, the nearest and
      farthest depths (`ssr_hiz.comp`) and the blurred picture (`ssr_blur.comp`); then one
      follows each smooth or glossy pixel's reflected ray over the depths and writes the
      picture with what it found in place of the environment's reflection, which the steps
      below read instead of the HDR target (`ssr.comp`, `ssr.c`).
   5d. **TAA** (with `--taa` or T): a compute dispatch folds the picture (the HDR target, or
      SSR's) into the history of the previous frames and writes the result, which the steps
      below read instead (`taa.comp`, `taa.c`). FXAA is then skipped. The history and the
      result are at the window's size: with a render scale below 1 this upscales, and the
      steps below run at the window's size.
   6. **Auto exposure**: a compute dispatch builds a luminance histogram of the HDR target,
      and a second one turns it into the adapted average brightness (`postfx.c`).
   7. **Bloom**: compute dispatches blur the HDR target down a chain of smaller images, from
      half its size (a quarter on medium), and back up (`postfx.c`).
   8. **Tone mapping**: one full-screen triangle mixes in the bloom, applies the exposure and
      maps the HDR target to an 8-bit image (`tonemap.frag`).
   9. **FXAA**: another full-screen triangle smooths jagged edges into the swapchain image
      (`fxaa.frag`). If the picture was rendered smaller (without TAA), FXAA first runs at the
      render size into another 8-bit image, and this pass only scales that up.
   10. **Overlay**: with `--stats` (and on Android), the stats text, in the same render pass.

   A timestamp is written at the start and after the shadows (with deformation), the probes, the prepass,
   SSAO, the particles' simulation, fog, OIT's accumulation (one after the blended primitives, inside the
   pass, and one after the particles), lighting
   (with transparency's composite, or without OIT all of transparency, and transmission), SSR, TAA, auto exposure, bloom, tone mapping and FXAA (with the overlay).
6. Submit, waiting on the `image_available` semaphore and signalling `render_finished`
   (there is one of these per swapchain image) and the fence. The wait only holds back colour
   output (`pWaitDstStageMask`): shadows, the prepass and compute can start before the
   swapchain image is even acquired.
7. Present.

Primitives are frustum-culled in the prepass and the lighting pass: the six planes of the
camera's frustum are extracted from the view-projection matrix, and a primitive is skipped when
its world-space bounding box is entirely behind one of them. Whole models are tested first.
What's left is occlusion-culled on the GPU (see "How occlusion culling works").

The screen-sized targets (depth, normals, OIT accumulation, HDR colour, the transmission copy,
AO, fog, bloom, LDR colour)
and the auto
exposure buffers are shared by the frames in flight;
each pass's barrier also waits for the previous frame to finish reading them. They are
recreated along with the swapchain when the window is resized, and when the render scale
changes. Their size is the window's times the render scale (with TAA, those after it,
TAA's own and post-processing's, are the window's size).

## How occlusion culling works

Frustum culling drops what is outside the view, but in a room or a street most of what is
inside it is behind a wall. Whether a primitive is hidden depends on everything drawn in
front of it this frame, which only the GPU knows, so the GPU decides. Each draw becomes an
**indirect draw** (`vkCmdDrawIndexedIndirect`): its index count, first index and instance
count are read from a buffer when the GPU runs it, and a compute shader writes the instance
count, 1 or 0, before the draws run. Vulkan 1.1 without optional features allows one draw
per indirect call (`multiDrawIndirect` would allow one call for many) and makes it start at
instance 0, so the CPU still records every draw, with its push constants, as before: what
goes away for a hidden primitive is the GPU's work, its vertices and fragments.

**The test.** A *depth pyramid* (hierarchical Z) is a mip chain of the depth buffer in which
each texel holds the farthest depth of the four under it: the farthest anything drawn is,
over a whole square of the screen. A primitive's world-space box is projected: its eight
corners give a rectangle in pixels and its nearest depth. The pyramid's mip whose texels are
at least as wide as the rectangle covers it with four texels at most, so four reads give the
farthest depth over the whole rectangle. If the box's nearest point is farther still, every
pixel the primitive could cover already has something in front of it, and it's skipped. A
box that crosses the camera's plane or reaches past the screen's edge (where the pyramid
knows nothing) counts as visible, and the rectangle is a pixel wider on each side, for TAA's
jitter and for triangles that cover a pixel's centre from just outside the box's rectangle.

**Two phases.** The depth to test against is only there once the prepass has drawn it,
which is what the culling is meant to save. The trick is that the last frame's depth buffer
is still there (it stays in its read-only layout until this frame's prepass clears it), and
little changes from one frame to the next:

1. Before the prepass, a compute shader builds the pyramid from last frame's depth
   (`occlusion_hiz.comp`, half the depth buffer's size down to 1x1, R32F), and another tests
   each box with *last frame's* camera, the one that depth was seen with
   (`occlusion_cull.comp`). What passes is drawn by the prepass (commands A): roughly what
   was visible last frame.
2. The pyramid is rebuilt from the depth those draws just made, and what phase 1 dropped is
   tested again, now with this frame's camera. What turns out to be in view after all
   (the camera turned, something moved out of the way) is drawn by a second prepass
   (commands B) that loads the depth and normals instead of clearing them.

The lighting pass, OIT and transmission draw what either phase drew (A or B). Phase 2
guarantees the picture: whatever phase 1 wrongly left out is caught against a pyramid of this
frame's own depth, so nothing appears a frame late, and only what's truly hidden behind this
frame's opaque surfaces is left out. Blended and transmissive primitives don't write depth,
so they're tested but never hide anything. The shadow maps and light probes draw everything:
something hidden from the camera still casts a shadow.

Each draw has five commands in a host-visible buffer per frame in flight (`OcclusionFrame`):
A and B, the same two for the velocity prepass (TAA and SSR draw with a vertex offset of 0,
see `draw_queue_pass`), and the final one. The CPU writes their index ranges and the boxes;
the cull shader only writes the instance counts. The first frame, and the first after the
depth buffer is recreated (a resize, a quality change), has no history and draws everything.
`--stats` shows how many primitives in view were culled, read back from the commands once the
frame has finished. `--no-occlusion-culling` draws everything, and must give the same
picture exactly.

## How render passes and barriers work

Every pass that draws triangles runs inside a **render pass**. A `VkRenderPass` describes the
attachments a pass draws into (their formats, and what happens to their contents at the start
and the end) without naming any images; a `VkFramebuffer` binds actual image views to it, at
one size. Pipelines are built against a render pass and work with any pass whose attachment
formats match. So the engine has one render pass per kind of target (prepass, OIT
accumulation, lighting, a shadow cascade, tone mapping, the swapchain) and framebuffers for the actual images: the
screen-sized ones are rebuilt on resize, there's one per swapchain image and one per shadow
cascade layer (`render_pass.c`).

What happens to an attachment's contents is set by its load and store ops:

- **Load**: `CLEAR` (the prepass's depth and normals, each shadow cascade, the OIT targets),
  `LOAD` (the OIT and lighting passes' depth, laid down by the prepass), or `DONT_CARE` when every pixel gets
  overwritten anyway (the HDR target under the sky, the full-screen post-processing passes).
  On phones, whose GPUs render the screen in small tiles kept in on-chip memory, not loading
  saves a full read of the image from memory.
- **Store**: `STORE` to keep the result. `DONT_CARE` would let the GPU throw it away. The
  lighting pass only tests depth, but stores it anyway: auto exposure reads depth afterwards,
  and Vulkan 1.1 has no "leave it as it is" store op.

Render passes can also change image layouts and synchronise with the work around them
(subpass dependencies). The engine doesn't use that: every attachment stays in the layout it
was in before the pass, and all the synchronisation is done by **pipeline barriers** recorded
between passes. A barrier says "these stages of the work before me, writing in these ways, must
be done (and their writes visible) before these stages of the work after me read or write in
these ways", and can change an image's layout at the same time. For example, after the prepass:

```c
image_barrier(cmd, depth, ...,
              /* wait for */  EARLY | LATE_FRAGMENT_TESTS, DEPTH_STENCIL_ATTACHMENT_WRITE,
              /* before */    EARLY | LATE_FRAGMENT_TESTS | COMPUTE_SHADER,
                              DEPTH_STENCIL_ATTACHMENT_READ | SHADER_READ,
              DEPTH_STENCIL_ATTACHMENT_OPTIMAL -> DEPTH_STENCIL_READ_ONLY_OPTIMAL);
```

The stages are the pipeline's steps (vertex input, vertex shader, fragment tests, fragment
shader, colour output, compute, transfer, host...); being precise about them lets the GPU
overlap as much as possible. A stage of 0 in the helpers means "nothing": no earlier work to
wait for, or no later work that waits.

## How Android works

**The activity lifecycle.** A desktop window lives as long as the program; an Android window
doesn't. `android_native_app_glue` (from the NDK) runs `android_main` on its own thread and turns
the activity's callbacks into commands (`android_main.c`). The app starts without a window,
gets one (`APP_CMD_INIT_WINDOW`) and loses it whenever it leaves the screen: home button, another
app, screen off (`APP_CMD_TERM_WINDOW`). The Vulkan surface is made from that window, so it must
be destroyed before the window goes. The renderer then drops the surface and its swapchain
(`renderer_release_surface`) but keeps everything else (device, textures, pipelines, the
scene), and makes a new surface when a window comes back (`renderer_attach_surface`). While
there's no window, or the app doesn't have focus, the loop sleeps until the next event
instead of drawing.

**Pre-rotation.** A phone's screen has one natural orientation, usually portrait. When the
phone is held sideways, something has to turn the image a quarter turn. On desktop GPUs nobody
asks; on phones, if the app doesn't, the display hardware or the compositor does it with an
extra copy of every frame, which costs time and battery. Vulkan tells the app about it: the
surface's `currentTransform` says how the screen is turned, the swapchain is created in the
screen's natural orientation (width and height swapped for 90° and 270°) with that
transform as `preTransform`, and the app draws its image already turned
(`swapchain.c`). The turn goes into the matrix every vertex goes through, as one more
rotation in clip space after the projection:

```
view_proj = R(θ) · projection · view       (R rotates x, y by θ in clip space)
```

The aspect ratio used for the projection is the screen's as the user sees it, not the
image's. Everything that only draws triangles turns with it. The few shaders that go from
a pixel back to the camera's space (rebuilding a position from depth, the skybox's view rays,
SSAO projecting its samples) undo the turn first, with `image_to_camera_ndc` and
`camera_to_image_ndc` in `scene.glsl`; `SceneData.proj` stays unrotated for them. Full-screen
passes that only look at neighbouring pixels (bloom, tone mapping, FXAA) don't care.

**Files.** Shaders and the bundled models and scenes live inside the APK, not on a file system:
`file_read_all` reads relative paths through Android's `AAssetManager` (`file.c`), and the
shader directory is just `shaders`. cgltf reads models through the same function (its file
callbacks, in `gltf_loader.c`), so a `.gltf` inside the APK finds its `.bin` and textures
there too. Absolute paths are ordinary files. `AAssetManager` takes paths as they are, without
folding `..`: a scene's `../assets/models/Fox.glb` must become `assets/models/Fox.glb` before
it asks (`scene_resolve_path`).

**Opening a file.** A phone's files mostly belong to other apps (Downloads, Drive), and an app
can't open them by path. It asks the system's file picker, which hands back a *content URI*,
a handle the app is allowed to read once. Showing the picker and receiving its answer are
Java calls with no NDK equivalent, so the activity is `EngineActivity`, a `NativeActivity`
with a few lines of Java. Holding a finger on the left half makes native code call its
`openModelFile()` through JNI (attaching the native thread to Java first). The picker's answer
arrives in `onActivityResult`, on Android's UI thread; a Java thread copies the file into the
app's cache folder and calls `nativeFileOpened(path)`, a C function registered with
`RegisterNatives`. That runs on the UI thread too, so it only stores the path under a mutex and
wakes `android_main`'s thread, which hands it to the app as `Controls.open_path`, like a file
dropped on a desktop window. Only single-file models work this way: a `.gltf` whose textures
are separate files arrives without them.

**Opening with the engine.** Other apps open a file with the engine by sending the activity an
*intent*: `ACTION_VIEW` for "Open with", `ACTION_SEND` for "Share", with a content URI in it.
The manifest's intent filters say which kinds of file it takes, by MIME type. `.glb` has one
(`model/gltf-binary`), but few file managers know it and call the file
`application/octet-stream`, "some bytes", so the engine has to accept that too and is offered
for any file the phone can't name: the price of being offered for `.glb` files at all.
`launchMode="singleTask"` keeps one engine: a file opened while it runs arrives in
`onNewIntent` instead of starting a second copy. A file can also be what starts the app, before
native code has registered `nativeFileOpened`; `EngineActivity` copies it and holds the path
until native code calls its `nativeReady()`.

**The menu and the back gesture.** The model menu is the engine's own, drawn by the overlay
(`menu.c`), so it looks and works the same on both platforms: rows an eighth of the screen's
short side tall (a finger's width on a phone), pages with a "more..." row when the list is
longer than fits, and a tap, a click or the arrow keys to choose. While it's open, the app
swallows the other controls, so tapping a row doesn't also turn the camera. Back should close
it. Before Android 13, back reaches native code as a key (`AKEYCODE_BACK`), which
`window_android.c` takes only while the menu is open, leaving it to Android otherwise. From 13
on, back is a gesture the system animates (the app shrinks to show what's behind it), so it
must know beforehand whether the app wants it: an app asks with an `OnBackInvokedCallback`.
Native code tells `EngineActivity.setMenuOpen` when the menu opens and closes; Java registers
the callback only while it's open, and the callback calls `nativeBack`.

**Gyroscope look.** A gyroscope measures how fast the phone turns, about its own axes, in
radians a second. Multiplying by the time between readings gives how far it turned, which
goes straight onto the camera's yaw and pitch: turn the phone left and the camera turns left,
as if the screen were a window into the scene. The axes are the phone's in its natural
orientation (portrait), so held sideways they're swapped and negated by how the screen is
turned (`displayRotation()`, from Java; `gyro.h` has the table, unit-tested). Rolling the phone
is ignored, as the camera doesn't roll. The NDK's sensor API delivers readings on
`android_main`'s own looper (as `LOOPER_ID_USER`), 60 a second, and only while gyroscope look
is on and the app is on screen: a running sensor costs battery.

**Errors.** On a desktop, a fatal error prints to the terminal. A phone has no terminal, and
the app would just vanish, so on Android the log also keeps its last 64 messages in memory and
`FATAL` calls a handler before exiting (`log_set_fatal_handler`). The handler saves a report
file, then shows the error on screen. Vulkan may be what failed, so the screen is drawn by
the CPU: the Vulkan surface is destroyed first (a window takes pictures from one producer at
a time), then the window's pixels are locked and written directly (`ANativeWindow_lock`),
with text built from little rectangles (`error_screen.c`). Crashes are harder: after a bad
memory access the process is about to die and may be in any state, with malloc's lock held,
say. Signal handlers (`crash_report.c`) then use only calls that are safe there (`open`,
`write`), write the report, and pass the crash on to Android's own crash reporter.

**Input.** The platform layer turns whatever it has (keys and a mouse, or fingers) into one
`Controls` struct (`window.h`): how far to move along each axis (-1 to 1, so a half-pushed
stick moves at half speed), how much to turn, and a few buttons. The camera and the app only
see `Controls`. On a phone the left half of the screen is a virtual joystick centred wherever
the finger lands, and the right half turns the camera by the distance dragged
(`window_android.c`).

## How shading works

`shaders/mesh.glsl` implements the glTF 2.0 metallic-roughness BRDF (glTF spec, Appendix B).
`mesh.frag` includes it to write the HDR target, `mesh_oit.frag` to write the OIT targets, and
`mesh_transmission.frag` for transmissive surfaces. The material extensions' layers go on top
(see "How material extensions work"):

- **Inputs**: base color, metallic and roughness come from textures times factors. Metals
  have no diffuse color; their base color tints the reflection instead. Non-metals reflect
  about 4% of light head-on (with the usual index of refraction, 1.5), more at grazing angles.
- **Normal mapping**: a tangent frame is built from the vertex normal and tangent. Tangents
  come from the glTF file, or `geometry_compute_tangents` generates them. The normal map then
  tilts the normal within that frame.
- **Sun**: Lambert diffuse plus a Cook-Torrance specular term (GGX distribution,
  height-correlated Smith visibility, Schlick Fresnel), times the shadow factor.
- **Other lights**: the same terms for each point, spot and directional light (see below),
  times the light's shadow factor when it has a shadow map.
- **Environment** (image-based lighting): diffuse light is looked up in the irradiance map by
  the surface normal. Reflections are looked up in the prefiltered map along the reflected
  view direction, at a blurrier mip level for rougher surfaces, then scaled by the BRDF lookup
  table (the "split sum" approximation). The material's occlusion map and the screen-space
  ambient occlusion darken only this part, since the sun has real shadows. With light probes,
  the diffuse part comes from them instead, and they dim the reflections where they see less
  light than the open sky (see "How light probes work").
- **Emission** is added on top, and the result is written to the HDR target in linear light.
  Transparent surfaces end up there too, before tone mapping (see "How transparency works").
- **Tone mapping** (`tonemap.frag`) mixes in the bloom, multiplies by the exposure (see auto
  exposure below), applies
  the Khronos PBR Neutral curve and encodes to sRGB into an 8-bit image, which FXAA then
  copies to the sRGB swapchain (see below).

Lighting is set with a `Lighting` struct (sun direction, color and intensity; environment
intensity; exposure and auto exposure; shadow distance; AO radius and power; bloom strength), which is passed to
`renderer_begin_frame`.

Known approximations: generated tangents aren't exactly MikkTSpace, and only `TEXCOORD_0` is
used: textures laid out on another set are left out. Only the sun and the few lights that get shadow maps are blocked, and screen-space AO only sees what's on screen within its
radius. Without light probes, Sponza's colonnades get as much skylight as the open courtyard:
the light that really reaches them comes through openings several metres away, which only the
probes see. They see it a cell at a time, though, so small things (a statue, a character)
neither cast indirect shadows nor get them.

## How transparency works

A transparent surface lets part of what's behind it through: with "over" blending, the result
is `colour · α + behind · (1 − α)`. Done one surface at a time, that is only right if each is
blended over everything behind it already, so transparent surfaces have to be drawn farthest
first. Sorting whole primitives by distance works for separate objects, but not for two panes
crossing each other, or a glass seen through its own back: different pixels need different
orders.

**Weighted blended OIT** (McGuire and Bavoil, 2013) replaces the order-dependent blend with
two that don't care about order, so every transparent fragment can be added in any order
(`oit.h`):

- Each fragment adds `colour · α · w` to the accumulation target's colour, `α · w` to a weight
  target, and multiplies the accumulation target's alpha (cleared to 1) by `1 − α`.
- That alpha ends up as the **revealage**: how much of the background shows through all the
  layers, `∏(1 − αᵢ)`. That part is exact, whatever the order.
- The colour sum divided by the weight sum is the layers' **average colour**, weighted by
  their alphas and by `w`. Order is lost here: the average treats all layers alike, where over
  blending lets the front one dominate. The weight `w` grows steeply as fragments get closer
  to the camera, so nearer layers count for more, which is usually right.
- A full-screen triangle at the end of the lighting pass blends that average over the opaque
  picture, with coverage `1 − revealage` (`oit_composite.frag`).

With one layer it gives exactly what over blending gives. With several of similar colour, or
far apart in depth, it is close; with very different colours at similar depths, the result is
a mix rather than the front one. It never pops when the camera moves, which sorting does when
two primitives swap order.

Details that matter:

- **The weight**: `w = α · clamp(0.03 / (10⁻⁵ + z⁴), 0.01, 3000)` (the paper's equation 9),
  with `z` the view depth in units of how far the scene reaches from the camera
  (`scene.oit.x`), so that the same curve suits a room or a fox 100 units long.
- **Overflow**: the targets are 16-bit floats, whose largest value is 65504. A bright HDR
  colour times a weight of 3000 would overflow, so colours are squeezed into 0..1 by
  `c / (1 + max(c))` before they are added, and stretched back by `c / (1 − max(c))` after
  averaging. For one layer this is exact; for several it leans slightly towards the darker
  ones.
- **One blend mode for both targets**: the paper keeps `α · w` in the accumulation target's
  alpha and the revealage in a separate target, which needs different blending per attachment
  (the `independentBlend` feature, optional and missing on some phones). Here both targets add
  up their colour channels and multiply their alpha, and the sums are laid out to fit.
- **When**: the accumulation runs after the depth prepass, before lighting, tested against the
  prepass depth so opaque surfaces hide what's behind them. Frames with no transparent
  primitive in view skip it, and the low preset sorts instead: the two extra targets cost
  memory bandwidth, a phone's tightest limit.

Compare the two on the demo scene's glass, or any model with crossing transparent surfaces:
`./build/engine --no-oit` sorts.

## How material extensions work

glTF's core material is one layer: a base colour that is either metal or not, with a roughness.
Extensions add what that can't describe. Each is off unless a material uses it, and a material
that uses none shades exactly as before (`mesh.glsl`, `Layers`).

- **Index of refraction** (`KHR_materials_ior`): how strongly a material bends light. It also
  sets how much a non-metal reflects head-on: `((n − 1) / (n + 1))²`, 4% for the usual 1.5,
  more for gems, less for water.
- **Clear coat** (`KHR_materials_clearcoat`): a thin clear varnish over the surface, like car
  paint or lacquered wood, with its own roughness. It's a second, colourless GGX reflection
  on top. What it reflects (Fresnel: little head-on, most at grazing angles) never reaches the
  layers below, which are dimmed by as much. It follows the geometry, or the base's normal
  map when the file says the coat shares it: a normal map of its own would take one more
  sampler (see below).
- **Sheen** (`KHR_materials_sheen`): the soft rim of light on velvet and other cloth, from
  fibres standing up from the surface. They catch light at grazing angles, so the sheen's
  microfacet distribution ("Charlie", Estevez and Kulla) favours facets seen edge-on, the
  opposite of GGX. How much light the sheen reflects over all directions depends only on the
  view angle and its roughness, so it's computed once, with the split-sum BRDF table, into that
  table's spare blue channel (`brdf_lut.comp`); it takes the layers below their share. Its
  environment light comes from the prefiltered map at the sheen's roughness.
- **Transmission** (`KHR_materials_transmission`): light that goes through a non-metal instead
  of being scattered back out, like glass. Alpha blending can only fade a surface out evenly.
  Glass instead tints what's behind it by its colour, blurs it when frosted, and bends it. So
  transmissive surfaces are drawn last, over a copy of the finished picture (`transmission.h`).
  - The copy has mips, each half the size of the one before. A rough surface reads a blurrier
    mip, more so the more its index of refraction bends light.
  - What it lets through is scaled by `1 −` what it reflects, and tinted by the base colour.
  - Lights behind the surface shine through it towards the eye. The surface's own
    microfacets refract them, which mirroring the light through the surface turns into the
    reflection case. Through smooth glass, a light is a small sharp spot; through frosted glass
    it spreads into a glow, which is what lights the Lamp's shade from inside.
  - Transmissive surfaces stay out of the depth prepass, the shadows and the light probes,
    like blended ones.
- **Volume** (`KHR_materials_volume`): a transmissive surface can be the skin of a solid
  object, `thickness` deep. Rays bend entering it (`refract`, by the index of refraction) and
  come out further along, so the copy is read where that exit point lands on screen, which
  shifts and magnifies what's behind. Inside, light is absorbed exponentially with distance
  (Beer and Lambert's law): after `attenuationDistance` it has become `attenuationColor`, so
  thick parts look deeper in colour.
- **Texture transforms** (`KHR_texture_transform`): a texture can be moved, turned and scaled
  on the surface, to tile it or to use part of an atlas. Each slot carries the 2×3 matrix in
  the material's uniform buffer, and the shader applies it to the coordinates
  (`material_uv`). It is the identity, exactly, for textures without one.
- **Emissive strength** (`KHR_materials_emissive_strength`): emission brighter than the
  emissive factor's 0..1 allows, for HDR glow.
- **Iridescence** (`KHR_materials_iridescence`): the shifting rainbow colours of a soap bubble
  or an oil film. A film a few hundred nanometres thick sits on the surface. Light reflected
  off its top meets light reflected off its bottom, which travelled further; depending on that
  difference, some wavelengths add up and others cancel. The difference grows with the film's
  thickness and with how steeply light crosses it, so the colour changes with the view angle.
  The shader evaluates Belcour and Barla's model (`thin_film_fresnel`): Fresnel at both
  interfaces, then the phase difference for red, green and blue, folded in with a Gaussian
  fit of how the eye sees colour, which avoids summing over the spectrum. That gives a
  coloured Fresnel term, worked out once per pixel from the view angle (not per light: a
  fair approximation, as the film's colour depends mostly on the view). It replaces the plain
  Fresnel in proportion to the iridescence factor, for the lights and the environment alike.
  The thickness texture's green channel picks between the minimum and maximum thickness.
- **Anisotropy** (`KHR_materials_anisotropy`): brushed metal, where fine parallel scratches
  stretch highlights across the brushing direction. GGX gets two roughnesses, one along the
  tangent (the brushing direction, turned by the material's rotation and the anisotropy
  texture's red-green direction) and one across it (`ggx_anisotropic_distribution`, with
  the matching visibility term). Along the scratches the surface is as rough as the
  material says; across them, rougher in proportion to the strength squared, as the glTF
  specification asks. The environment can't be prefiltered for every direction, so the
  reflection reads the usual map along a normal bent towards the brushing direction, an
  approximation from Frostbite's and Filament's renderers that gives the same stretched look.

**Sixteen samplers.** Every texture a fragment shader can see counts against
`maxPerStageDescriptorSamplers`, and Vulkan only promises 16: some phones have no more. The
scene's set 0 uses 9 (the environment maps, the shadow maps, AO, the probe grid and the
transmission copy), the five core material textures 5, so the extensions get two between
them. glTF already plans for this: the clearcoat texture's red channel and the clearcoat
roughness texture's green, or the transmission texture's red and the thickness texture's
green, can be one image, and often are. The loader packs those four channels into one texture
(`MATERIAL_TEXTURE_LAYERS`: clear coat, its roughness, transmission, thickness), and the sheen's
colour and roughness into another. Iridescence and anisotropy have no slot of their own: the
iridescence factor and thickness maps take the layers texture's first two channels when the
material has no clear coat, or the last two when it has no transmission, and the anisotropy
map takes the sheen's slot when there is no sheen. A material that would need more keeps the
factors and loses the maps, with a warning in the log (none of the sample models does). When they come from different images, it decodes them,
scales them to the largest one's size and copies the channels across (`pack_textures`). A
`_Static_assert` in `renderer.c` keeps the count honest.

**Limits.** A transmissive surface seen through another one isn't there: the copy was made
before either was drawn. Thickness is in the model's units, without its nodes' scale. Lights
shining through a thick volume aren't bent by it. Iridescence's colour is worked out for the
view angle only, not for each light's half vector. Screen-space reflections replace the
environment reflection with the base layer's plain Fresnel, leaving out iridescence and
anisotropy as they leave out the clear coat and sheen. Not yet: `KHR_materials_specular` and
dispersion.

The Khronos sample models show each one: `ClearCoatTest`, `SheenChair`, `TransmissionTest`,
`TransmissionRoughnessTest`, `IORTestGrid`, `AttenuationTest`, `DragonAttenuation`,
`TextureTransformMultiTest`, `IridescenceSuzanne`, `IridescentDishWithOlives`, `IridescenceLamp`,
`AnisotropyBarnLamp`, `AnisotropyStrengthTest`, `AnisotropyRotationTest` and `AnisotropyDiscTest`
(`tools/fetch_sample_models.sh NAME`).

## How lights work

Besides the sun, a frame can have any number of lights (`light.h`), following glTF's
`KHR_lights_punctual`: **point** lights shine in every direction, **spot** lights within a cone,
**directional** lights like a second sun. Add them with `renderer_draw_light` between
`renderer_begin_frame` and `renderer_end_frame`. A glTF file's lights come with the model:
`renderer_draw_model` places them by their nodes, so they follow its transform and, when posed,
its animation.

- **Falloff**: point and spot light falls off with the square of the distance, the physically
  correct rate, times glTF's window `clamp(1 - (d / range)^4, 0, 1)`, which brings it smoothly
  to exactly zero at the light's range. Lights without a range get one where they fall below
  an illuminance of 0.01 (the demo's sunlit floor gets 3.5), so nothing has to light the whole
  world.
- **Spot cone**: full strength within the inner angle, none beyond the outer, with a smooth
  (squared) transition between, as glTF specifies.
- **Units**: intensities are taken as they are. A point light of intensity 1 lights a surface
  1 m away, facing it, as brightly as a directional light of intensity 1 does, and the default
  sun is 3.5. glTF intends candela and lux, so files made with physical values are far brighter
  than the demo; auto exposure takes care of that.
- **Culling**: at the end of the frame, each light whose range (as a cube around it) is
  entirely out of view is dropped, and the rest (up to 1024) are written to a per-frame storage
  buffer, with the list of those that reach each part of the view: see "How clustered lighting
  works" below.
- **The sun**: other directional lights cast no shadows, so a model's first directional
  light, if it has one, replaces the default sun, keeping its shadows (`take_model_sun` in
  `app.c`). Point and spot lights can have shadows: see "How shadows work".

## How clustered lighting works

A point or spot light reaches only as far as its range. With a handful of lights, every pixel
can simply try them all; with hundreds, nearly all of that work gives zero. Clustered shading
(Olsson, Billeter and Assarsson 2012) finds, once per frame, which lights can reach each part of
the view, so that a pixel only looks at those (`light_clusters.c`, `light_cluster` in
`scene.glsl`).

1. **The clusters**: the image is cut into 16 × 9 tiles, and each tile's stretch of view into
   24 slices of depth, 3456 cells in all. The slices are spaced exponentially between the
   camera's near and far planes (each is the same factor deeper than the one before): near the
   camera, where a light covers many pixels, they're thin, while a far slice holds a lot of
   depth but few pixels. A pixel's slice is `log(depth) * a + b`, with `a` and `b` worked out
   on the CPU from the near and far planes.
2. **Which clusters a light touches** (on the CPU, every frame): the light's sphere of reach is
   put in a box lined up with the camera, and the box's eight corners are projected onto the
   image. Their rectangle gives the tiles, the sphere's nearest and farthest depths the slices.
   A sphere that reaches the camera's plane could be anywhere on the image (and projecting
   points behind the camera means nothing): it gets every tile. This is conservative: a cluster
   in a corner of the box may miss the sphere, which only costs that cluster's pixels a light
   that gives nothing. Directional lights reach everywhere, so every cluster lists them.
3. **The lists**: each cluster's lights are counted first, so that the lists can be laid out
   one after another in one array, then filled light by light, which keeps every list in light
   order. That matters for a pixel-exact result: floating-point sums depend on their order, and
   a light that is skipped would have added exactly zero (its window is zero beyond its range),
   so the picture is the same, to the bit, as when every pixel tried every light. The array goes
   into the light buffer after the lights: a word per cluster (where its list starts in the low
   20 bits, how long it is in the rest), then the lists.
4. **Shading**: a fragment takes its tile from `gl_FragCoord` and its slice from its view
   depth, reads its cluster's word, and loops over that list. The fog's march does the same at
   each step (its ray stays in one tile and goes deeper through the slices), and so does each
   particle, from where it lands on the image.

The CPU's share costs little: each light visits only the clusters in its range. Small margins
(a thousandth of the depth, a ten-thousandth of the image) cover the difference between the
CPU's and the GPU's floating point at the cells' edges. The lists hold up to 131072 entries a
frame (512 KB); more are dropped with a warning. A unit test checks that every point of many
random spheres lands in its light's clusters, and the lists against a brute-force count.

To see it, `--lights N` adds N small coloured point lights that wander low over the scene,
spaced evenly (by the Halton sequence) and each reaching one and a half times the spacing, so a
point sees about seven of them. They cast no shadows: 16 shadow layers would go nowhere among
hundreds. On Sponza with `--lights 400 --night`, a frame on lavapipe takes 280 ms against 630
when every pixel tries all the lights in view, for the same picture.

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

The shaders don't write the cube maps themselves: each writes a plain array of six 2D images,
which is then copied into the cube map. The cube maps then never need storage usage, which
lets a driver keep them in its compressed, faster-to-sample layout.

The maps are sampled with their own sampler: trilinear, clamped, and without anisotropic
filtering, which only helps textures seen at grazing angles.

The four maps sit in four consecutive bindings of the scene's descriptor set, and each binding
gets its own `VkWriteDescriptorSet`. Vulkan allows one write with `descriptorCount = 4` to
spill over from binding to binding. On one phone (Adreno 618) only the first map was then
found: the diffuse sky light worked while the sky, the reflections and the BRDF table read
black. A compute shader reading the maps back on that phone found the data fine, so the
fault was in how the draw found them, and the single spilling write was the one unusual
thing there.

Panoramas are 32-bit float `.hdr` files. They are converted to 16-bit floats before upload
because Vulkan doesn't guarantee filtering for 32-bit float images. The brightest pixel is
taken to be the sun. With `--env`, the directional sun points there but is off by default,
because the panorama already contains its light. Add it with `--sun-intensity N` to get
shadows. The Khronos panoramas have clipped suns that carry almost none of the real sun's
energy, so extracting the sun from them wouldn't give a usable light.

The procedural sky has no sun disk in it. The skybox shader draws the disk where the
directional light comes from, so the sun's light isn't counted twice.

## How light probes work

The environment map lights every surface as if it stood in the open: the floor of a covered
colonnade gets as much skylight as the roof above it. SSAO darkens creases a few centimetres
deep, but it can't know that a whole arcade is roofed over. And nothing lights the underside of
a balcony with the sunlight that the floor next to it bounces up. Both are *indirect* light,
light that has bounced or been blocked on its way, and working it out for every pixel every
frame is what ray tracing is for. Light probes work it out ahead of time at a few points, and
blend between them.

**What a probe records**: the light arriving at one point from every direction. To bake one,
the scene is drawn six times from the probe's position, once per face of a cube (90° views, so
together they see everything), into 16×16 tiles. What it sees is shaded by the usual mesh
shader (`mesh.glsl` with `PROBE` defined, in `probe.frag`): lit by the sun, with shadows, and
by the light the previous round of probes recorded. Where nothing was drawn, the probe sees the
sky. A surface's back is drawn black and flagged, for the validity test below.

**Summing it up** (`probe_sh.comp`): a surface only needs its *irradiance*, the light from
every direction weighted by how squarely it arrives (the cosine of its angle to the normal),
and that's smooth: it changes slowly with the normal. First-order spherical harmonics (L1 SH)
are enough for it: a constant plus a term that grows like a cosine towards one direction. For
each colour channel, four numbers. Weighting by the cosine has a closed form (Ramamoorthi and
Hanrahan, 2001), and a surface facing `n` receives

    E(n) / π = a + dot(b, n),   a = Σ L dω / 4π,   b = Σ L ω dω / 2π

summing over the probe's cube texels: their light `L`, their direction `ω` and their share of
the sphere `dω` (smaller towards a face's corners). Divided by π, it's exactly what the
irradiance map holds, so the shading can use either. One workgroup per probe sums its 1536
texels in shared memory and writes four texels into the grid image: `a` and the validity, then
`b` for red, green and blue.

**What each probe can see**: the bake also writes each fragment's distance from the probe into
the atlas's alpha (in units of the grid's spacing; negative for the back of a one-sided
surface, and the clear value, 10⁴, for the sky). The same dispatch turns that into a small
distance map per probe, as DDGI does (Majercik et al., 2019): 16×16 texels covering the whole
sphere through the *octahedral mapping* (fold the sphere onto an octahedron, |x| + |y| + |z| = 1,
and unfold its lower half over the corners of the square). Each texel keeps the mean distance
to the nearest surface over its small cone of directions (3×3 lookups into the cube faces) and
the mean of its square, capped at 4 cells. A one-texel border copies the opposite side of the
edge it touches (an edge of the octahedral square meets itself mirrored), so bilinear filtering
wraps across the edges. These 18×18 blocks sit under the irradiance texels, in the same grid
image (288×832 RGBA16F, 1.8 MiB, three of them).

**The grid** fills the model's bounding box with up to 512 probes, at the centres of cells as
close to cubes as the budget allows (Sponza: 12×5×8, 2.5 m apart). Probes on the box's faces
would often sit inside the floor or a wall.

**Bouncing**: the first round sees surfaces lit by the sun only (and the sky directly). The
second sees them lit by the sun and by the first round's probes, so sunlight has bounced twice
and skylight once by the time a surface reads the probes. More rounds change little: each
bounce keeps only the surfaces' albedo, about half, of what's left, and spreads it out.

**Shading with them** (`probe_irradiance` in `probe_grid.glsl`): a point reads the eight probes
around it and blends them by distance, as trilinear filtering would, with three more weights:

- **Behind the surface**: a probe behind the surface, maybe on the other side of a wall, saw
  different light. Each probe is weighted by `((1 + cos)/2)²` of the angle between the
  surface's normal and the direction to the probe (as DDGI does), and the lookup point is
  moved a quarter of a cell off the surface.
- **Validity**: a probe inside a wall or a column sees the backs of its faces. If more than
  about 20% of its view is back faces, it's left out (its weight fades from 10% to 30%).
- **Visibility**: the probe's distance map, read (bilinearly) in the direction of the point,
  gives the mean distance `m₁` it saw that way and the mean square `m₂`. A point nearer than
  `m₁` is in view. One further away is probably behind something, and Chebyshev's inequality
  bounds how likely it is to be in view all the same by `σ² / (σ² + (r − m₁)²)`, with the
  variance `σ² = m₂ − m₁²`, as in variance shadow maps: steep behind a flat wall (small
  variance), gentle at a column's silhouette, where the cone saw both near and far. Cubed,
  and with a small floor on the variance, as 16-bit moments are coarse. This is what stops a
  probe on the far side of a thin wall from lighting it: such a probe can be close enough to the
  wall to get a fair "behind the surface" weight, yet it sees the wall nearer than the point.

That's 32 texel reads per pixel, written out rather than filtered by the hardware so the
weights can be applied, plus a filtered read of each probe's distance map. The probes replace the irradiance map's diffuse light; reflections
still come from the environment map, which can't know the sky is hidden, so they are dimmed
by how much less light the probes saw than the open environment would give ("specular
occlusion").

**When they bake**: when a model loads, and again when the sun or the environment changes.
Baking spreads over frames, 16 probes a frame on high and 4 on medium (each is 6 renders of
the scene); with Sponza's 480 probes and two rounds that's 60 frames on high. The grid in use
only switches when the new one is complete, so nothing flickers. While baking, the scene is
lit as before (the previous grid, or the environment map). The bake draws with its own shadow
map over the whole box, as the cascades follow the camera and wouldn't cover what a probe
sees behind it. Point and spot lights aren't baked: they move and switch, and the bake would
start over each time. The demo scene has no probes: it's out in the open, where the
environment map is right.

**What it looks like**: in Sponza, the colonnades lose most of the skylight they had, and are
lit by the light the courtyard bounces into them, warmer, while the courtyard's shade is blue
from the sky. The scene is darker overall, so auto exposure opens up (Sponza's correction goes
from about +1.5 EV to about +5) and the sunlit floor looks brighter beside the shade, as in a
photograph. Compare with I, or `--no-probes`.

**What it can't do**: the grid is coarse. Small things (a statue, a character) neither cast
indirect shadows nor get them. Visibility is only as sharp as a distance map texel (about 22°):
where a wall ends close to a probe, a little light can still get round its edge. To see what it
does, the leak test is a closed room (a thin wall, a roof, no door) beside a sunlit yard: without
visibility its wall glows with the yard's light (mean 5.9 out of 255), with it the room is black
(0.005). Light from
probes is also smooth: L1 can't hold a sharp change of direction, such as light from one narrow
window.

## How shadows work

`shadows.c` implements cascaded shadow maps for the sun:

- **Cascades**: the camera's view, up to the shadow distance, is cut into 4 slices (split
  halfway between even and logarithmic spacing). Each slice gets a 2048² layer of one depth
  array image, rendered with an orthographic projection looking along the sun. Close
  shadows get fine detail and distant ones coarser detail. The quality presets use fewer
  and smaller cascades (low: 2 of 1024²): the shader gets the count in `scene.shadow.x`, and
  the unused layers are never drawn or read.
- **Stable fitting**: each cascade covers the bounding sphere of its slice, whose size
  doesn't change as the camera turns, and its position is snapped to whole texels. Without
  this, shadow edges would shimmer and crawl whenever the camera moves.
- **Depth range**: each cascade's near plane is pulled back to the edge of the queued models'
  bounds, so casters between the sun and the slice still land in the map.
- **Shadow pass**: positions only, no fragment shader, except for alpha-masked materials,
  which discard their cut-out parts. Primitives whose bounds miss a cascade are culled.
  Both faces are rendered, with a slope-scaled depth bias. Blended materials cast no shadow.
- **Lookup** (`mesh.glsl`): pick the cascade by view depth, offset the position along the
  surface normal by about a texel (against "shadow acne"), then take 3×3 hardware-filtered
  depth comparisons for soft edges. In the last 10% of a cascade the result fades into the
  next cascade, and past the shadow distance into no shadow, so there are no visible seams.

`--show-cascades` tints the cascades red, green, blue and yellow.

Point and spot lights get shadow maps too, from a second depth array image of 16 layers
(1024² on high, 512² on medium, none on low):

- **Which lights**: each frame, the lights that can reach the view are ranked by roughly how
  bright they are at the camera (peak intensity / (1 + distance²)), and handed layers in that
  order until the 16 are used. A spot light takes one layer, a point light six. The rest stay
  unshadowed, which is hard to notice for dim or distant lights. `GpuLight.shadow` tells the
  shader a light's first layer, or −1.
- **Spot lights**: a perspective projection from the light along its axis, just wide enough
  for the outer cone. Spots wider than about 115° would need a projection so wide that its
  texels stretch badly, so they are shadowed like point lights.
- **Point lights**: six 90° perspective views along +X, −X, +Y, −Y, +Z and −Z, the faces of a
  cube around the light. Each face is widened by 3 texels so the soft-edge taps near a face's
  border still land inside it. The shader picks the face by the largest component of the
  direction from the light, as a cube map lookup would. (Separate layers rather than a cube
  map keep one sampler, one pipeline and one render pass for every shadow map.)
- **Rendering**: the same depth-only pipelines, render pass and slope-scaled bias as the
  cascades, culled against each layer's frustum. Primitives whose bounds hold the light
  itself are skipped: they are the lamp's bulb or shade, which would otherwise shadow
  everything.
- **Lookup**: a perspective map's texels grow with distance from the light, so the normal
  offset against acne scales with that distance. Four taps half a texel apart, each a
  hardware 2×2 comparison, give soft edges. A light far from any shadow layer costs one
  branch per pixel.
- **Keeping layers**: a lamp that doesn't move, over furniture that doesn't move, would draw
  the same depths every frame. Each layer keeps a fingerprint of what it was last drawn with: a
  64-bit hash (FNV-1a) of its view matrix and, for every caster in it, the primitive, its
  material, its buffers and its world matrix (`layer_signature`). Next frame, the same
  fingerprint means the same depths, so the layer isn't drawn: only the ones that changed get
  a barrier and a render pass, the image staying in the layout the shaders read between
  frames (it used to be discarded and redrawn whole each frame), and when nothing changed the
  pass records nothing at all. `--stats` shows how many layers were drawn. A skinned or
  morphed caster changes its vertices in place, which no fingerprint of the draw sees, so a
  layer with one is drawn every frame; a model that goes away forgets every layer (the next
  one may get its buffers and addresses), as does reloading the shaders. Layers are handed out
  again every frame, so a light that moves to another layer simply finds a fingerprint that
  isn't its own and draws. The kept depths are exactly the ones a redraw would give, so the
  picture is the same with `--no-shadow-cache`.
- **Keeping cascades**: the sun's cascades are kept the same way, each with a fingerprint of
  its view, the box its casters are culled against and its casters. They follow the camera,
  but in whole texels: a cascade's centre is snapped to its texel grid, across and (since
  keeping them) along the light, so a camera that moves less than a texel leaves its matrix,
  and so its fingerprint, exactly as it was. A still camera over a still scene draws no
  cascade at all (the chess scene's shadow pass takes 0.0 ms), and a slowly moving one keeps
  the far cascades, whose texels are large, for a few frames at a time. `--stats` shows how
  many were drawn.

## How volumetric fog works

Air with fog or dust in it takes a little of the light passing through it out of its way and
sends it off in other directions. Two things follow, and fog effects need both: what's behind
the air dims (fog hides distant things), and light arriving from the side is turned towards
the camera (fog glows where light passes through it). Where an object blocks the light, the air
in its shadow has nothing to send on, so it stays dark: the bright and dark streaks are light
shafts.

**The medium**: the air here is uniform. Per unit of distance it scatters a fraction σ (the
density) of the light passing through it, so over a distance d a fraction e^(−σd) gets through
(the transmittance). `--fog AMOUNT` sets σ to AMOUNT divided by the shadow distance, which fits
the scene: the same amount looks about as thick in a room as on a plain.

**Marching** (`fog.comp`): for each pixel, a ray goes from the camera to the surface that the
depth buffer shows (or to the shadow distance, for the sky and for anything farther). It is cut
into steps. At each step's point the shader adds up the light arriving there:

- the sun's colour, if the cascade shadow map says the sun reaches the point (one depth
  comparison per step);
- each point and spot light's colour with its inverse-square falloff, spot cone and shadow map;
- the sky's light, roughly the same from every direction (from the irradiance map). Where the
  sun's shadow covers the point, it's usually under something that hides most of the sky too
  (a roof, an arcade), so there only a third of it counts. Without that, the sky lights the
  air under a roof as much as in the open, and indoors the fog looks flat.

Scattered light doesn't go off evenly in every direction: tiny droplets mostly send it
onwards, nearly the way it was going. The **phase function** says how much goes each way: here
Henyey–Greenstein, with anisotropy g (`--fog-anisotropy`, 0.6 by default; 0 is even, nearer 1
more forwards). So looking towards the sun, the haze glows around it, and the shafts are
brightest seen from inside them.

Each step's light L reaches the camera dimmed by the air between, the transmittance T so far:
the step adds `T · L · (1 − e^(−σ·step))`, then T is multiplied by `e^(−σ·step)`. Integrating the
step exactly like that (Hillaire, 2015), rather than adding `σ · step · L`, keeps the result
right however thick a step is. The march stores the light it collected and the final T.

A step that lands right next to a light would count it at 1/d² of that point for its whole
length: a bright speck that the upsample smears into a blob. A step can't resolve distances
shorter than about half its length, so no light counts as closer than that.

**Cheaper than it looks**: the march runs at half resolution, with 32 steps on high, and at a
quarter with 16 steps on medium (low has no fog). Steps a fixed distance apart leave bands at each step; instead each
texel of a 4×4 tile starts its steps at a different fraction of a step (a Bayer dither pattern).
`fog_upsample.comp` averages each pixel's 4×4 neighbourhood of half-resolution texels, which is
exactly one tile: every pixel then has the samples of 16 different offsets, as if it had taken
16 times the steps, and the pattern is gone. As in the SSAO blur, texels whose depth is far
from the pixel's are left out, so the fog in front of a near object doesn't spill onto the
background beside it, and the reads are `textureGather`s of 2×2 blocks.

On a phone the march was still the frame's most expensive part (75 ms on medium, against 56
for all the lighting), so medium does less of it: one texel per 4×4 pixels instead of 2×2
(fog changes slowly across the picture; the 4×4 average then spans 16×16 pixels, which softens
the shafts' edges), and only the sun's shadow map at each step. Point and spot lights still
light the fog, but as if nothing stood in their way: with five lights, that was five of every
six shadow lookups. The shadow lookups are switched off with a specialization constant (see
"How shader variants work"), so their code isn't even in the shader that runs.

**Compositing** (`fog_composite.frag`): at the end of the lighting pass a full-screen triangle
blends the result over everything: `colour · T + scattered light`, with premultiplied blending
(`src + dst · (1 − src alpha)`, the shader writing `1 − T` as alpha). Transparent surfaces were
drawn before it, and the fog in front of them was measured to the opaque surface behind: a
little too much fog on them, which is hard to see since fog changes slowly with distance. It
goes into the HDR target before auto exposure and bloom, so the bright haze is measured and
glows like everything else.

**Height and patches** (`fog_density` in `fog.comp`). Real mist sits low: it settles in valleys
and over water, and thins out with height roughly exponentially. With `--fog-height H` the
density above the scene's ground falls by e every H times the scene's height:
`σ(p) = σ · e^(−max(y − ground, 0) / falloff)`. And fog is rarely even: `--fog-noise A` moves
part of it into patches, read from a 32³ noise texture that repeats seamlessly (`fog.c`'s
`create_noise`: value noise, random values on a lattice blended smoothly in between, three
octaves of it, made once on the CPU), stretched over the fog's reach so a patch is a few metres
across in Sponza. The noise's middle values are stretched out to 0 and 2
(`mix(1, 2 · smoothstep(0.35, 0.65, n), A)`), which keeps the average the same but makes clear
gaps and thick billows instead of a faint mottling: a ray through dozens of patches averages
most of the variation away, so it has to be strong to show. The wind slides the texture along,
mostly sideways and a little upwards, so the patches also change shape as they move through
the noise's third dimension. The step's density is then taken at its point, as if constant over
the step. With both off, `σ(p)` is σ itself and the picture is the same as before they existed.
One trilinear read per step costs less than working the noise out in the shader, which a phone
would feel at every step of every ray; on lavapipe the height and the noise each add about a
fifth to the march.

Try `--fog 1.5 --sun 0.2,0.2,-1` on the demo scene (looking towards a low sun), or on Sponza
`--fog 1.5 --camera -9,1.6,-0.3,95,8 --sun 1,0.7,0.1`. On the LightsPunctualLamp test model,
`--fog 0.1 --night` is plenty: its studio lights are very bright and right by the camera.
Sponza with `--fog 3 --fog-height 0.15 --fog-noise 1` fills the floor with drifting mist under
clear air.

## How particles work

A particle is a tiny thing with a position, a velocity, an age and a colour: smoke is a few
hundred soft grey discs that rise, grow and fade; sparks are a few hundred glowing specks that
fall and bounce. Each on its own is trivial, but a system has hundreds or thousands, and
updating them on the CPU means sending them all to the GPU every frame. Here they live in a
storage buffer on the GPU from start to end (`particles.c`): the CPU only sends the emitter's
settings, 128 bytes of push constants, once a frame.

**A life**: each particle (64 bytes: position and size, velocity and age, colour and opacity,
lifetime and a few random numbers) waits, is born at the emitter, lives for its lifetime, then
is born again. Its first wait is a different fraction of the longest lifetime for each one (its
index times the golden ratio, wrapped to 0..1, which spreads any number of them evenly), so a
system starts emitting right away at its steady rate, count ÷ average lifetime per second.
Being born means a new position in a ball around the emitter, a velocity with a random part, a
lifetime and a rotation, all from a hash (PCG) of the particle's index and how many lives it
has had: no random state to keep, and every life is different.

**Moving** (`particles.comp`, one thread per particle, after the depth prepass): the velocity
gains the constant acceleration (gravity, or smoke's buoyancy) and loses a fraction to drag,
then the position moves by the new velocity (semi-implicit Euler, which stays steadier than
moving first). A frame's time is cut into steps of at most 1/60 s, and a slow frame counts as
0.1 s at most, so a hitch doesn't throw particles through the floor.

**Collisions, in screen space**: after each step, the particle's position is projected onto the
screen, and the depth buffer gives the surface there. If the particle is now behind it, but by
less than a small thickness (a quarter of its size plus twice the distance it just moved), it
has hit that surface: the prepass's normal there says which way it faces. The part of the
velocity going into the surface turns around, scaled by the emitter's bounce (0.45 for the
sparks); the rest loses a fifth to friction; and the particle stays where it was. This costs
two texel reads and knows nothing about what isn't on screen: particles out of view, or behind
something else, fall through.

**Lighting**: each particle is lit once, at its centre, in the compute shader, the way the fog
lights each step of its march (both include `volume_light.glsl`): the sun where its shadow map
says it gets through, each light with its falloff and shadow map, weighted by the
Henyey–Greenstein phase function (smoke scatters a little forwards, g = 0.3), plus light from
all around: the sky, a third of it in the sun's shadow, or where light probes are baked, the
average of the eight around the particle. The fog's phase function spreads the light over the
whole sphere (1/4π per unit of solid angle), right for thin air; a puff is thick, light bounces
around inside it, and about as much comes out as off a matte surface (1/π), so the direct light
counts four times. The colour is stored with the particle, so drawing it costs nothing more.
Glowing particles (sparks) skip all that: their colour times a strength.

**Drawing** (`particle.vert`, `particle.glsl`): one draw per system with six vertices per
particle and no vertex buffer: `gl_VertexIndex / 6` is the particle, `% 6` the corner of two
triangles. The corners are placed along the camera's right and up directions (the first two
rows of the view matrix), turned by the particle's rotation: a billboard, always facing the
camera. A particle that isn't alive has size 0, its six corners meet, and the triangles cover
nothing. Sparks are stretched along their velocity on screen, head at the particle and tail
behind, the way a camera's exposure smears something fast into a streak. The fragment shader
draws a disc, densest in the middle ((1 − r²)²), with two sizes of value noise for smoke, or
a flipbook's frame (below).

**Soft particles**: where a sprite cuts into the floor, its flat edge would show as a hard
line. The fragment shader reads the depth buffer at its own pixel, turns both depths into
distances from the camera plane, and fades the particle out over its radius in front of the
surface. Depth is the depth attachment of the pass at the same time, which Vulkan allows in the
read-only layout (`DEPTH_STENCIL_READ_ONLY_OPTIMAL`) as long as nothing writes it.

**Blending**: overlapping particles are the case sorting does worst: thousands of them, with
their order changing every frame. With OIT (medium and high) they go into the same
accumulation targets as the blended surfaces, after them, where order doesn't matter, and
their colours average in with the glass behind or in front of them. On low (or with
`--no-oit`) they're blended over the picture in buffer order, unsorted: wrong where they
overlap, but cheap, and the low preset only draws half of each system.

**Sharing between frames**: the buffers are written by one frame's simulation while the
previous frame's draws may still be reading them, and read by the next simulation. A memory
barrier before the dispatches waits for both (vertex shader and compute stages, shader writes
visible to compute reads and writes), and one after makes the new state visible to the
vertex shader.

Try the demo scene (smoke where the spot light sweeps, sparks off the orange light, bouncing on
the floor), with `--fog 1.5`, or Sponza with probes:
`--smoke -2,0,0 --camera -9,1.6,-0.3,95,8 --sun -0.5,1,0.15`.

### Flipbooks

A disc with noise makes a passable puff, but not a flame: fire has a shape (wide at the base,
licking up into tongues) that changes as it burns. A **flipbook** is the film-strip answer: a
sprite sheet, a grid of frames, each a moment of a particle's life, and the particle shows one
after another. The vertex shader picks the frame from the particle's age: with
`flipbook_fps = 0` all the frames play once over its life (a flame flares up and dies, a puff
billows out), otherwise they loop at that rate, each particle starting on a random frame so
they don't flicker in step. It passes the fragment shader two frames' texture coordinates and
how far it is between them, and the fragment shader blends the two: 64 frames then play
smoothly however long the particle lives, instead of stepping from one to the next.

The texture's alpha is the shape, replacing the disc; its colour multiplies the particle's (its
glow, or the light it was lit with), so a grey smoke sheet can be tinted, and a fire sheet keeps
its own colours. A particle that doesn't spin is born upright (flames point up), one that does
at a random angle. Each system binds its flipbook in its own descriptor set, next to its
particles (a system without one binds a single white texel): the fragment shader then sees set
0's nine images, the depth buffer and the flipbook, eleven of the sixteen samplers a phone
guarantees.

The engine draws its two flipbooks itself, on the CPU (`flipbook.c`), so effects need no picture
files: 8 × 8 frames of 64 pixels. Both are carved out of value noise in three dimensions, the
third being time: neighbouring frames are close slices of the same noise, so the motion is
smooth.

- **smoke**: a round puff whose edge is pushed in and out by the noise, thin at the rim and
  clumpy inside, growing over the frames while its billows slow and spread. Grey, lighter on
  top, as if lit from above, for the particle's colour to tint.
- **fire**: a teardrop, widest near its base, its edge pushed sideways by noise that rises
  through it faster than the flame (tongues licking upwards), narrowing as it dies. Its colour
  is a rough black body: from red at the edge through orange to yellow-white where it's hottest.

Shapes stay clear of their frame's border: with linear filtering, a shape touching it would
bleed into the next frame and show as lines. A picture can be used instead (any PNG or JPEG
grid, `flipbook = sheet.png 8 4`, its colour in sRGB, its alpha linear).

### Effects as data

A campfire is three emitters (flames, smoke, sparks) and a dozen numbers each, and tuning them
means trying values until it looks right: in C, a recompile each time. An **effect file** is
those numbers as text (`effect.c`), read when the engine starts and read again whenever the file
is saved, a second at most later (it compares the file's modification time once a second):

```
# a comment
[emitter]                 # starts an emitter with the defaults (particle_emitter_default)
count = 70
position = 0 0.15 0       # relative to where the effect stands
velocity = 0 0.9 0
life = 0.5 0.9            # shortest and longest, in seconds
size = 0.55 0.25          # diameter at birth and at death
color_start = 1 1 1 0.8   # rgb and opacity
emissive = 1.5            # glows instead of being lit
spin = 0
flipbook = fire           # smoke, fire, or: flipbook = sheet.png COLUMNS ROWS
flipbook_fps = 0
```

The keys are `ParticleEmitter`'s fields (`particles.h`): `position`, `radius`, `velocity`,
`spread`, `acceleration`, `drag`, `life`, `size`, `color_start`, `color_end`, `emissive`,
`bounce`, `anisotropy`, `spin`, `stretch`, `count`, `flipbook` and `flipbook_fps`; up to eight
emitters. The parser looks the numeric keys up in a table of their offsets in the struct, so a
new field is one line. A mistake names its line (`line 12: 'velocity' wants 3 numbers`): at
start-up the engine carries on without the effect, and while running it keeps the last one that
read well, so a half-typed edit never takes the effect away.

Effects are made in metres for the demo scene, about 20 m across, and scaled where they're
placed: positions, sizes, speeds and accelerations scale, times don't. A reload waits for the
GPU to finish its frames, then makes the systems again (their particle counts and flipbooks
are fixed once made), so the particles start over. Try `--effect effects/campfire.effect` with
`--night` or `--fog 1.5`, and edit the file while it runs.

## How ambient occlusion works

`ssao.comp` estimates, for each pixel, how much of the hemisphere above the surface is
blocked by nearby geometry:

- The pixel's view-space position comes from the depth buffer (undoing the projection) and
  its normal from the prepass. The prepass writes geometric normals; normal-map detail
  would push samples below the surface.
- 16 points (8 on medium, a specialization constant: its blur hides the extra noise) are
  scattered in the hemisphere around the normal, within the AO radius: cosine
  weighted, mostly close to the surface, with distance chosen independently of direction.
  Each point is projected to the screen. If the depth buffer there shows a surface in front
  of the point, the point is blocked. Blockers much farther than the radius are ignored, so
  silhouettes don't get dark halos.
- It runs at half resolution (a quarter of the pixels), using the depth and normal of one
  full-resolution pixel in each 2×2 block. It's the most expensive pass by far on a software
  renderer: this took the demo from 6 to 8 fps on lavapipe.
- The pattern is rotated differently in each pixel of a 4×4 tile. `ssao_blur.comp` runs at
  full resolution and averages the 4×4 half-resolution texels around each pixel, exactly one
  tile, which removes the noise. Texels whose depth differs from the pixel's are left out, so
  occlusion doesn't bleed across edges. That also upsamples the result without blurring the
  edges: a pixel on a silhouette only takes AO from texels on its own surface. If none match
  (a thin feature that fell between half-resolution texels), it takes the closest in depth.
- The blur runs for every full-resolution pixel, so its reads are what it costs. `ssao.comp`
  stores each texel's view distance next to its occlusion (RGBA16F), and the blur reads them
  with `textureGather`, which returns one channel of a 2×2 block of texels in one read: 4
  gathers of occlusion and 4 of distance instead of 32 separate reads. On a phone (Adreno
  618) the 32 reads, done as storage image loads, made SSAO the most expensive pass at 74 ms.

The result is raised to the AO power and multiplies the environment lighting. Blended surfaces
aren't in the prepass, so they get none. `--show-ao` displays the buffer.

## How post-processing works

**Auto exposure** measures how bright the HDR image is and scales it before tone mapping, so
a dim interior isn't murky and a sunny square isn't washed out:

- `luminance_histogram.comp` reads every fourth pixel (one in each 2×2 block) and counts its
  luminance into one of 256 bins spaced in log2, i.e. in photographic stops, from about 0.0002
  to 4096. Metering is centre-weighted, like a camera's: a pixel in the middle counts 8 times
  as much as one in a corner. Pixels where nothing was drawn (the sky, by the depth buffer) go
  into a second histogram. Each workgroup counts in shared memory, then adds its totals to the
  global histograms with one atomic per bin.
- `auto_exposure.comp` (one workgroup) takes the mean log2 luminance of the geometry's pixels,
  leaving out the darkest 10% and the brightest 5% so a lamp or a deep shadow doesn't swing it.
  It meters the scene, not the sky, as photographers do: a small model in front of a big sky
  is exposed for the model. Only when geometry covers almost nothing (under 2%) does the sky
  count. It then eases the stored "adapted luminance" towards that, exponentially and in stops:
  in about a third of a second when the scene gets brighter, about twice as slowly when it gets
  darker. It also clears the histograms for the next frame. On the first frame it jumps
  straight there.
- `tonemap.frag` corrects the exposure by the adapted luminance's difference from a key, in
  stops. A scene whose average is the key (0.38, the demo scene's, so it looks as it did with a
  fixed exposure) is left alone. Of the difference, 40% of the first 4 stops is corrected, and
  all of the rest. Eyes don't fully adapt either: Sponza's colonnade is almost four stops darker
  than the demo and gets 1.5 stops brighter, so it still looks like a shaded interior. Scenes
  lit in physical units, like `PlaysetLightTest` (a sun of 512 lux, 7 stops brighter than the
  demo), are corrected fully past the first 4 stops, so nothing ends up more than 2.4 stops off.
  `--exposure` adjusts on top of it; `--no-auto-exposure` turns it off.

The adapted luminance lives in a small GPU buffer that persists across frames. The GPU never
waits for the CPU. A copy goes to a host-visible buffer per frame in flight, which the CPU
reads once that frame's fence has signalled, to show the correction in the window title.

**Bloom** follows the downsample/upsample scheme from Call of Duty: Advanced Warfare (Jimenez,
SIGGRAPH 2014), in two compute shaders over a half-resolution image with up to 6 mips (on
medium a quarter-resolution one: the first downsample's taps, two pixels apart and each a
bilinear read of 2×2 pixels, still cover all 4×4 pixels under each texel, so no bright pixel
slips between them and flickers, and the two biggest passes do a quarter of the work):

- `bloom_down.comp` builds each mip from the one above it (the first from the HDR target) with
  a 13-tap filter that avoids the blockiness of a plain 2×2 average. The first pass weights
  each group of samples by 1 / (1 + luma) (a "Karis average"), so a single very bright pixel,
  such as a specular highlight, doesn't turn into a flickering square.
- `bloom_up.comp` walks back up: each mip gets the one below it added on, blurred with a 3×3
  tent filter. Mip 0 then holds the sum of blurs of every size, wide and narrow.
- Tone mapping mixes it in: `mix(hdr, bloom / mips, strength)`. There is no brightness
  threshold: everything glows a little, but only light far above 1 glows visibly, which keeps
  it physically plausible (it mimics light scattering in a lens).

**FXAA** (Lottes' Fast Approximate Anti-Aliasing, 3.11 "quality" variant, in `fxaa.frag`)
works on the final image, so it needs no extra geometry work. Tone mapping writes sRGB-encoded
colour to an 8-bit image, with its luma in alpha. For each pixel, FXAA:

1. Skips it unless the luma contrast with its neighbours is high (not an edge).
2. Decides whether the edge is horizontal or vertical, and which side is the other surface.
3. Walks along the edge in both directions (up to 12 steps) until it ends.
4. Blends with the neighbour across the edge, more near the edge's ends, where the stair
   steps are, plus a little sub-pixel smoothing for thin features.

The result is decoded back to linear, since the sRGB swapchain encodes it again on write.
`--no-fxaa` copies the image unchanged.

FXAA runs once per pixel, so on a phone it is as expensive as the lighting (about 16 ms at
2400×1080 on an Adreno 618, against 2.5 ms for the plain copy), and what it costs is mostly
its texture reads. So it reads as little as it can:

- The 3×3 neighbourhood comes from two `textureGather`s, each returning the luma of a 2×2
  block of texels, instead of nine reads. Pixels that aren't on an edge, nearly all of them,
  take three reads in all.
- When the picture was rendered smaller, FXAA runs at the render size, before scaling up: into
  another 8-bit image (`aa`, still sRGB-encoded), which the final pass then only copies to the
  screen with bilinear filtering. At a 0.75 render scale the edge analysis runs on 56% of the
  screen's pixels, where the staircases are anyway, and the screen-sized pass reads one texel
  per pixel instead of three. The cost is one more small render pass, an image the size of the
  render to write and read back.
- The edge search is unrolled with a fixed step for each iteration, rather than a loop over a
  table of steps: some mobile shader compilers copy a table indexed by a variable into memory
  for every pixel. (`ssao.comp` computes its Bayer pattern and `mesh.glsl` its cascade tints
  for the same reason.)
- Luma values are `mediump`: 16-bit floats, which mobile GPUs run at twice the rate and with
  half the registers, leaving room for more pixels in flight. Desktop GPUs ignore the hint, so
  the desktop picture doesn't change. Texture coordinates stay 32-bit: a 16-bit float can't
  tell neighbouring pixels apart across a 2400-pixel screen.

## How temporal anti-aliasing works

A pixel shows the scene at one point, its centre. An edge that crosses the pixel is either in
or out, which makes stairs; a line thinner than a pixel is hit on some frames and missed on
others, and a tiny highlight flickers as it moves. FXAA blurs the stairs it can find in the
final image, but it can't bring back what the samples missed. Taking more samples per pixel
(supersampling, MSAA) costs shading or memory every frame. Temporal anti-aliasing takes one
sample per pixel per frame, each at a different place inside the pixel, and keeps a running
average of them (`taa.c`, `taa.comp`, after the lighting pass, with `--taa` or T):

1. **Jitter**: before anything is drawn, the projection is shifted by less than a pixel:
   `view_proj`'s first two rows get the offset times its last row, which moves every point by
   the same amount on screen after the division by w. The offsets are points 1 to 8 of the
   Halton sequence in bases 2 and 3 (`vm_halton`): a sequence that fills the square evenly
   however many of its points are taken, so a few frames already cover the pixel. Only
   `scene.view_proj` is jittered; culling uses the matrix without it, and so does the resolve.
2. **Reprojection**: things moved since the last frame, the camera and the objects too, so
   this pixel's surface was somewhere else on the screen then. The prepass writes that motion
   for every pixel, as a *motion vector* (below). The one used is the nearest surface's in the
   3×3 neighbourhood, so at the edge of something in front, the pixel moves with it rather than
   with the background. Where nothing was drawn, the sky, only the camera's turning moves it:
   `previous_view_proj * inverse(view_proj)` (both without jitter) takes the pixel's direction
   straight from this frame's screen to last frame's.
3. **Clipping**: the history there might show something else: what was behind an object that
   moved, or something off screen. The 3×3 neighbourhood's colours this frame give the range
   this pixel can plausibly have: their mean plus or minus 1.25 standard deviations (variance
   clipping, Salvi 2016), in YCoCg (brightness and two colour differences, where colours of a
   neighbourhood fit a box better than in RGB). A history colour outside that box is pulled
   towards its centre until it's inside, which keeps its hue rather than clamping each channel.
4. **Blend**: result = 90% history + 10% this frame, so it's an average whose weights fall off
   over about the last ten frames: ten samples per pixel, for the price of one plus the resolve.
   Very bright samples are tamed first: each colour is divided by 1 + its luma before averaging
   and multiplied back after (Karis 2014), so a sub-pixel highlight that comes and goes doesn't
   swing the whole average.

**Motion vectors.** With TAA on, the prepass runs with another pipeline
(`mesh_velocity.vert`, `prepass_extra.frag`, shared with screen-space reflections, whose
targets it writes too) that also writes an RG16F target: for each
pixel, where its surface is on the image now minus where it was last frame, in fractions of the
image. Each vertex goes through this frame's matrices, as always, and through last frame's:
the draw's world matrix then, times last frame's `view_proj`. The fragment shader divides both
by w and takes the difference. Interpolating clip-space positions across the triangle and
dividing per pixel is exact; dividing per vertex and interpolating wouldn't be.

- *Last frame's matrices.* The renderer keeps last frame's queue and draws (it swaps the arrays
  at the end of a frame, so nothing is copied) and finds each draw again: the queued draw of the
  same model that came as many times after that model's first one (the demo draws its cube model
  over and over, each copy moving its own way), then the same draw of that model, checked by its
  primitive. A draw that wasn't there last frame stood still. Destroying a model forgets last
  frame's draws: the next model loaded can get the same address.
- *Skinned and morphed meshes* move inside their matrix: the compute pass poses their vertices
  every frame. Last frame's posed vertices are still in the other frame in flight's buffer, so
  the pipeline reads a second vertex buffer, last frame's positions, at their own place in it
  (each vertex buffer is bound at its draw's first vertex; the draw's own vertex offset would
  move both). Two guards make that safe: this frame's skinning waits for the last frame's
  prepass to stop reading its buffer before overwriting it, and a posed buffer that must grow
  waits for the GPU before it's freed.
- *Jitter.* Both positions are projected with this frame's jitter, which cancels out of their
  difference: a still camera over a still scene has motion vectors of exactly 0.
- The normal matrix doesn't fit in the push constants next to last frame's matrix (128 bytes is
  all a device has to offer), so `mesh_velocity.vert` builds it from the model matrix. Its
  `gl_Position` is computed exactly like `mesh.vert`'s, so the lighting pass's depth test still
  finds the prepass's depth.

What's not followed: blended and transmissive surfaces and particles are not in the prepass,
so they take the motion of whatever is behind them, and a light or shadow moving across a still
surface isn't motion either; variance clipping (step 3) still keeps those from smearing.

The history is read where the reprojection lands, which is between texels, with a Catmull-Rom
filter: bilinear filtering would blur it a little more every frame, and the blur would build
up. Catmull-Rom's sixteen texels are read with five bilinear reads (in each direction the two
middle weights are merged into one read between them, and the corners, with tiny weights, are
left out).

Two history images take turns: each frame reads the one the last frame wrote and writes the
other, and also writes `resolved`, which auto exposure, bloom and tone mapping read in place of
the HDR target. The history images are shared by the frames in flight, like the screen-sized
targets: each frame's resolve waits for the last one. It runs before post-processing, in HDR
(the tone mapping's curve after it doesn't change the average's brightness, as averaging
tone-mapped colours would). The first frame
after the images are made, or after a jump the history doesn't cover (off the screen's edge),
uses this frame's colour alone.

What it costs: a softer picture than FXAA's in motion (the clipping lets some blur through),
a compute pass over the picture with about fifteen reads per pixel, and a prepass about a
tenth slower (the second vertex buffer, the matrix work and the motion vector target; the
prepass also writes screen-space reflections' targets, even with TAA alone). It's off by default,
so pixel checks run without it, and no preset turns it on (presets only turn things off).

**Upscaling.** The history doesn't have to be the size of the picture rendered: it's the
window's size, and with a render scale below 1, TAA also upscales (as FSR 2 and DLSS do). Each
frame's samples land at different places between the window's pixels, because the jitter moves
them by a fraction of a *rendered* pixel, so over the eight jitter phases a picture rendered at
half the size samples every window pixel at some point. The resolve, for each window pixel:

- *Where are this frame's samples?* The jitter shifted the picture, so the sample in rendered
  pixel i shows the scene at `(i + 0.5) / render size - jitter` (in image coordinates). The
  window pixel's centre, measured in rendered pixels so that sample i sits at i, is at
  `p = uv * render size - 0.5 + jitter * render size`, and its nearest sample at `round(p)`.
- *This frame's colour here* is the 3×3 samples around `p`, each weighted by
  `exp(-2.29 d²)`, with d its distance from the pixel's centre *in window pixels* (a narrow
  Gaussian, about the shape of a Blackman-Harris window). Measured in rendered pixels, the
  kernel would be twice as wide at half size, each frame's colour a blur, and the history would
  converge to the blur.
- *How much it counts*: the blend's 10% is scaled by the closest sample's weight. A frame whose
  samples all fell between this pixel and the next brings little: it would only blur. A frame
  that landed one right on it counts fully. At full size, a sample is always within half a
  pixel, and this changes little.
- The clipping box, the nearest depth and the motion all come from the rendered pixels around
  `p`: the motion vectors are in image coordinates, the same at any size.

Textures need one more thing. The GPU picks a texture's mip from how fast its coordinates change
from one *rendered* pixel to the next, so at half size every texture is read a mip blurrier
than the window would need, and no number of frames can bring that detail back. The material
textures (`material_texture` in `surface.glsl`) are read with a mip bias of
`log2(render width / window width)`, -1 at half size: each sample reads the mip the window's
pixels would, and TAA averages away the aliasing that would make on its own (`scene.ao.w`; the
probe bake leaves it 0). On Sponza at half size, the difference to a full-size render (RMSE)
drops by a third compared with a plain upscale: the bricks, the lion's head and the ivy come
back. What it can't do: what a rendered pixel never saw stays soft, and things that move or
appear (disocclusion) start at the rendered resolution and sharpen over a few frames.

## How screen-space reflections work

The lighting pass reflects the environment map: a cube of the sky, the same wherever the
surface stands. A polished floor in a courtyard then mirrors the open sky, not the pillars
around it, and the light probes can only dim that reflection where they saw the sky hidden.
The picture just drawn does show the pillars, and the depth buffer says where each of its
pixels is: screen-space reflections (`ssr.c`, `ssr.comp`, with `--ssr` or R) look for the
reflection there. After the lighting pass, a compute shader does this for each pixel:

1. **Is it worth it?** The sky, surfaces that hardly reflect, and the roughest ones are left
   as they are. A rough surface reflects a wide cone of directions; one ray stands for it
   (step 5 blurs what it finds), which works for glossy surfaces but not when the cone takes
   in half the room, so the effect fades out between roughness 0.4 and 0.65, and the
   environment map's blurred reflection takes over.
2. **The ray.** The pixel's position comes back from its depth, and its view direction is
   mirrored about the prepass's normal (the geometric one). The ray starts a little off the
   surface, along the normal: models are flat facets with normals smoothed across them, and a
   ray leaving at a glancing angle would otherwise dip under the next facet.
3. **The march**, over a *hierarchical depth buffer*. The ray's two ends are projected onto
   the image, and the segment between them is followed pixel by pixel, but in big strides
   where nothing can be hit. Before the march, a compute pass per mip builds a chain (`hiz`,
   `ssr_hiz.comp`): mip 0 at half size holds, for each 2×2 block of pixels, the nearest and the
   farthest depth in it; mip 1 the same for 4×4 blocks (from mip 0's 2×2), and so on. The ray
   starts at one pixel. In a block, if it stays in front of the block's nearest depth until it
   leaves it, it can't hit anything there: it jumps to the block's edge and tries a block twice
   as big next. If it stays behind the block's farthest depth by more than the thickness (it
   passes behind everything there, like behind a pillar), the same. Otherwise it might hit:
   it jumps to where it reaches the nearest depth (nothing in the block is nearer), and looks at
   blocks half as big. Down to one pixel, that's the hit. Empty space is crossed in a few
   strides, and a hit is found to the pixel, where a march in fixed steps could step over thin
   things. One detail makes it cheap: the depth buffer holds a linear function of 1/z, and 1/z
   changes linearly across the image, so the ray's depth-buffer value is a mix of its two
   ends' by how far along the image it is: no division per step.

   The thickness: the depth buffer only holds each object's front, so how deep things are is a
   guess (twice the depth the ray covered across the block, and at least 4% of the distance).
   Too thin and a ray that crosses an object's outline is taken to pass behind it, too thick and
   rays that do pass behind things hit them.
4. **Blurring.** A rough surface's reflection is a cone around the mirror direction about
   `roughness²` wide (GGX's alpha, roughly the tangent of its half-angle). Where the ray
   landed, the cone covers a disc of `2 × distance × alpha`; projected onto the image, that's
   some number of pixels across. A second chain (`blur`, `ssr_blur.comp`) halves the picture
   again and again with a small tent filter, and the found colour is read from the mip whose
   texels are that big (trilinear, between two mips; below two pixels, between the picture
   and the first mip). A mirror reads the sharp picture, a glossy floor a blurred one, more so
   for what's farther from it.
5. **How much to trust it.** The found colour counts less near the image's edges (just
   beyond, the ray would have found nothing, and a hard cut would show), on rougher surfaces,
   for rays heading back towards the camera (what they'd hit faces away from it, so the
   picture doesn't show it), where the ray meets what it hit at a glancing angle (mostly a
   false hit: the ray skimming the bumps of the surface it left), and where a normal map tilts
   the surface a lot, since its glints come from other directions than the geometric normal's.
   A hit on the back of something, or on the sky, doesn't count at all.
6. **Swapping the reflection.** The lighting pass already added the environment's reflection:
   it has to come off before the found one goes on. The prepass works it out again for SSR
   (`prepass_extra.frag`): the environment map in the direction the normal-mapped normal
   reflects, dimmed by the light probes' specular occlusion, written to an RGBA16F target,
   with each surface's reflectance (F0 times the BRDF table's scale, plus its bias, times the
   material's occlusion) and roughness in another. The pixel's new colour is then

   ```
   colour + confidence × reflectance × ambient occlusion × (found − environment)
   ```

   which, where the ray found nothing, is the lighting pass's colour unchanged.

What it can't do: reflect what's off the screen or hidden behind something (the environment
map stays there), reflect blended surfaces and particles in front of the reflector correctly
(they're in the picture but not in the depth buffer, so the ray goes through them), or show
the clear coat's or sheen's own reflections, which are left as the lighting pass drew them
(nor iridescence's colours or anisotropy's stretch: it reflects with the base layer's plain
Fresnel and normal).
With fog the result is only roughly right: the found colour carries the fog between the camera
and what was hit, not between the reflector and it, and what's added isn't dimmed by the fog in
front of the reflector.

What it costs: the prepass writes two more RGBA16F targets and does the environment lookups;
the two chains are small passes (half size and down); and the march takes up to 64 strides
per pixel of a smooth or glossy surface, most rays far fewer. On lavapipe, which runs shaders
on the CPU, the hierarchical march costs more than the 48 plain steps it replaced (Sponza: 48
ms against 32 over the same pixels, 62 ms with the glossy surfaces it now also does): its
strides do more arithmetic and branch more, and the memory traffic it saves is what a CPU
cares least about. On a GPU, where the depth reads are the cost, it's the usual way to march
(as in AMD's FidelityFX SSSR); check `--stats` there. It's off by default, so pixel checks run
without it, and no preset turns it on.

## How shader variants work

The mesh shader (`mesh.glsl`) handles everything a surface can need: the material extensions'
layers and texture transforms, light probes, and the point and spot lights' shadow maps. Most
surfaces need little of it, and each feature skips its code behind a branch, so it may seem
free. On a phone GPU it isn't: a shader's registers are reserved for its heaviest path, for
every pixel it shades, whichever branches that pixel takes. A GPU core holds a fixed number of
registers, so a shader that needs more of them has fewer pixels in flight at once, and fewer
to switch to while some wait for a texture: every pixel gets slower, even plain ones. On a
phone, the demo's lighting pass on the low preset took about twice as long after the probes and
the material extensions were added (low uses neither; the demo's new smoke is the only other
change there).

So the features are specialization constants (`layout(constant_id = N) const bool`), constants
whose values are given when a pipeline is made rather than when the shader is compiled to
SPIR-V. The driver then compiles each variant with the values known, removing the code they
turn off as if it had never been written:

| Constant | Where | Off when |
|----------|-------|----------|
| `MATERIAL_EXTENSIONS` | `material.glsl` | the material uses no extension (`Material.extensions`) |
| `LIGHT_PROBES` | `mesh.glsl` | the frame has no light probes in use |
| `LIGHT_SHADOWS` | `mesh.glsl` | no point or spot light has a shadow map this frame |
| `VOLUME_LIGHT_SHADOWS` | `volume_light.glsl` | the fog's march on medium (see "How volumetric fog works") |

That makes eight variants of each of the lighting pass's three mesh pipelines (opaque,
blended, OIT), each with its four face variants. Making a pipeline compiles its shaders, which
takes a moment on a phone, so `mesh_pipeline` (`renderer.c`) makes a variant the first time a
draw needs it, on the pipeline thread (drawing with the full variant until it's ready; see
"The pipeline thread"), and only the one or two variants a scene uses are ever made. Each draw picks its variant from its material and the frame (`frame_mesh_variant`); the
variants' layouts are identical, so switching keeps the bound descriptor sets. With a feature's
constant off, the shader computes exactly what it did with the feature unused, so the picture
doesn't change.

## How shader hot reload, the pipeline cache and the pipeline thread work

Every pipeline is made through `pipeline.c`, which keeps, next to each one, a *recipe*: the
paths of its SPIR-V files, when they were written, and a copy of the description it was made
from (the vertex layout, the specialization constants, the render pass, the blending and depth
settings). All the recipes are in a list in the `GpuContext`.

**Hot reload** (desktop). Twice a second, `renderer_watch_shaders` asks for the times of every
recipe's files (a `stat` each: a few dozen, nothing to notice). When some changed since their
pipeline was made, and none changed since the last look (the build writes them one by one, and
a file being written mustn't be read), the GPU is waited for, each of those pipelines is made
again from its recipe with the layout it already has, and its handles are swapped in place.
Nothing else needs to know: the renderer looks the handles up in the `Pipeline` structs each
time it records a frame. That's why a `Pipeline` must stay where it was made, and nobody keeps
a `VkPipeline` from one frame to the next. A file that isn't valid SPIR-V is logged and its
pipeline left as it was. What a reload can't follow: a new descriptor binding or vertex input
(the layout and the vertex description are the program's, not the shader's) and what a shader
computed once (the environment's maps, the BRDF table), until it's computed again.

**The pipeline cache.** Making a pipeline is when the driver compiles its shaders for the GPU:
SPIR-V is only an intermediate form. On a phone that's tens of milliseconds per pipeline, and
there are about fifty at start-up, more as shader variants are first needed. A `VkPipelineCache`
remembers what was compiled, keyed by the shaders and the state, and its contents can be
saved: the next run hands them back to the driver, which then skips the work. Every pipeline
is made through the one cache. It's read at start-up from `pipeline_cache.bin` in the
platform's cache folder (`~/.cache/engine` on Linux, the app's own storage on Android), and
written back (to a temporary file, then renamed over the old one, so a crash can't leave half
a file) about sixty frames after new pipelines were made, when the window goes away (Android
may stop the app any time after) and at the end. Its header names the GPU vendor, the device
and a UUID of the driver's build: data from another device or driver is left out, rather than
trusting every driver to check (some have crashed on it). The log says how many pipelines were
made at start-up and how long it took, which shows what the cache saves. Mesa's software
driver, lavapipe, keeps nothing in it (it has its own cache on disk), so only a real GPU shows
the difference.

**The pipeline thread.** The mesh shader's variants (see "How shader variants work") are made
the first time a draw needs one: after a model loads, when the light probes finish baking, when
a point light first casts a shadow. Each is four pipelines (the face variants), and making them
takes longer than a frame: about a second on lavapipe, and enough on a phone to see the
picture stop. So those are made on a worker thread (`pipeline_create_async`), while the frames
go on. Vulkan allows that: making pipelines (and using the pipeline cache) needs no lock
against other threads making pipelines, or recording and submitting work. Meanwhile the draws
use the variant with every feature in, made at start-up. It gives exactly the same picture (a
feature switched off gives what it gives unused: that's the rule the variants are written to),
only at a higher cost for those few frames.

The worker never writes a `Pipeline`: it takes a recipe off its queue, builds into the recipe's
own handles, and puts it on a list of those built. Once a frame, before recording,
`pipeline_poll` (on the main thread) moves the handles of everything on that list into their
`Pipeline`s. So a frame never sees half a pipeline, and the rule hot reload relies on still
holds: a `Pipeline` only changes between frames, on the main thread. A mutex guards the queue,
the list and each recipe's state (queued, building, built). The worker doesn't log either (the
log's history isn't thread-safe): a shader it can't read is reported, and fatal, when the main
thread picks the result up. Destroying a pipeline takes it off the queue if it hasn't started,
or waits for it if it's being built; a hot reload first waits for everything queued, so that
each pipeline is only built by one thread at a time; the cache isn't saved while the worker
adds to it; and the thread is stopped before the cache and the device are destroyed.

## How quality presets and GPU timing work

A phone's GPU has a small fraction of a desktop's power, but its screen has as many pixels
(2400×1080 is common). Most of the frame's cost grows with the number of pixels shaded, so the
biggest saving is to shade fewer.

**Render scale**: the screen-sized targets (depth, normals, HDR, AO, bloom, LDR) are created at
the window's size times the render scale, and every pass up to tone mapping works at that size.
Only the final pass draws at the swapchain's size: it reads the LDR image (or FXAA's result,
also at the render size) with bilinear filtering at `gl_FragCoord / output size`, which scales
the picture up. At 0.5, a quarter of the pixels are shaded; the picture is softer but keeps
its framing. With TAA on, TAA does the
upscaling instead (see "How temporal anti-aliasing works"), and auto exposure, bloom and tone
mapping run at the window's size.

**Presets** (`app.c`) trade other costs too:

| Preset | Render scale | Shadow cascades | Light shadows | SSAO | Bloom | FXAA | OIT | Fog | Probes baked per frame | Particles |
|--------|--------------|-----------------|---------------|------|-------|------|-----|-----|------------------------|-----------|
| low    | 0.5          | 2 × 1024²       | off           | off  | off   | off  | off (sorted) | no fog | no probes | half |
| medium | 0.75         | 3 × 1024²       | 512²          | 8 samples | from ¼ res | on | on  | 16 steps, ¼ res, sun shadows only | 4 | all |
| high   | 1            | 4 × 2048²       | 1024²         | 16 samples | from ½ res | on | on  | 32 steps, ½ res | 16 | all |

Shadow maps cost more on a phone than their few triangles suggest: four 2048² maps are 64 MB of
depth cleared and written every frame, and a tiling GPU's memory bandwidth is its tightest
limit. Options still apply on top: `--no-fxaa` or `--bloom 0` turn things off whatever the
preset, `--no-light-shadows` turns point and spot light shadows off, and `--render-scale`
replaces the preset's scale. A preset change waits for the GPU to go idle, then recreates the
targets and, for a new shadow map size, the shadow images (and points the descriptor sets at
them).

**Adaptive resolution** (`adaptive_resolution.c`, with `--target-fps`; on Android at 30 fps):
once a second, the app feeds the GPU's time per frame (averaged over that second, without the
light probes' baking, which only lasts a few seconds and doesn't depend on the resolution) to
a small controller that picks the render scale, in steps of 5%, between the preset's scale and
half of it. Most of a frame's GPU time is per pixel, and pixels go with the square of the
scale, so when a frame takes longer than the target it jumps straight down to the step that
should fit: `scale × sqrt(0.95 × target / time)`, rounded down. Going back up is slower: one
step at a time, only once three seconds in a row predict that the step up would still leave
15% of the target free, so it doesn't go up and come straight back down. Each change recreates
the screen-sized targets, a stall of a frame or two, which is why it waits for a whole
second's average and ignores the second after a change. And when a step down saved less than a
third of what it should have, the time isn't going into pixels (lots of shadow casters, or a
software renderer such as lavapipe, which shares the CPU with everything else): it stops going
down, rather than blur the picture for nothing, until the time drops under the target or grows
by a quarter. The stats overlay shows the current scale. Pixel checks run without it (it's off
on desktop unless asked for).

**GPU timing**: `vkCmdWriteTimestamp` stores the GPU's clock into a query once all earlier
commands reach a pipeline stage (`BOTTOM_OF_PIPE`: finished). Each frame writes one at the
start and one after each part, into its own query pool, and reads them back after its fence
has signalled, so the CPU never waits. The difference between two timestamps, times
`timestampPeriod` (nanoseconds per tick), is that part's time; the counter only has
`timestampValidBits` bits, so differences are masked to undo wrap-around. The app averages them
over a second. On a tiling GPU the passes overlap, so the split is approximate; the total is
right. The OIT pass has a timestamp inside it, between the blended primitives and the
particles, which on a tiler is rougher still: the pass runs a tile at a time, both parts in
each.

**The overlay** (`overlay.c`) turns the text into rectangles with `stb_easy_font` every frame,
two triangles each, plus a see-through background, into a per-frame vertex buffer. It's drawn
with alpha blending in the final pass, after FXAA, in pixels of the screen as the user holds
it; the vertex shader turns the positions by the pre-rotation like `camera_to_image_ndc`, so the
text reads upright on a phone held sideways. The text scale is a whole number of pixels per
font unit, about 30 lines to the short side of the screen.

## How animation works

glTF animation moves nodes. An animation is a set of **channels**, each driving the
translation, rotation, scale or morph target weights of one node from a **sampler**: keyframe
times plus a value per key, interpolated in steps, linearly (spherical linear interpolation for
rotation quaternions) or along a cubic Hermite spline whose tangents are stored with each key.

The loader keeps the node hierarchy, sorted so that parents come before children, with each
node's rest transform. A `ModelPose` holds one instance's state; `model_pose_update` (in
`animation.c`) evaluates an animation at a time:

1. Start every node from its rest translation, rotation, scale and morph weights, and let the
   animation's channels overwrite the parts they drive. During a **cross-fade** this is done
   for both animations, and the results are mixed: translations, scales and weights linearly,
   rotations with slerp. Pressing N fades into the next animation over 0.3 s, while the old
   one keeps playing underneath. (Cross-fades are one use of layers: see below.)
2. Walk the nodes in order: world = parent's world × local.
3. For every joint of every skin: joint matrix = joint node's world × its inverse bind matrix.
   The inverse bind matrix takes a vertex from the mesh's bind pose into the joint's space, so
   the product moves it to where the joint is now.

Nodes that carry meshes simply follow their node's world matrix. Two things can also change
a mesh's shape:

- **Morph targets** (blend shapes, used for facial expressions and the like) are alternative
  versions of the mesh, stored as per-vertex offsets of position, normal and tangent. Each
  target has a weight, set per node and animatable, and every vertex moves by the sum of its
  offsets times their weights.
- **Skinning**: each vertex has up to four joints and weights (`JOINTS_0` / `WEIGHTS_0`), and
  moves by the weighted sum of those joints' matrices.

Both happen on the GPU, in `skin.comp`, morphing first: every frame, one dispatch per
deformed primitive reads the original vertices and writes posed copies (position, normal and
tangent) into a vertex buffer owned by the frame in flight. The
shadow, prepass and lighting passes then draw those copies like any other mesh, so none of
their shaders or pipelines need a skinned variant, and each vertex is skinned once per frame
rather than once per pass.

Skinned meshes still get culled. At load time, each joint gets the bind-pose box of the vertices
it moves. A posed vertex is a weighted average of where its joints' matrices put it, so it
lies inside the union of those boxes, each transformed by its joint's matrix: a box that
always contains the deformed mesh and stays close to it whatever the pose. Morphed meshes
grow their box by each target's box of offsets, times its weight.

### Layers and blending

`model_pose_layers` builds a pose from a list of **layers**, applied in order on top of the
rest pose. Each layer is an animation at a time, with a weight and a mode:

- **Mix** moves the pose so far towards the layer's animation by its weight: translations,
  scales and morph weights by linear interpolation, rotations by slerp. At weight 1 it
  replaces it. A cross-fade is two mix layers: the old animation at 1, then the new one at the
  fade's progress (`model_pose_blend`).
- **Additive** adds the animation's *change* from a reference pose, normally its first frame:
  translation and morph weights add their difference, scale multiplies by its ratio, and
  rotation applies the turn from the reference rotation to the animated one, in the bone's
  own frame (after the rotation below it), so the bone turns the way it turned in the
  animation wherever the layers below have put it. Weight 0.5 adds half the change. Games
  author animations for this (aiming offsets, breathing, flinches); any animation works if
  its first frame is a neutral pose.
- A **node mask** scales a layer's weight node by node. `model_node_mask` sets it to 1 for a
  node and everything below it, so a layer can drive only the upper body or the head.

Try `--animation 1 --additive 0 --additive-node b_Neck_04` on the Fox: it walks while its head
does the Survey animation's looking around.

**Blending cycles**: a walk and a run can't simply be mixed at the same time in seconds: their
cycles have different lengths, so their feet drift out of step and the mix stumbles. Instead
both play at the same **phase**, the fraction of their cycle done, and the phase advances at
the rate of the blended cycle, whose duration is the weighted mix of the two
(`animation_sync_advance`). Their feet move together whatever the weight, as long as both
cycles start on the same foot. With the weight following a character's speed, that is how
games blend locomotion. Here N reaches the blend after the model's own animations (the Fox
has Walk and Run), and its weight sweeps from walk to run and back every 10 s.

Mix layers apply one after the other, so mixing a blend in during a cross-fade takes some
care: to get `(1 − f) · below + f · ((1 − w) · walk + w · run)`, the run layer gets `f · w`
and the walk layer `f · (1 − w) / (1 − f · w)`, which the run layer then scales back down
(`animation_blend_layer_weights`).

Several mix layers that share out the pose by fractions ("20% idle, 50% walk, 30% run") get
their weights from `animation_mix_weights`: a layer's weight is its share divided by the
shares of everything up to it, itself included, so each layer takes its fraction from what's
below it without disturbing the ones before.

### Play mode: a character that walks

After the blend, N reaches **play mode** (or start in it with `--play`): the controls move the
model around the floor, and the camera follows it. `character.c` keeps the character's
position, heading and speed, and `app.c` turns them into animation.

- **Moving**: the push is relative to the camera (forward is where it looks). The character
  turns towards it at a limited rate (a full turn a second), so it walks round in an arc, and
  its speed eases towards the speed asked for: a walk with the keys, a run with Shift, or on a
  phone, how far the stick is pushed. It moves along its heading, not along the push, so it
  can't slide sideways. At the edge of the floor it stops, and its legs stop with it.
- **Matching the feet to the ground**: what keeps a walking character from "ice skating" is
  playing its walk at the rate its feet would cover the ground at its speed. So the engine
  measures each cycle's speed (`animation_measure_gait`). A walk made in place has the feet
  sliding backwards under the body: while a foot is planted it moves back at exactly the speed
  the character should move forwards. The measurement samples the cycle, finds the lowest of
  the joints that move (named like feet, if some are: `foot`, `toe`, `ankle`, `paw` or
  `hoof`) when it is down on the ground, and takes the median of its backward speed. The Fox's
  walk comes out at 105 units/s and its run at 215.
- **Blending by speed**: below the walk's speed, walk mixes with idle in proportion (and plays
  slower, down to half rate: slower looks like slow motion, and while it's mostly idle the
  slip doesn't show). Between the walk's and the run's speeds, the two blend in step, as
  above, at normal rate: the blend covers the ground at about the mix of their speeds. Above
  the run's speed, the run plays faster. `character_shares` gives the three shares, and
  `animation_mix_weights` the layer weights.
- **Root motion**: some cycles move the character forward themselves (the root bone travels
  over the cycle and jumps back when it loops). The measurement notices (the root moves more
  than a tenth of the model's size) and takes the speed from that travel. In play mode the root
  is then pinned where it starts, horizontally (`ModelPose.pin_node`), and the character's
  movement replaces the cycle's own: the cycle stays in step with the ground either way.
- **The camera** orbits a point above the character, at a distance the mouse wheel changes,
  and never dips under the floor (in a level, it stays in front of walls: see below). Leaving
  play mode hands it back to the free-flying camera where it is, and the model stays where it
  was left.

### Walking through a level: collision

`--level sponza.gltf fox.glb --play` (or a scene file naming a level and a character, like
`scenes/playground.scene`) puts the model in a level, scaled to `--character-height`, and play
mode walks it through: it stops at walls, climbs steps, follows the floor down and
falls off ledges. All of it is on the CPU, in `collision.c`, against the level's triangles.

- **The triangles**: the glTF loader can keep a copy of a model's geometry on the CPU
  (`gltf_load_with_geometry`). The app turns every static, solid primitive of the level into
  world space: not what's blended or transmissive, cut out by alpha (leaves: walked through),
  or skinned. Sponza gives about 230 thousand triangles.
- **A grid, so a query looks at a few**: testing all of them per query would take far too long.
  The triangles are sorted into columns over the ground (x and z), sized for about 16 each if
  they were spread evenly (Sponza: 152 × 94 columns of 20 cm). A triangle goes into every column
  its box overlaps. A query only looks at the columns it touches, with a stamp per triangle so
  that one in several columns is tested once. Columns rather than cubes, because levels are
  mostly wider than they are tall.
- **Raycasts** walk the columns along the ray in order (a 2D DDA, as in Amanatides and Woo's
  voxel traversal) and test each column's triangles (Möller–Trumbore). They stop once a hit is
  nearer than the column's far side: nothing further on can beat it.
- **The body** is a capsule standing on its feet: spheres stacked from `step_height` above
  the feet to its top. Each frame it moves in steps of at most half its radius, so a fast
  character can't pass through a thin wall in one frame. After each step every sphere is
  pushed out of the triangles it overlaps (the nearest point of the triangle, Ericson's
  closest-point test), sideways only. Three rounds, for corners where leaving one wall
  enters another.
- **A long body**: one capsule fits someone standing, not a fox. Wide enough for its length,
  it would stop a fox a body's length from a wall it walks beside; as thin as its body, its
  head and tail would go into walls. So a model longer than 1.2 times its height gets a row
  of stacks, one every radius along its heading, from its nose to its tail (where its bounds
  reach ahead of and behind its origin), each as wide as its body (`CharacterShape.front`,
  `back`). Turning into a wall pushes it back, as its nose sweeps round. The floor is still
  found under its feet alone: a fox stepping off a ledge falls when its middle passes it.
- **What blocks and what doesn't**: walls (anything steeper than 45°) and flat surfaces higher
  than a step (a low ceiling, a table) block it. Below `step_height` the spheres don't reach,
  so steps and kerbs are left to the floor test, which climbs them.
- **The floor**: a ray down from a step's height above the feet. If it finds walkable ground
  within a step below (or up to a step above), the feet go onto it: the character climbs steps
  and follows the ground down without falling. Further down there's nothing to stand on, so it
  falls, with gravity (9.8 m/s², level units taken as metres), until the ray finds ground
  within the distance it falls that frame. On ground too steep to stand on it slides downhill
  as it falls. Where a steep slope rises over its feet (the body stops above a step's height,
  the toes don't), it steps back out downhill before standing.
- **Speed and legs**: the character's speed drops to what it actually covers, as at the floor's
  edge, so walking into a wall stops the legs too, and sliding along one keeps the part of the
  speed that gets it somewhere.
- **The camera**: a ray from the point it looks at back towards it. If a wall is in the way,
  the camera comes in front of it, so walls never hide the character (backed against a wall,
  the camera can end up inside the model).

### Jumping

Space (a flick up on a phone) jumps: the feet rise by a third of the model's height. To rise
h against gravity g takes a take-off speed of √(2gh) (from v² = 2gh); from then on gravity
slows it, stops it and brings it down, a parabola.

- **Going up through the level**: `collision_move_character` has no floor to find while the
  character rises. A ray up from its top sphere looks for a ceiling: the head stops a radius
  short of it, and the jump turns into a fall.
- **Forgiving timing**, as games do. A jump pressed a moment before landing (0.15 s) waits and
  happens on landing: the **jump buffer**. One pressed just after running off a ledge (0.12 s)
  still goes: **coyote time**, after the cartoon coyote who only falls once he notices. Without
  them, a jump at an edge feels like it was swallowed.
- **In the air** the character keeps its momentum: it turns, speeds up and slows down at 30% of
  the usual rate (some steering, but not a U-turn), and the walk and run cycles hold their
  stride instead of running on the spot.
- Without a level the box's floor is flat, and gravity is scaled as if the model were 1.7 m
  tall, so a jump lasts as long whatever the model's units.

### Moving platforms

A level's own glTF animations (a platform sliding back and forth, a lift, a turntable, made in
Blender like any animation) play all the time, and what they move collides as it moves.

- **Static and moving**: the nodes an animation targets, and everything under them, are taken
  out of the level's static mesh. Each of their primitives becomes a `CollisionBody`: its
  triangles in its own space, placed in the world each frame by its node's animated transform
  (`collision_body_move`), which keeps last frame's too. A body is a few dozen triangles, so its
  grid is simply rebuilt every frame. Raycasts and the body's pushes go through the static mesh
  and every body (`CollisionWorld`); the floor test also says what the character stands on.
- **Being carried**: standing on a body, the character first moves as the body did since last
  frame: back into the body's space as it was (the inverse of last frame's transform), then out
  as it is now (`collision_body_carry`). A point at rest on the body follows it exactly, turns
  included, and the heading turns with it. The vertical part is applied as is (a lift faster
  than a step a frame still carries it); the horizontal part goes through the collisions with
  the character's own move, so a platform can't push it into a wall.
- **Jumping off** keeps the platform's velocity: the character goes on over the ground at the
  speed it was carried, and a rising lift adds its speed to the jump's.
- **Each animation moves its own nodes**: a MIX layer at full weight replaces the whole pose
  (that's how a cross-fade starts), so each level animation is masked to the nodes it targets
  and they stack instead (`animate_level`).
- Limits: bodies don't push each other or the character up from below (a lift catches it
  only if it stands on it), and the light probes are baked with the level as it was at the
  start.

### Actions: start, stop, turn, jump, fall, land

Besides its cycles, a model may have clips for moments: setting off, stopping, turning on the
spot, taking off, falling, landing. `character_update` notices when the state changes and
plays the matching clip once over the cycles (`CharacterAction`):

- **start**: standing still, pushed to move; **stop**: from a walk or faster, let go;
  **turn left/right**: standing, pushed more than about 45° away from its heading;
  **jump**: taking off; **fall**: off the ground for longer than a step down takes, or near the
  end of the jump's clip (a looping clip); **land**: back on the ground after a real fall, when
  not running on (the cycles carry that).
- Clips are found by name (`start`, `stop`, `turn` with `left` or `right`, `jump`, `fall`,
  `land`), or given with `--clips stop=Wave,turn=No`. RobotExpressive's `Jump` is found by its
  name.
- **Fading**: a clip fades in over 0.15 s, and out over its last 0.15 s while holding its last
  frame. The clip it replaces fades out from where it was, so there are two slots: the cycles
  share what the clips leave (`character_shares`). The jump's clip holds its last frame while
  in the air; with a falling clip, the fall fades in as the jump ends.
- A model without a clip for an action plays its cycles as before. Changing its mind (moving
  again during a stop clip) hands back to the cycles at once.
- **Procedural touches**, with or without clips: the body **leans into turns** by the angle
  that balances the turn's centripetal acceleration against gravity, atan(speed × turn rate / g),
  at most 20°, as a runner or a cyclist does. A **landing dips** the body: a critically damped
  spring (no bounce) kicked by half the landing speed. In a level foot IK keeps the feet on the
  ground, so the dip bends the knees.
- Limits: a clip with a crouch before the take-off (RobotExpressive's) plays it in the air:
  delaying the take-off to match would make the jump feel late. Clips' own root motion isn't
  used (the character's movement stays in charge).

### Feet on the ground: foot IK

The walk was animated on flat ground. On stairs, the character's middle stands on one step while
its feet hang over the next or sink into it. Foot IK (inverse kinematics: working out the joint
angles from where the foot should be) fixes that in `place_feet` (`app.c`), after the animation
and before drawing, every frame, in a level:

- **Finding the legs** (`model_find_legs`): rigs name their bones anything (the Fox's front paws
  are "hands"), so the shape and the walk decide. A leg is a joint near the ground (the lowest
  fifth of the skeleton), its parent (the knee) and grandparent (the hip), standing well above
  it. In the walk, a foot is planted for a while: it slides backwards under the body at the
  walk's measured speed. A hand that hangs as low (RobotExpressive's) swings instead, and is
  left out. Rigs whose feet hang from a control bone rather than the leg (RobotExpressive's
  again) don't get foot IK: bending the leg wouldn't move the foot.
- **Tilting**: a model longer than it is tall (on four legs) pitches to the slope between the
  ground half a body ahead and half behind, as an animal on stairs does. One on two legs stays
  upright.
- **Each foot's offset**: a ray down at each foot finds the ground there, and the offset is how
  far it is from the (tilted) plane the animation assumes, within a step up or down. The body
  goes down by the lowest offset, so that every leg can still reach; the other feet are lifted
  by what remains. Offsets and tilt ease towards their targets (a rate of 15 per second), so a
  foot crossing a step's edge doesn't pop.
- **Two-bone IK** (`model_pose_two_bone_ik`): hip, knee and foot make a triangle whose two
  sides (the bones) don't change length. For the foot to end up a distance d from the hip, the
  law of cosines gives the angles at the hip and knee. The leg bends in its own plane (the
  knee keeps pointing the way it pointed), so the foot lands on the line it was on, then the
  whole leg swings about the hip onto the target. A target out of reach leaves the leg
  pointing at it, just short of straight, so the knee still knows which way it bends. The
  turns go on the node's world matrix and everything below it (the toes follow), and
  `model_pose_refresh` recomputes the joint matrices and bounds.
- On flat ground every offset is zero and nothing changes (pixel for pixel).

### Others walking by themselves: NPCs

A scene's `npcs = 4` (or `--npcs 4` with a level) adds copies of the character that wander the
level on their own: each picks a place it can reach, walks there, stands a moment, and picks
another. They're `Character`s like the player's, moved by `character_update` with the same
collisions, gaits, turning arc and animation blend; only the stick is different. Three pieces
make that stick (`navigation.c`, `npc.c`):

**Where it can walk: the navigation grid.** Before anything can find its way, the level has to
say where the floor is. When the scene loads, `nav_grid_build` lays square columns over the
level, one and a half times the body's radius wide, and casts a ray straight down each through
every surface it meets (with `collision_raycast`, the same grid of triangles the character
collides with). Each surface is a *floor* of that column if it's flat enough (the character's
`max_slope`), if the surface above it (the ray met it first) leaves room for the body's height,
and if no wall is within the body's radius: eight short rays sideways at knee height (just over
a step, so a step beside it isn't a wall) and at head height. So a bridge and the ground under
it are two floors of one column, and the walkable area has shrunk by the radius: a path along
the middle of the columns keeps the body off the walls without thinking about its size again.

Neighbouring floors (eight directions) are then *linked* when one is within a step of the other
and a ray just over a step high between them meets nothing (a kerb too thin for the rays down
to see is still in the way). A diagonal also needs both of the straight links beside it, so no
path cuts a corner a body can't. A flood fill numbers the *islands*, the sets of floors linked
to each other: a closed room, a crate too high to step onto, the top of the tower. An NPC only
picks destinations on its own island, so it never searches for a way that doesn't exist.

This is a grid rather than the navigation meshes most engines use (Recast merges walkable cells
into big convex polygons, which makes searches shorter), but it's the same idea with no polygon
geometry to get wrong, and stacked floors come for free. It's built on the CPU when the scene
loads: about 0.2 s for the playground in a release build (31,000 floors in 173 × 173 columns).

**The way there: A\* and string pulling.** `nav_find_path` is A\*: it grows the set of floors
reached from the start, always taking next the one whose distance walked so far *g* plus the
straight-line distance to the goal *h* is smallest (a binary heap keeps them in order). Since
the straight line can never be longer than the real way (*h* is "admissible"), the first time
the goal comes off the heap the path to it is the shortest over the links. That path goes from
column to column in eight directions, zigzagging across open ground, so `nav_smooth_path` pulls
it straight like a string: from each corner, the next is the farthest point of the path a
straight walk still reaches, which `nav_line_clear` checks by stepping along the line a quarter
of a column at a time and making sure each step lands on a floor linked to the last. What's left
is a handful of corners, at the ends of walls and the tops and bottoms of stairs.

**Getting there without bumping: steering.** `npc_follow` points the stick at the next corner,
moves on to the one after when it's within one and a half body radii (a corner exactly on the line
would need a turn sharper than the walking arc), slows for the last one, and plans again from
where it is if it hasn't got any nearer a corner for three seconds (pushed off its path, say).
Then `npc_avoid` turns that stick away from the others, in the spirit of Craig Reynolds'
steering behaviours. For each other character (the other NPCs and the player), it works out
when the two would be closest if both kept their velocities, *t* = −(*r* · *v*) / |*v*|² for
their relative position *r* and velocity *v*, and how close they'd be then. If that's within
the next second and a half and nearer than one and a half bodies' widths (a long body like the
fox's counts as wide as half its length), it steers away from
where the other will be, harder the sooner and closer. Head on, that point is straight ahead,
no help: then it turns to its right, and since both do, they pass. Overlapping, they're pushed
straight apart, and characters on another floor (the bridge over the ground) are ignored. The
steering only turns the stick; the walls are still the character's own collisions.

Each NPC has its own random numbers (a small xorshift generator) and walks at its own pace, 0.7
to 1.1 of the gaits' walk, so they spread out instead of marching in step. They're animated like
the player's character, each with its own pose, and drawn after it. Like play mode, they run on
real time, so pictures of a scene with NPCs can't be compared pixel for pixel.

`tests/animation_test.c` builds a small level (a wall with a gap at its end, a low step and a
high one, a closed room, a bridge, a pen of thin kerbs, a ramp too steep to stand on) and checks
that floors keep off walls, the bridge's column has two floors, which places are one island and
which aren't, that every link is consistent (both ways, one island, diagonals beside their
straight links), that the path goes round the wall and is about the shortest, that string pulling
leaves a few corners and no straight line crosses the wall or a kerb, random destinations, the
nearest floor, an NPC walking its path to the end, and the steering (alone, head on, far away,
another floor, overlapping, crossing).

`tests/animation_test.c` builds small levels from quads and checks the closest point, the
ray-triangle test, raycasts through the grid (a nearer hit in a later column, a ray across the
whole grid), and the character: floors, walls (one big move doesn't pass through), sliding,
a step it climbs and one it can't, stepping down, falling off a ledge and landing, a slope
too steep to walk up or stand on, and a low ceiling. For jumps and platforms (`test_jumping`):
the height and length of a jump, the jump buffer and coyote time (each in time and too late),
momentum in the air, a ceiling, being carried by a sliding platform, a lift (slow and faster
than a step a frame), a turntable (position and heading), jumping off with the platform's
speed; the action clips (found by name, fading, the jump held or fading into the fall, the
landing, back to the cycles), the lean and the landing's dip. For foot IK it checks which chains are
legs (not toes, a tail, or a hand that doesn't carry the walk; with and without root motion),
that the foot reaches targets with the hip in place and the bones' lengths kept, the knee's
bend, a target out of reach, and the joint matrices.

`tests/animation_test.c` checks each interpolation mode (including the spline's tangent
scaling), looping, the hierarchy, morph weights, cross-fades, mixed, masked and additive
layers, shares, cycle synchronisation, gait measurement (in place, with root motion, named
feet, a still root bone), pinning, the character's speed, turning, edges and blend, and the
skinned and morphed bounds.

Not supported yet: texture coordinate and colour morph targets, and more than four joints per
vertex.

## Ideas for next steps

- Compressed textures: ETC2's T, H and planar modes, BC7 on desktop; for ASTC, trying the
  few best partition patterns rather than one, three partitions, and two partitions with
  alpha
- Occlusion culling: one indirect call for many draws where `multiDrawIndirect` exists, with
  the draws compacted on the GPU (and frustum culling moved there too); culling the shadow
  cascades' casters against the camera's depth (a caster whose shadow falls on hidden ground
  doesn't matter); and smaller pieces than primitives (clusters of a hundred triangles,
  "meshlets") for big meshes such as Sponza's, which a whole wall hides only in part

- Light probes: second-order harmonics would keep sharper
  changes of direction; point and spot lights could be baked too, and probes could be placed
  where the scene is rather than on a regular grid
- A froxel grid for the fog (stored in cells of the view frustum), which transparent surfaces
  could read too; local fog volumes (a box of mist in a doorway); steps spent where the fog is
  (with height fog, most of a ray looking up is in clear air)
- Reusing last frame's fog (temporal reprojection) to take fewer steps
- Particles: sorting them on the GPU for the low preset (a bitonic sort), light from glowing
  sparks and flames (a point light that flickers with the effect), effects attached to a
  model's nodes (a torch in a hand), curves over a particle's life instead of start and end
  values, motion vectors for flipbook frames (smoother with fewer frames), particles casting shadows (into the shadow maps, as soft shadows), and
  collisions with what's off screen (a height map or a distance field of the scene)
- Scenes: the character as an entity in the scene's hierarchy (several kinds of
  characters), entities
  that move along paths or bob, a light's flicker, glTF's own scene graph opened as entities,
  components kept in arrays by type and updated by systems (cache-friendly, and the shape most
  engines settle on)
- The scene editor: picking by triangles rather than boxes, handles to drag along one axis
  (a gizmo), pitch and roll, scaling along one axis, moving an entity into another (a new
  parent), adding lights and effects as well as models, editing a light's colour or an
  effect, previews of the models in the picker, and touch controls on a phone
- Exact transparency for the cases weighted blended OIT averages: moment-based OIT, or
  per-pixel lists of fragments sorted in a second pass
- Transparent and transmissive surfaces that cast tinted shadows
- More material extensions: `KHR_materials_specular`, dispersion, and normal maps for the
  clear coat, which need a way past the 16-sampler limit (texture arrays, or packing normal
  maps two channels each)
- Transmissive surfaces seen through each other: a second copy after the nearest ones, or
  drawing the farthest into the copy first
- A second set of texture coordinates (`TEXCOORD_1`), which baked occlusion maps often use
- Textures already compressed in the file (KTX2/Basis)
- Foot IK: lock planted feet in place while the body moves on, turn feet to
  the slope, and IK for arms (reaching, holding)
- NPCs: merging the navigation grid's cells into polygons (a navigation mesh: shorter
  searches, smoother paths), building it on a worker thread and saving it beside the level,
  links for jumps and moving platforms (off-mesh links), paths and behaviours set in the scene
  (patrols, following the player, fleeing it), and reciprocal velocity obstacles (ORCA) for
  crowds, which avoid each other more smoothly than steering
- Collision: a sphere cast for the camera (a ray lets it get too close to edges), collision
  between characters (NPCs now only steer round each other), bodies that push the character (a lift rising into it from below), and
  a long body that stands on all its feet (a ray under each end, not just the middle)
- Motion matching, or a blend space of start and stop clips by angle, instead of one clip per
  action; clips' root motion driving the character during them
- A memory allocator that sub-allocates from big blocks (or VulkanMemoryAllocator)
- Light shadow layers: kept apart for still and moving casters (the still ones drawn once
  into a cached layer, copied into the frame's before the moving ones are drawn over them), so
  a walking character doesn't make a lamp redraw the furniture (the sun's cascades too)
- Clustered lighting: tighter lists (test each cluster's box against the sphere, not just the
  projected rectangle), building them in a compute shader, and clustering the light probes and
  decals too
- SSR: several rays per pixel for rough surfaces, spread over the GGX lobe and averaged over
  frames with TAA (instead of one blurred hit), at half resolution; and normal maps' detail in
  the ray's direction
- TAA: a sharpening pass after it; reusing its history to denoise SSAO
  or take fewer fog steps; for upscaling, more jitter phases at lower render scales (8 cover a
  half-size picture's 4 window pixels twice each, but not all of a third-size one's 9), a reactive mask
  for particles and transparency (which have no motion vectors), and a preset using it on
  phones once tried there
- Lens effects on top of bloom: lens dirt, flares
- Hot reload of what's computed once from a shader: the environment's maps and the BRDF
  table (their pipelines live only while they're baked); and of descriptor layouts and vertex
  inputs, which now need a restart
- Guessing which shader variants a model will need when it loads (its materials, whether it
  will have probes) and queueing them on the pipeline thread before its first frame
- Adaptive resolution without recreating targets: allocate them at the largest scale and render
  into a corner of them (every pass's coordinates then need the scale), so the scale can change
  every frame instead of every few seconds
- A sharper upscale than bilinear when the render scale is below 1 (like FSR 1's edge-adaptive
  filter and sharpening)
- `mediump` in the lighting shader, where it's safe (colours, not positions or the GGX
  distribution, whose tiny values at low roughness don't fit in 16 bits)
- Gamepad support on both platforms; the menu growing into a settings screen (the quality
  preset, fog, TAA, render scale) with sliders as well as rows
- `.gltf` files with separate textures opened on Android (a folder picker, or a zip)
- Subpasses for tile-based mobile GPUs: e.g. the lighting pass reading the prepass's results
  straight from on-chip memory instead of storing and reloading them
