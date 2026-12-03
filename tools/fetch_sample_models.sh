#!/usr/bin/env bash
# Downloads a few glTF sample models from the Khronos glTF-Sample-Assets
# repository into assets/models/ (which git ignores). Each model has its own
# license; see https://github.com/KhronosGroup/glTF-Sample-Assets
set -euo pipefail

BASE=https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/main/Models
DEST="$(cd "$(dirname "$0")/.." && pwd)/assets/models"
mkdir -p "$DEST"

fetch() { # fetch <url> <output>
    if [ -f "$2" ]; then echo "  have $(basename "$2")"; return; fi
    echo "  get  $(basename "$2")"
    curl -fsSL -o "$2.part" "$1" && mv "$2.part" "$2"
}

echo "Single-file models (.glb):"
for m in BoxTextured Duck DamagedHelmet Avocado AlphaBlendModeTest \
         MetalRoughSpheres NormalTangentTest NormalTangentMirrorTest EmissiveStrengthTest; do
    fetch "$BASE/$m/glTF-Binary/$m.glb" "$DEST/$m.glb"
done

if [ "${1:-}" = "--sponza" ]; then
    echo "Sponza (multi-file .gltf, ~50 MB):"
    mkdir -p "$DEST/Sponza"
    fetch "$BASE/Sponza/glTF/Sponza.gltf" "$DEST/Sponza/Sponza.gltf"
    fetch "$BASE/Sponza/glTF/Sponza.bin" "$DEST/Sponza/Sponza.bin"
    # Texture file names are listed in the .gltf's "images" array.
    grep -o '"uri"[[:space:]]*:[[:space:]]*"[^"]*\.\(png\|jpg\|jpeg\)"' "$DEST/Sponza/Sponza.gltf" |
        sed 's/.*"\([^"]*\)"$/\1/' | sort -u | while read -r img; do
            fetch "$BASE/Sponza/glTF/$img" "$DEST/Sponza/$img"
        done
else
    echo "(Run with --sponza to also fetch the Sponza atrium, ~50 MB.)"
fi
echo "Done. Try: ./build/engine assets/models/DamagedHelmet.glb"
