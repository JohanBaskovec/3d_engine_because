#!/usr/bin/env bash
# Downloads a few glTF sample models from the Khronos glTF-Sample-Assets
# repository into assets/models/ (which git ignores). Each model has its own
# license; see https://github.com/KhronosGroup/glTF-Sample-Assets
#
#   NAME...    fetch only these single-file models (e.g. Fox WaterBottle);
#              CI passes android/bundled_models.txt's names
#   --sponza   also fetch the Sponza atrium (~50 MB)
#   --hdri     also fetch HDR environment panoramas into assets/environments/
#              (~45 MB) from https://github.com/KhronosGroup/glTF-Sample-Environments
#              Each has its own license (follow the links in that repository's
#              README); several allow non-commercial use only.
set -euo pipefail

BASE=https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/main/Models
# The panoramas are stored with Git LFS, which raw.githubusercontent.com
# doesn't resolve; media.githubusercontent.com does.
ENV_BASE=https://media.githubusercontent.com/media/KhronosGroup/glTF-Sample-Environments/main
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/assets/models"
mkdir -p "$DEST"

WANT_SPONZA=0
WANT_HDRI=0
NAMES=()
for arg in "$@"; do
    case "$arg" in
        --sponza) WANT_SPONZA=1 ;;
        --hdri) WANT_HDRI=1 ;;
        -*) echo "usage: $0 [--sponza] [--hdri] [NAME...]" >&2; exit 1 ;;
        *) NAMES+=("$arg") ;;
    esac
done

fetch() { # fetch <url> <output>
    if [ -f "$2" ]; then echo "  have $(basename "$2")"; return; fi
    echo "  get  $(basename "$2")"
    curl -fsSL -o "$2.part" "$1" && mv "$2.part" "$2"
}

if [ ${#NAMES[@]} -eq 0 ]; then
    NAMES=(BoxTextured Duck DamagedHelmet Avocado AlphaBlendModeTest WaterBottle
           MetalRoughSpheres NormalTangentTest NormalTangentMirrorTest EmissiveStrengthTest
           CesiumMan Fox BrainStem BoxAnimated RiggedSimple InterpolationTest
           AnimatedMorphCube MorphPrimitivesTest MorphStressTest
           LightsPunctualLamp DirectionalLight PlaysetLightTest
           ClearCoatTest SheenChair TransmissionTest TransmissionRoughnessTest IORTestGrid
           AttenuationTest DragonAttenuation TextureTransformMultiTest
           IridescenceSuzanne IridescentDishWithOlives IridescenceLamp
           AnisotropyBarnLamp AnisotropyRotationTest AnisotropyStrengthTest AnisotropyDiscTest)
fi
echo "Single-file models (.glb):"
for m in "${NAMES[@]}"; do
    fetch "$BASE/$m/glTF-Binary/$m.glb" "$DEST/$m.glb"
done

if [ "$WANT_SPONZA" = 1 ]; then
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

if [ "$WANT_HDRI" = 1 ]; then
    echo "HDR environments:"
    mkdir -p "$ROOT/assets/environments"
    for e in footprint_court helipad field; do
        fetch "$ENV_BASE/$e.hdr" "$ROOT/assets/environments/$e.hdr"
    done
else
    echo "(Run with --hdri to also fetch HDR environment panoramas, ~45 MB.)"
fi
echo "Done. Try: ./build/engine assets/models/DamagedHelmet.glb"
echo "      or:  ./build/engine --floor assets/models/Fox.glb   (N: next animation)"
echo "      or:  ./build/engine --floor --night assets/models/LightsPunctualLamp.glb"
