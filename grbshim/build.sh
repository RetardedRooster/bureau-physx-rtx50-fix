#!/bin/bash
# Builds bureau/grbshim/build/GRBCHECKED_1_1_api2_x86.dll: logging GRB shim that forwards to NVIDIA's
# GRB_1_x86.dll (see grb_shim.c). NDK clang + lld-link + Windows SDK kernel32.lib, no CRT.
#   ./bureau/grbshim/build.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
NDK_BIN="$LOCALAPPDATA/Android/Sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/windows-x86_64/bin"
KITS_LIB="/c/Program Files (x86)/Windows Kits/10/Lib/10.0.26100.0/um/x86"
B="$HERE/build"; mkdir -p "$B"
[ -f "$B/lld-link.exe" ] || cp "$NDK_BIN/ld.lld.exe" "$B/lld-link.exe"
for d in libxml2.dll libwinpthread-1.dll; do [ -f "$B/$d" ] || cp "$NDK_BIN/$d" "$B/"; done

NAMES=(AgPmDestroySourceConnection AgPmEventEnabled AgPmEventLoggingEnabled AgPmSubmitEvent
  GrbAllocateableFree GrbAllocateableMalloc GrbAllocateableMallocDEBUG GrbCreatePhysicsSDK
  GrbFree GrbGetPhysicsSDK GrbMalloc GrbMallocDEBUG GrbReleasePhysicsSDK)
{
  echo "  .text"
  for i in "${!NAMES[@]}"; do
    [ "${NAMES[$i]}" = GrbCreatePhysicsSDK ] && continue
    echo "  .globl _t_$i"; echo "_t_$i: jmp *(_g_fns+$((i*4)))"
  done
} > "$B/grb_thunks.S"
{
  echo "LIBRARY GRBCHECKED_1_1_api2_x86"; echo "EXPORTS"
  for i in "${!NAMES[@]}"; do
    n=${NAMES[$i]}
    if [ "$n" = GrbCreatePhysicsSDK ]; then echo "  $n=hk_$n @$((i+1))"; else echo "  $n=t_$i @$((i+1))"; fi
  done
} > "$B/grb_shim.def"

W() { cygpath -w "$1"; }
"$NDK_BIN/clang.exe" --target=i686-pc-windows-msvc -O2 -ffreestanding -fno-builtin -fno-stack-protector \
  -mno-stack-arg-probe -Wall -c "$HERE/grb_shim.c" -o "$B/grb_shim.obj"
"$NDK_BIN/clang.exe" --target=i686-pc-windows-msvc -c "$B/grb_thunks.S" -o "$B/grb_thunks.obj"
"$B/lld-link.exe" -dll -nodefaultlib -entry:DllMain -safeseh:no -machine:x86 -def:"$(W "$B/grb_shim.def")" \
  -out:"$(W "$B/GRBCHECKED_1_1_api2_x86.dll")" "$(W "$B/grb_shim.obj")" "$(W "$B/grb_thunks.obj")" "$(W "$KITS_LIB/kernel32.Lib")"
echo "built $B/GRBCHECKED_1_1_api2_x86.dll"
