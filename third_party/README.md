# Third-party code

| Library | Version | License | Used for |
|---------|---------|---------|----------|
| [cgltf](https://github.com/jkuhlmann/cgltf) | 1.15 | MIT | Parsing glTF 2.0 (`.gltf` / `.glb`) |
| [stb_image](https://github.com/nothings/stb) | 2.34 | MIT / public domain | Decoding PNG / JPEG textures |

Both are single-header libraries. Their implementations are compiled once, in
`third_party.c`, with compiler warnings turned off.
