#!/bin/sh
# apklayer: rebuilds compiled/AstcToBc3_2D.inl from astc_to_bc3.comp (apklayer patch, docs/PATCHES.md) in gfxstream's .inl layout. Needs glslangValidator
# (gfxstream's build_shaders.py uses glslc; the include directive is turned on here by a preamble). Only the 2D shader is used (1D/3D images keep RGBA8).
set -e
cd "$(dirname "$0")"
out=$(mktemp)
glslangValidator -V --target-env vulkan1.1 -DDIM=2 -S comp --P "#extension GL_GOOGLE_include_directive : require" astc_to_bc3.comp -o "$out" >/dev/null
od -An -v -tx4 -w16 "$out" | sed -e 's/^ *//' -e 's/\([0-9a-f]\{8\}\)/0x\1,/g' -e 's/, /,/g' > compiled/AstcToBc3_2D.inl
rm -f "$out"
