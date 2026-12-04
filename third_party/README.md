# Third-party code

| Library | Version | License | Used for |
|---------|---------|---------|----------|
| [cgltf](https://github.com/jkuhlmann/cgltf) | 1.15 | MIT | Parsing glTF 2.0 (`.gltf` / `.glb`) |
| [stb_image](https://github.com/nothings/stb) | 2.34 | MIT / public domain | Decoding PNG / JPEG textures |
| [stb_easy_font](https://github.com/nothings/stb) | 1.1 | MIT / public domain | Text on Android's error screen |

All are single-header libraries. The implementations of cgltf and stb_image
are compiled once, in `third_party.c`, with compiler warnings turned off.
stb_easy_font is all `static` functions, included where it is used
(`src/platform/error_screen.c`); the include directory is marked as a system
one, so its code doesn't trigger our warnings.
