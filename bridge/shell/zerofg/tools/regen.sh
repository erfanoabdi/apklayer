#!/bin/sh
# apklayer: regenerate the prebuilt SPIR-V headers of the ZeroFG shaders apklayer patches (docs/PATCHES.md "ZeroFG"), as upstream's
# CMakeLists.txt compiles them (zerofg_compile_shader_in). Needs python3, glslangValidator and spirv-opt. usage: regen.sh [name...] (default: all below)
set -e
Z=$(cd "$(dirname "$0")/.." && pwd); C=$Z/tools/compile_vulkan13_shader.py; P=$Z/shaders/prebuilt/rc3
one() {  # one NAME SUBDIR SOURCE DEFINES...
    n=$1; d=$2; s=$3; shift 3
    python3 "$C" "$Z/shaders/$d/$s" "$P/$n.h" "zerofg_${n}_spv" "$@"
}
for n in ${*:-df_final df_final_phase df_clean_t df_clist df_halo df_cam df_cut df_patch_q8 df_dense df_dense_rg zcas}; do
    case $n in
    df_final) one df_final df df_final.comp -DZFG_DF_IMAGE_OUT=1 ;;
    df_final_phase) one df_final_phase df df_final.comp -DZFG_DF_IMAGE_OUT=1 -DZFG_PHASE=1 ;;
    df_clean_t) one df_clean_t df df_clean_t.comp -DZFG_DF_IMAGE_OUT=1 ;;
    df_clist|df_halo|df_cam|df_cut|df_dense) one $n df $n.comp ;;
    df_dense_rg) one df_dense_rg df df_dense.comp -DDF_FLOW_RG=1 ;;
    df_patch_q8) one df_patch_q8 df df_patch_q.comp -DZFG_DF_LANES=8 ;;
    zcas) one zcas df zcas.comp ;;
    *) echo "regen.sh: $n is not listed" >&2; exit 2 ;;
    esac
done
