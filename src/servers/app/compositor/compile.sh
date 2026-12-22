#!/bin/sh
# Regenerate the checked-in shader. Ordinary builds need no Vulkan SDK.
set -eu
cd "$(dirname "$0")"
glslangValidator -V -Os --vn kBlendShader -o Blend.inc Blend.comp
sed -i '1,2d; s/^const uint32_t/static const uint32_t/; s/[[:space:]]*$//' Blend.inc
glslangValidator -V -Os --vn kBitmapCopyShader -o BitmapCopy.inc BitmapCopy.comp
sed -i '1,2d; s/^const uint32_t/static const uint32_t/; s/[[:space:]]*$//' BitmapCopy.inc
