#!/usr/bin/env bash
# Native AArch64 build for the arm64-v8a KOTOR Android libraries.
# This deliberately remains separate from build_universal.sh, whose output is
# the validated ARMhf runtime for older handhelds.
set -euo pipefail

CC=${CC:-gcc}
OUTPUT=${OUTPUT:-kotor-nextos}

command -v "$CC" >/dev/null 2>&1 || {
  echo "AArch64 build compiler unavailable: $CC" >&2
  exit 1
}

COMMON=(
  -std=gnu11 -D_GNU_SOURCE -O2 -fPIC -fno-omit-frame-pointer
  -Isrc
  -Ivendor/nxloader/include -Ivendor/nxloader/src
  -Ivendor/nxcompat/include -Ivendor/nxcompat/src
  -Ivendor/nxgl/include -Ivendor/nxgl/src
  -Ivendor/nxinput/include -Ivendor/nxinput/src
  -Ivendor/nxaudio/include
  -Ivendor/nxandroid/include -Ivendor/nxandroid/src
  -Wno-int-conversion -Wno-incompatible-pointer-types
  -Wno-implicit-function-declaration -Wno-unused-parameter
  -Wno-unused-function -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast
  -Wno-attributes
)

if command -v pkg-config >/dev/null 2>&1; then
  # SDL2 is used for headers only; runtime symbols are resolved by the target.
  read -r -a SDL_CFLAGS <<< "$(pkg-config --cflags sdl2 2>/dev/null || true)"
else
  SDL_CFLAGS=()
fi

SRCS=(
  src/main.c src/imports.c src/so_util_aarch64.c src/sdl_compat.c src/util.c src/error.c
  src/pthr.c src/libc_shim.c src/softfp_shim.c src/opensles_shim.c
  src/jni_fake.c src/kotor_language.c src/kotor_input.c
  src/kotor_framework.c
  vendor/nxloader/src/nxloader.c
  vendor/nxloader/src/nxloader_elf32.c
  vendor/nxloader/src/nxloader_elf64.c
  vendor/nxloader/src/nxloader_hooks.c
  vendor/nxloader/src/nxloader_protect.c
  vendor/nxloader/src/nxloader_registry.c
  vendor/nxcompat/src/nxcompat.c
  vendor/nxcompat/src/nxcompat_backend.c
  vendor/nxcompat/src/nxcompat_graphics.c
  vendor/nxcompat/src/nxcompat_probe.c
  vendor/nxcompat/src/nxcompat_plan.c
  vendor/nxcompat/src/nxcompat_receipts.c
  vendor/nxcompat/src/nxcompat_registry.c
  vendor/nxcompat/src/nxcompat_report.c
  vendor/nxgl/src/nxgl_diagnostics.c
  vendor/nxgl/src/nxgl_logic.c
  vendor/nxgl/src/nxgl_metrics.c
  vendor/nxgl/src/nxgl_present.c
  vendor/nxgl/src/nxgl_sdl2.c
  vendor/nxgl/src/nxgl_nxcompat.c
  vendor/nxinput/src/nxinput.c
  vendor/nxinput/src/nxinput_core.c
  vendor/nxinput/src/nxinput_nxcompat.c
  vendor/nxaudio/src/nxaudio.c
  vendor/nxandroid/src/nxandroid.c
  vendor/nxandroid/src/nxandroid_imports.c
)

OBJDIR=$(mktemp -d)
trap 'rm -rf "$OBJDIR"' EXIT
OBJS=()
for src in "${SRCS[@]}"; do
  obj="$OBJDIR/$(printf '%s' "$src" | tr '/.' '__').o"
  "$CC" "${COMMON[@]}" "${SDL_CFLAGS[@]}" -c "$src" -o "$obj"
  OBJS+=("$obj")
done

"$CC" -no-pie -Wl,--export-dynamic -Wl,--no-as-needed \
  -o "$OUTPUT" "${OBJS[@]}" \
  -lSDL2 -lEGL -lGLESv2 -lGLESv1_CM -ldl -lm -lpthread -lstdc++ -lz

file "$OUTPUT"
readelf -h "$OUTPUT" | grep -E 'Class:|Machine:|Type:'
readelf --version-info "$OUTPUT" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1 || true